// Modified December 2026 - January 2027 by Markus Debus (unofficial FixSomeBits version), see doc/CHANGELOG.md
/*
 * nvmeprint.cpp
 *
 * Home page of code is: https://www.smartmontools.org
 *
 * Copyright (C) 2016-26 Christian Franke
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "config.h"
#define __STDC_FORMAT_MACROS 1 // enable PRI* for C++

#include "nvmeprint.h"

#include <smartmon/utility.h>
#include <smartmon/dev_interface.h>
#include <smartmon/nvmecmds.h>
#include <smartmon/atacmds.h> // dont_print_serial_number
#include <smartmon/scsicmds.h> // dStrHex()
#include "smartctl.h"
#include <smartmon/sg_unaligned.h>

#include <errno.h>
#include <inttypes.h>

using namespace smartmon;

// Format 128 bit integer for printing.
// Add value with SI prefixes if BYTES_PER_UNIT is specified.
static const char * uint128_format_with_sep_and_cap(char (& str)[64],
  uint64_t hi, uint64_t lo, unsigned bytes_per_unit)
{
  if (!hi) {
    // Up to 64-bit, print exact value
    format_with_thousands_sep(str, sizeof(str)-16, lo);

    if (lo && bytes_per_unit && lo < 0xffffffffffffffffULL / bytes_per_unit) {
      int i = strlen(str);
      str[i++] = ' '; str[i++] = '[';
      format_capacity(str+i, (int)sizeof(str)-i-1, lo * bytes_per_unit);
      i = strlen(str);
      str[i++] = ']'; str[i] = 0;
    }
  }
  else {
    // More than 64-bit, prepend '~' flag on low precision
    int i = 0;
    // cppcheck-suppress knownConditionTrueFalse
    if (uint128_to_str_precision_bits() < 128)
      str[i++] = '~';
    uint128_hilo_to_str(str + i, (int)sizeof(str) - i, hi, lo);
  }

  return str;
}

// Format 128 bit LE integer for printing.
// Add value with SI prefixes if BYTES_PER_UNIT is specified.
static const char * uile128_to_str(char (& str)[64], const uile128_t & val,
  unsigned bytes_per_unit = 0)
{
  return uint128_format_with_sep_and_cap(str,
    uile64_to_uint(val.hi), uile64_to_uint(val.lo), bytes_per_unit);
}

// Format capacity specified as 64bit LBA count for printing.
static const char * lbacap_to_str(char (& str)[64], uint64_t lba_cnt, int lba_bits)
{
  return uint128_format_with_sep_and_cap(str, (lba_cnt >> (64 - lba_bits)),
    (lba_cnt << lba_bits), 1);
}

// Output capacity specified as 64bit LBA count to JSON
static void lbacap_to_js(const json::ref & jref, uint64_t lba_cnt, int lba_bits)
{
  jref["blocks"].set_unsafe_uint64(lba_cnt);
  jref["bytes"].set_unsafe_uint128((lba_cnt >> (64 - lba_bits)), (lba_cnt << lba_bits));
}

// Format a Kelvin temperature value in Celsius.
static const char * kelvin_to_str(char (& str)[64], int k)
{
  if (!k) // unsupported?
    str[0] = '-', str[1] = 0;
  else
    snprintf(str, sizeof(str), "%d Celsius", k - 273);
  return str;
}

static void print_drive_info(const nvme_id_ctrl & id_ctrl, const nvme_id_ns & id_ns,
  unsigned nsid, bool show_all)
{
  char buf[64];
  jout("Model Number:                       %s\n", format_char_array(buf, id_ctrl.mn));
  jglb["model_name"] = buf;
  if (!dont_print_serial_number) {
    jout("Serial Number:                      %s\n", format_char_array(buf, id_ctrl.sn));
    jglb["serial_number"] = buf;
  }

  jout("Firmware Version:                   %s\n", format_char_array(buf, id_ctrl.fr));
  jglb["firmware_version"] = buf;

  // Vendor and Subsystem IDs are usually equal
  if (show_all || id_ctrl.vid != id_ctrl.ssvid) {
    jout("PCI Vendor ID:                      0x%04x\n", id_ctrl.vid);
    jout("PCI Vendor Subsystem ID:            0x%04x\n", id_ctrl.ssvid);
  }
  else {
    jout("PCI Vendor/Subsystem ID:            0x%04x\n", id_ctrl.vid);
  }
  jglb["nvme_pci_vendor"]["id"] = id_ctrl.vid;
  jglb["nvme_pci_vendor"]["subsystem_id"] = id_ctrl.ssvid;

  jout("IEEE OUI Identifier:                0x%02x%02x%02x\n",
       id_ctrl.ieee[2], id_ctrl.ieee[1], id_ctrl.ieee[0]);
  jglb["nvme_ieee_oui_identifier"] = sg_get_unaligned_le(3, id_ctrl.ieee);

  // Capacity info is optional for devices without namespace management
  if (show_all || uile128_clamp_to_uint64(id_ctrl.tnvmcap) || uile128_clamp_to_uint64(id_ctrl.unvmcap)) {
    jout("Total NVM Capacity:                 %s\n", uile128_to_str(buf, id_ctrl.tnvmcap, 1));
    jglb["nvme_total_capacity"].set_unsafe_uile128(id_ctrl.tnvmcap);
    jout("Unallocated NVM Capacity:           %s\n", uile128_to_str(buf, id_ctrl.unvmcap, 1));
    jglb["nvme_unallocated_capacity"].set_unsafe_uile128(id_ctrl.unvmcap);
  }

  jout("Controller ID:                      %d\n", id_ctrl.cntlid);
  jglb["nvme_controller_id"] = id_ctrl.cntlid;

  if (id_ctrl.ver) { // NVMe 1.2
    int i = snprintf(buf, sizeof(buf), "%u.%u", id_ctrl.ver >> 16, (id_ctrl.ver >> 8) & 0xff);
    if (i > 0 && (id_ctrl.ver & 0xff))
      snprintf(buf+i, sizeof(buf)-i, ".%u", id_ctrl.ver & 0xff);
  }
  else
    snprintf(buf, sizeof(buf), "<1.2");
  jout("NVMe Version:                       %s\n", buf);
  jglb["nvme_version"]["string"] = buf;
  jglb["nvme_version"]["value"] = id_ctrl.ver;

  // Print namespace info if available
  jout("Number of Namespaces:               %u\n", id_ctrl.nn);
  jglb["nvme_number_of_namespaces"] = id_ctrl.nn;

  if (nsid && id_ns.nsze) {
    const char * align = &("  "[nsid < 10 ? 0 : (nsid < 100 ? 1 : 2)]);
    int fmt_lba_bits = id_ns.lbaf[id_ns.flbas & 0xf].ds;

    json::ref jrns = jglb["nvme_namespaces"][0]; // Same as in print_drive_capabilities()
    jrns["id"] = nsid;

    // Size and Capacity are equal if thin provisioning is not supported
    if (show_all || id_ns.ncap != id_ns.nsze || (id_ns.nsfeat & 0x01)) {
      jout("Namespace %u Size:                 %s%s\n", nsid, align,
           lbacap_to_str(buf, id_ns.nsze, fmt_lba_bits));
      jout("Namespace %u Capacity:             %s%s\n", nsid, align,
           lbacap_to_str(buf, id_ns.ncap, fmt_lba_bits));
    }
    else {
      jout("Namespace %u Size/Capacity:        %s%s\n", nsid, align,
           lbacap_to_str(buf, id_ns.nsze, fmt_lba_bits));
    }
    lbacap_to_js(jrns["size"], id_ns.nsze, fmt_lba_bits);
    lbacap_to_js(jrns["capacity"], id_ns.ncap, fmt_lba_bits);
    lbacap_to_js(jglb["user_capacity"], id_ns.ncap, fmt_lba_bits); // TODO: use nsze?

    // Utilization may be always equal to Capacity if thin provisioning is not supported
    if (show_all || id_ns.nuse != id_ns.ncap || (id_ns.nsfeat & 0x01))
      jout("Namespace %u Utilization:          %s%s\n", nsid, align,
           lbacap_to_str(buf, id_ns.nuse, fmt_lba_bits));
    lbacap_to_js(jrns["utilization"], id_ns.nuse, fmt_lba_bits);

    jout("Namespace %u Formatted LBA Size:   %s%u\n", nsid, align, (1U << fmt_lba_bits));
    jrns["formatted_lba_size"] = (1U << fmt_lba_bits);
    jglb["logical_block_size"] = (1U << fmt_lba_bits);

    if (!dont_print_serial_number && (show_all || nonempty(id_ns.eui64, sizeof(id_ns.eui64)))) {
      jout("Namespace %u IEEE EUI-64:          %s%02x%02x%02x %02x%02x%02x%02x%02x\n",
           nsid, align, id_ns.eui64[0], id_ns.eui64[1], id_ns.eui64[2], id_ns.eui64[3],
           id_ns.eui64[4], id_ns.eui64[5], id_ns.eui64[6], id_ns.eui64[7]);
      jrns["eui64"]["oui"]    = sg_get_unaligned_be(3, id_ns.eui64);
      jrns["eui64"]["ext_id"] = sg_get_unaligned_be(5, id_ns.eui64 + 3);
    }
  }

  // SMART/Health Information is mandatory
  jglb["smart_support"] += { {"available", true}, {"enabled", true} };

  jout_startup_datetime("Local Time is:                      ");
}

// Format scaled power value.
static const char * format_power(char (& str)[16], unsigned power, unsigned scale)
{
  switch (scale & 0x3) {
    case 0: // not reported
      str[0] = '-'; str[1] = ' '; str[2] = 0; break;
    case 1: // 0.0001W
      snprintf(str, sizeof(str), "%u.%04uW", power / 10000, power % 10000); break;
    case 2: // 0.01W
      snprintf(str, sizeof(str), "%u.%02uW", power / 100, power % 100); break;
    default: // reserved
      str[0] = '?'; str[1] = 0; break;
  }
  return str;
}

static void format_power(const json::ref & jref, const char * name,
  unsigned power, unsigned scale)
{
  unsigned sc = scale & 0x3;
  if (!sc)
    return; // not reported
  jref[name] += { { "value", power }, { "scale", sc } };
  if (sc <= 2)
    jref[name]["units_per_watt"] = (sc == 2 ? 100 : 10000);
}

static void print_drive_capabilities(const nvme_id_ctrl & id_ctrl, const nvme_id_ns & id_ns,
  unsigned nsid, bool show_all)
{
  // Figure 112 of NVM Express Base Specification Revision 1.3d, March 20, 2019
  // Figure 251 of NVM Express Base Specification Revision 1.4c, March 9, 2021
  // Figure 275 of NVM Express Base Specification Revision 2.0c, October 4, 2022
  jout("Firmware Updates (0x%02x):            %d Slot%s%s%s%s%s\n", id_ctrl.frmw,
       ((id_ctrl.frmw >> 1) & 0x7), (((id_ctrl.frmw >> 1) & 0x7) != 1 ? "s" : ""),
       ((id_ctrl.frmw & 0x01) ? ", Slot 1 R/O" : ""),
       ((id_ctrl.frmw & 0x10) ? ", no Reset required" : ""),
       ((id_ctrl.frmw & 0x20) ? ", multiple detected" : ""), // NVMe 2.0
       ((id_ctrl.frmw & ~0x3f) ? ", *Other*" : ""));

  jglb["nvme_firmware_update_capabilities"] += {
    { "value", id_ctrl.frmw },
    { "slots", (id_ctrl.frmw >> 1) & 0x7 },
    { "first_slot_is_read_only", !!(id_ctrl.frmw & 0x01) },
    { "activiation_without_reset", !!(id_ctrl.frmw & 0x10) },
    { "multiple_update_detection", !!(id_ctrl.frmw & 0x20) },
    { "other", id_ctrl.frmw & ~0x3f }
  };

  if (show_all || id_ctrl.oacs)
    jout("Optional Admin Commands (0x%04x):  %s%s%s%s%s%s%s%s%s%s%s%s%s\n", id_ctrl.oacs,
         (!id_ctrl.oacs ? " -" : ""),
         ((id_ctrl.oacs & 0x0001) ? " Security" : ""),
         ((id_ctrl.oacs & 0x0002) ? " Format" : ""),
         ((id_ctrl.oacs & 0x0004) ? " Frmw_DL" : ""),
         ((id_ctrl.oacs & 0x0008) ? " NS_Mngmt" : ""), // NVMe 1.2
         ((id_ctrl.oacs & 0x0010) ? " Self_Test" : ""), // NVMe 1.3 ...
         ((id_ctrl.oacs & 0x0020) ? " Directvs" : ""),
         ((id_ctrl.oacs & 0x0040) ? " MI_Snd/Rec" : ""),
         ((id_ctrl.oacs & 0x0080) ? " Vrt_Mngmt" : ""),
         ((id_ctrl.oacs & 0x0100) ? " Drbl_Bf_Cfg" : ""),
         ((id_ctrl.oacs & 0x0200) ? " Get_LBA_Sts" : ""), // NVMe 1.4
         ((id_ctrl.oacs & 0x0400) ? " Lockdown" : ""), // NVMe 2.0
         ((id_ctrl.oacs & ~0x07ff) ? " *Other*" : ""));

  jglb["nvme_optional_admin_commands"] += {
    { "value", id_ctrl.oacs },
    { "security_send_receive", !!(id_ctrl.oacs & 0x0001) },
    { "format_nvm", !!(id_ctrl.oacs & 0x0002) },
    { "firmware_download", !!(id_ctrl.oacs & 0x0004) },
    { "namespace_management", !!(id_ctrl.oacs & 0x0008) }, // NVMe 1.2
    { "self_test", !!(id_ctrl.oacs & 0x0010) }, // NVMe 1.3 ...
    { "directives", !!(id_ctrl.oacs & 0x0020) },
    { "mi_send_receive", !!(id_ctrl.oacs & 0x0040) },
    { "virtualization_management", !!(id_ctrl.oacs & 0x0080) },
    { "doorbell_buffer_config", !!(id_ctrl.oacs & 0x0100) },
    { "get_lba_status", !!(id_ctrl.oacs & 0x0200) }, // NVMe 1.4
    { "command_and_feature_lockdown", !!(id_ctrl.oacs & 0x0400) }, // NVMe 2.0
    { "other", id_ctrl.oacs & ~0x07ff }
  };

  if (show_all || id_ctrl.oncs)
    jout("Optional NVM Commands (0x%04x):    %s%s%s%s%s%s%s%s%s%s%s\n", id_ctrl.oncs,
         (!id_ctrl.oncs ? " -" : ""),
         ((id_ctrl.oncs & 0x0001) ? " Comp" : ""),
         ((id_ctrl.oncs & 0x0002) ? " Wr_Unc" : ""),
         ((id_ctrl.oncs & 0x0004) ? " DS_Mngmt" : ""),
         ((id_ctrl.oncs & 0x0008) ? " Wr_Zero" : ""), // NVMe 1.1 ...
         ((id_ctrl.oncs & 0x0010) ? " Sav/Sel_Feat" : ""),
         ((id_ctrl.oncs & 0x0020) ? " Resv" : ""),
         ((id_ctrl.oncs & 0x0040) ? " Timestmp" : ""), // NVMe 1.3
         ((id_ctrl.oncs & 0x0080) ? " Verify" : ""), // NVMe 1.4
         ((id_ctrl.oncs & 0x0100) ? " Copy" : ""), // NVMe 2.0
         ((id_ctrl.oncs & ~0x01ff) ? " *Other*" : ""));

  jglb["nvme_optional_nvm_commands"] += {
    { "value", id_ctrl.oncs },
    { "compare", !!(id_ctrl.oncs & 0x0001) },
    { "write_uncorrectable", !!(id_ctrl.oncs & 0x0002) },
    { "dataset_management", !!(id_ctrl.oncs & 0x0004) },
    { "write_zeroes", !!(id_ctrl.oncs & 0x0008) }, // NVMe 1.1 ...
    { "save_select_feature_nonzero", !!(id_ctrl.oncs & 0x0010) },
    { "reservations", !!(id_ctrl.oncs & 0x0020) },
    { "timestamp", !!(id_ctrl.oncs & 0x0040) }, // NVMe 1.3
    { "verify", !!(id_ctrl.oncs & 0x0080) }, // NVMe 1.4
    { "copy", !!(id_ctrl.oncs & 0x0100) }, // NVMe 2.0
    { "other", id_ctrl.oncs & ~0x01ff }
  };

  // Format NVM Attributes, meaningful only if Format NVM is supported
  if (show_all || (id_ctrl.oacs & 0x0002) || id_ctrl.fna)
    jout("Format NVM Attributes (0x%02x):      %s%s%s%s%s%s\n", id_ctrl.fna,
         (!id_ctrl.fna ? " -" : ""),
         ((id_ctrl.fna & 0x01) ? " Fmt_All_NS" : ""),
         ((id_ctrl.fna & 0x02) ? " SecEr_All_NS" : ""),
         ((id_ctrl.fna & 0x04) ? " Crypto_Erase" : ""),
         ((id_ctrl.fna & 0x08) ? " No_Bcast_Fmt" : ""), // NVMe 2.0
         ((id_ctrl.fna & ~0x0f) ? " *Other*" : ""));

  jglb["nvme_format_nvm_attributes"] += {
    { "value", id_ctrl.fna },
    { "format_applies_to_all_namespaces", !!(id_ctrl.fna & 0x01) },
    { "secure_erase_applies_to_all_namespaces", !!(id_ctrl.fna & 0x02) },
    { "crypto_erase_supported", !!(id_ctrl.fna & 0x04) },
    { "broadcast_nsid_not_supported", !!(id_ctrl.fna & 0x08) }, // NVMe 2.0
    { "other", id_ctrl.fna & ~0x0f }
  };

  // Sanitize Capabilities (NVMe 1.3)
  if (show_all || id_ctrl.sanicap) {
    uint32_t sc = id_ctrl.sanicap;
    unsigned nodmmas = sc >> 30; // NVMe 1.4
    jout("Sanitize Capabilities (0x%08x):%s%s%s%s%s%s%s\n", (unsigned)sc,
         (!sc ? " -" : ""),
         ((sc & 0x00000001) ? " Crypto_Erase" : ""),
         ((sc & 0x00000002) ? " Block_Erase" : ""),
         ((sc & 0x00000004) ? " Overwrite" : ""),
         ((sc & 0x20000000) ? " No_Dealloc_Inhib" : ""), // NVMe 1.4
         (nodmmas == 1 ? " ND_Media_Unmod" : nodmmas == 2 ? " ND_Media_Mod" : ""),
         (((sc & 0x1ffffff8) || nodmmas == 3) ? " *Other*" : ""));
  }

  jglb["nvme_sanitize_capabilities"] += {
    { "value", id_ctrl.sanicap },
    { "crypto_erase", !!(id_ctrl.sanicap & 0x00000001) },
    { "block_erase", !!(id_ctrl.sanicap & 0x00000002) },
    { "overwrite", !!(id_ctrl.sanicap & 0x00000004) },
    { "no_deallocate_inhibited", !!(id_ctrl.sanicap & 0x20000000) }, // NVMe 1.4
    { "nodmmas", id_ctrl.sanicap >> 30 }, // NVMe 1.4: 1=not modified, 2=modified
    { "other", id_ctrl.sanicap & 0x1ffffff8 }
  };

  if (show_all || id_ctrl.lpa)
    jout("Log Page Attributes (0x%02x):        %s%s%s%s%s%s%s%s%s\n", id_ctrl.lpa,
         (!id_ctrl.lpa ? " -" : ""),
         ((id_ctrl.lpa & 0x01) ? " S/H_per_NS" : ""),
         ((id_ctrl.lpa & 0x02) ? " Cmd_Eff_Lg" : ""), // NVMe 1.2
         ((id_ctrl.lpa & 0x04) ? " Ext_Get_Lg" : ""), // NVMe 1.2.1
         ((id_ctrl.lpa & 0x08) ? " Telmtry_Lg" : ""), // NVMe 1.3
         ((id_ctrl.lpa & 0x10) ? " Pers_Ev_Lg" : ""), // NVMe 1.4
         ((id_ctrl.lpa & 0x20) ? " Log0_FISE_MI" : ""), // NVMe 2.0 ...
         ((id_ctrl.lpa & 0x40) ? " Telmtry_Ar_4" : ""),
         ((id_ctrl.lpa & ~0x7f) ? " *Other*" : ""));

  jglb["nvme_log_page_attributes"] += {
    { "value", id_ctrl.lpa },
    { "smart_health_per_namespace", !!(id_ctrl.lpa & 0x01) },
    { "commands_effects_log", !!(id_ctrl.lpa & 0x02) }, // NVMe 1.2
    { "extended_get_log_page_cmd", !!(id_ctrl.lpa & 0x04) }, // NVMe 1.2.1
    { "telemetry_log", !!(id_ctrl.lpa & 0x08) }, // NVMe 1.3
    { "persistent_event_log", !!(id_ctrl.lpa & 0x10) }, // NVMe 1.4
    { "supported_log_pages_log", !!(id_ctrl.lpa & 0x20) }, // NVMe 2.0 ...
    { "telemetry_data_area_4", !!(id_ctrl.lpa & 0x40) },
    { "other", id_ctrl.lpa & ~0x7f }
  };

  if (id_ctrl.mdts) {
    jout("Maximum Data Transfer Size:         %u Pages\n", (1U << id_ctrl.mdts));
    jglb["nvme_maximum_data_transfer_pages"] = (1U << id_ctrl.mdts);
  }
  else if (show_all)
    pout("Maximum Data Transfer Size:         -\n");

  // Temperature thresholds are optional
  char buf[64];
  if (show_all || id_ctrl.wctemp)
    jout("Warning  Comp. Temp. Threshold:     %s\n", kelvin_to_str(buf, id_ctrl.wctemp));
  if (show_all || id_ctrl.cctemp)
    jout("Critical Comp. Temp. Threshold:     %s\n", kelvin_to_str(buf, id_ctrl.cctemp));

  if (id_ctrl.wctemp) {
    jglb["nvme_composite_temperature_threshold"]["warning"] = id_ctrl.wctemp - 273;
    jglb["temperature"]["op_limit_max"] = id_ctrl.wctemp - 273;
  }
  if (id_ctrl.cctemp) {
    jglb["nvme_composite_temperature_threshold"]["critical"] = id_ctrl.cctemp - 273;
    jglb["temperature"]["critical_limit_max"] = id_ctrl.cctemp - 273;
  }

  // Figure 110 of NVM Express Base Specification Revision 1.3d, March 20, 2019
  // Figure 249 of NVM Express Base Specification Revision 1.4c, March 9, 2021
  // Figure 97 of NVM Express NVM Command Set Specification, Revision 1.0c, October 3, 2022
  if (nsid && (show_all || id_ns.nsfeat)) {
    const char * align = &("  "[nsid < 10 ? 0 : (nsid < 100 ? 1 : 2)]);
    jout("Namespace %u Features (0x%02x):     %s%s%s%s%s%s%s%s\n", nsid, id_ns.nsfeat, align,
         (!id_ns.nsfeat ? " -" : ""),
         ((id_ns.nsfeat & 0x01) ? " Thin_Prov" : ""),
         ((id_ns.nsfeat & 0x02) ? " NA_Fields" : ""), // NVMe 1.2 ...
         ((id_ns.nsfeat & 0x04) ? " Dea/Unw_Error" : ""),
         ((id_ns.nsfeat & 0x08) ? " No_ID_Reuse" : ""), // NVMe 1.3
         ((id_ns.nsfeat & 0x10) ? " NP_Fields" : ""), // NVMe 1.4
         ((id_ns.nsfeat & ~0x1f) ? " *Other*" : ""));
  }

  json::ref jrns = jglb["nvme_namespaces"][0]; // Same as in print_drive_info()
  if (nsid) {
    jrns["id"] = nsid;
    jrns["features"] += {
      { "value", id_ns.nsfeat },
      { "thin_provisioning", !!(id_ns.nsfeat & 0x01) },
      { "na_fields", !!(id_ns.nsfeat & 0x02) }, // NVMe 1.2 ...
      { "dealloc_or_unwritten_block_error", !!(id_ns.nsfeat & 0x04) },
      { "uid_reuse", !!(id_ns.nsfeat & 0x08) }, // NVMe 1.3
      { "np_fields", !!(id_ns.nsfeat & 0x10) }, // NVMe 1.4
      { "other", id_ns.nsfeat & ~0x1f }
    };
  }

  // Print Power States
  jout("\nSupported Power States\n");
  jout("St Op     Max   Active     Idle   RL RT WL WT  Ent_Lat  Ex_Lat\n");

  for (int i = 0; i <= id_ctrl.npss /* 1-based */ && i < 32; i++) {
    char p1[16], p2[16], p3[16];
    const nvme_id_power_state & ps = id_ctrl.psd[i];
    jout("%2d %c %9s %8s %8s %3d %2d %2d %2d %8u %7u\n", i,
         ((ps.flags & 0x02) ? '-' : '+'),
         format_power(p1, ps.max_power, ((ps.flags & 0x01) ? 1 : 2)),
         format_power(p2, ps.active_power, ps.active_work_scale),
         format_power(p3, ps.idle_power, ps.idle_scale),
         ps.read_lat & 0x1f, ps.read_tput & 0x1f,
         ps.write_lat & 0x1f, ps.write_tput & 0x1f,
         ps.entry_lat, ps.exit_lat);

    json::ref jrefi = jglb["nvme_power_states"][i];
    jrefi += {
      { "non_operational_state", !!(ps.flags & 0x02) },
      { "relative_read_latency", ps.read_lat & 0x1f },
      { "relative_read_throughput", ps.read_tput & 0x1f },
      { "relative_write_latency", ps.write_lat & 0x1f },
      { "relative_write_throughput", ps.write_tput & 0x1f },
      { "entry_latency_us", ps.entry_lat },
      { "exit_latency_us", ps.exit_lat }
    };
    format_power(jrefi, "max_power", ps.max_power, ((ps.flags & 0x01) ? 1 : 2));
    format_power(jrefi, "active_power", ps.active_power, ps.active_work_scale);
    format_power(jrefi, "idle_power", ps.idle_power, ps.idle_scale);
  }

  // Print LBA sizes
  if (nsid && id_ns.lbaf[0].ds) {
    jout("\nSupported LBA Sizes (NSID 0x%x)\n", nsid);
    jout("Id Fmt  Data  Metadt  Rel_Perf\n");
    jrns["id"] = nsid;
    for (int i = 0; i <= id_ns.nlbaf /* 1-based */ && i < 16; i++) {
      const nvme_lbaf & lba = id_ns.lbaf[i];
      if (!lba.ds)
        continue; // not supported or not currently available
      bool formatted = (i == id_ns.flbas);
      jout("%2d %c %7u %7d %9d\n", i, (formatted ? '+' : '-'),
           (1U << lba.ds), lba.ms, lba.rp);
      jrns["lba_formats"][i] += {
        { "formatted", formatted },
        { "data_bytes", 1U << lba.ds },
        { "metadata_bytes", lba.ms },
        { "relative_performance", lba.rp }
      };
    }
  }
}

static void print_critical_warning(unsigned char w)
{
  jout("SMART overall-health self-assessment test result: %s\n",
       (!w ? "PASSED" : "FAILED!"));
  jglb["smart_status"]["passed"] = !w;

  json::ref jref = jglb["smart_status"]["nvme"];
  jref["value"] = w;

  if (w) {
   if (w & 0x01)
     jout("- available spare has fallen below threshold\n");
   jref["spare_below_threshold"] = !!(w & 0x01);
   if (w & 0x02)
     jout("- temperature is above or below threshold\n");
   jref["temperature_above_or_below_threshold"] = !!(w & 0x02);
   if (w & 0x04)
     jout("- NVM subsystem reliability has been degraded\n");
   jref["reliability_degraded"] = !!(w & 0x04);
   if (w & 0x08)
     jout("- media has been placed in read only mode\n");
   jref["media_read_only"] = !!(w & 0x08);
   if (w & 0x10)
     jout("- volatile memory backup device has failed\n");
   jref["volatile_memory_backup_failed"] = !!(w & 0x10);
   if (w & 0x20)
     jout("- persistent memory region has become read-only or unreliable\n");
   jref["persistent_memory_region_unreliable"] = !!(w & 0x20);
   if (w & ~0x3f)
     jout("- unknown critical warning(s) (0x%02x)\n", w & ~0x3f);
   jref["other"] = w & ~0x3f;
  }

  jout("\n");
}

static void print_smart_log(const nvme_smart_log & smart_log,
  const nvme_id_ctrl & id_ctrl, unsigned nsid, bool show_all)
{
  json::ref jref = jglb["nvme_smart_health_information_log"];
  char buf[64];
  jout("SMART/Health Information (NVMe Log 0x02, NSID 0x%x)\n", nsid);
  jref["nsid"] = (nsid != nvme_broadcast_nsid ? (int64_t)nsid : -1);
  jout("Critical Warning:                   0x%02x\n", smart_log.critical_warning);
  jref["critical_warning"] = smart_log.critical_warning;

  int k = uile16_to_uint(smart_log.temperature);
  jout("Temperature:                        %s\n", kelvin_to_str(buf, k));
  if (k) {
    jref["temperature"] = k - 273;
    jglb["temperature"]["current"] = k - 273;
  }

  jout("Available Spare:                    %u%%\n", smart_log.avail_spare);
  jref["available_spare"] = smart_log.avail_spare;
  jout("Available Spare Threshold:          %u%%\n", smart_log.spare_thresh);
  jref["available_spare_threshold"] = smart_log.spare_thresh;
  jglb["spare_available"] += {
    {"current_percent", smart_log.avail_spare},
    {"threshold_percent", smart_log.spare_thresh}
  };
  jout("Percentage Used:                    %u%%\n", smart_log.percent_used);
  jref["percentage_used"] = smart_log.percent_used;
  jglb["endurance_used"]["current_percent"] = smart_log.percent_used;
  jout("Data Units Read:                    %s\n", uile128_to_str(buf,
    smart_log.data_units_read, 1000*512));
  jref["data_units_read"].set_unsafe_uile128(smart_log.data_units_read);
  jglb["host_reads"]["units"].set_unsafe_uile128(smart_log.data_units_read);
  jglb["host_reads"]["bytes_per_unit"] = 1000*512;
  jglb["host_reads"]["string"] = format_capacity(buf, sizeof(buf),
    uile128_clamp_to_uint64(smart_log.data_units_read) * (1000*512), ".");
  jout("Data Units Written:                 %s\n", uile128_to_str(buf,
    smart_log.data_units_written, 1000*512));
  jref["data_units_written"].set_unsafe_uile128(smart_log.data_units_written);
  jglb["host_writes"]["units"].set_unsafe_uile128(smart_log.data_units_written);
  jglb["host_writes"]["bytes_per_unit"] = 1000*512;
  jglb["host_writes"]["string"] = format_capacity(buf, sizeof(buf),
    uile128_clamp_to_uint64(smart_log.data_units_written) * (1000*512), ".");
  jout("Host Read Commands:                 %s\n", uile128_to_str(buf, smart_log.host_reads));
  jref["host_reads"].set_unsafe_uile128(smart_log.host_reads);
  jglb["host_reads"]["commands"].set_unsafe_uile128(smart_log.host_reads);
  jout("Host Write Commands:                %s\n", uile128_to_str(buf, smart_log.host_writes));
  jref["host_writes"].set_unsafe_uile128(smart_log.host_writes);
  jglb["host_writes"]["commands"].set_unsafe_uile128(smart_log.host_writes);
  jout("Controller Busy Time:               %s\n", uile128_to_str(buf, smart_log.ctrl_busy_time));
  jref["controller_busy_time"].set_unsafe_uile128(smart_log.ctrl_busy_time);
  jout("Power Cycles:                       %s\n", uile128_to_str(buf, smart_log.power_cycles));
  jref["power_cycles"].set_unsafe_uile128(smart_log.power_cycles);
  jglb["power_cycle_count"].set_if_safe_uile128(smart_log.power_cycles);
  jout("Power On Hours:                     %s\n", uile128_to_str(buf, smart_log.power_on_hours));
  jref["power_on_hours"].set_unsafe_uile128(smart_log.power_on_hours);
  jglb["power_on_time"]["hours"].set_if_safe_uile128(smart_log.power_on_hours);
  jout("Unsafe Shutdowns:                   %s\n", uile128_to_str(buf, smart_log.unsafe_shutdowns));
  jref["unsafe_shutdowns"].set_unsafe_uile128(smart_log.unsafe_shutdowns);
  jout("Media and Data Integrity Errors:    %s\n", uile128_to_str(buf, smart_log.media_errors));
  jref["media_errors"].set_unsafe_uile128(smart_log.media_errors);
  jout("Error Information Log Entries:      %s\n", uile128_to_str(buf, smart_log.num_err_log_entries));
  jref["num_err_log_entries"].set_unsafe_uile128(smart_log.num_err_log_entries);

  // Temperature thresholds are optional
  if (show_all || id_ctrl.wctemp || smart_log.warning_temp_time) {
    jout("Warning  Comp. Temperature Time:    %d\n", smart_log.warning_temp_time);
    jref["warning_temp_time"] = smart_log.warning_temp_time;
  }
  if (show_all || id_ctrl.cctemp || smart_log.critical_comp_time) {
    jout("Critical Comp. Temperature Time:    %d\n", smart_log.critical_comp_time);
    jref["critical_comp_time"] = smart_log.critical_comp_time;
  }

  // Temperature sensors are optional
  for (int i = 0; i < 8; i++) {
    k = smart_log.temp_sensor[i];
    if (show_all || k) {
      jout("Temperature Sensor %d:               %s\n", i + 1,
           kelvin_to_str(buf, k));
      if (k)
        jref["temperature_sensors"][i] = k - 273;
    }
  }

  // Thermal management values are optional (NVMe 1.3)
  if (   show_all
      || smart_log.thm_temp1_trans_count || smart_log.thm_temp1_total_time
      || smart_log.thm_temp2_trans_count || smart_log.thm_temp2_total_time) {
    jout("Thermal Temp. 1 Transition Count:   %d\n", smart_log.thm_temp1_trans_count);
    jout("Thermal Temp. 1 Total Time:         %d\n", smart_log.thm_temp1_total_time);
    jout("Thermal Temp. 2 Transition Count:   %d\n", smart_log.thm_temp2_trans_count);
    jout("Thermal Temp. 2 Total Time:         %d\n", smart_log.thm_temp2_total_time);
    jref += {
      { "thermal_mgmt_temperature_1_transition_count", smart_log.thm_temp1_trans_count },
      { "thermal_mgmt_temperature_1_total_time", smart_log.thm_temp1_total_time },
      { "thermal_mgmt_temperature_2_transition_count", smart_log.thm_temp2_trans_count },
      { "thermal_mgmt_temperature_2_total_time", smart_log.thm_temp2_total_time }
    };
  }
  jout("\n");
}

static void print_error_log(const nvme_error_log_page * error_log,
  unsigned read_entries, unsigned max_entries)
{
  // Figure 93 of NVM Express Base Specification Revision 1.3d, March 20, 2019
  // Figure 197 of NVM Express Base Specification Revision 1.4c, March 9, 2021
  json::ref jref = jglb["nvme_error_information_log"];
  jout("Error Information (NVMe Log 0x01, %u of %u entries)\n",
       read_entries, max_entries);

  // Search last valid entry
  unsigned valid_entries = read_entries;
  while (valid_entries && !error_log[valid_entries-1].error_count)
    valid_entries--;

  unsigned unread_entries = 0;
  if (valid_entries == read_entries && read_entries < max_entries)
    unread_entries = max_entries - read_entries;
  jref += {
    { "size", max_entries },
    { "read", read_entries },
    { "unread", unread_entries },
  };

  if (!valid_entries) {
    jout("No Errors Logged\n\n");
    return;
  }

  jout("Num   ErrCount  SQId   CmdId  Status  PELoc          LBA  NSID    VS  Message\n");
  int unused = 0;
  for (unsigned i = 0; i < valid_entries; i++) {
    const nvme_error_log_page & e = error_log[i];
    if (!e.error_count) {
      // unused or invalid entry
      unused++;
      continue;
    }
    if (unused) {
      jout("  - [%d unused entr%s]\n", unused, (unused == 1 ? "y" : "ies"));
      unused = 0;
    }

    json::ref jrefi = jref["table"][i];
    jrefi["error_count"] = e.error_count;
    const char * msg = "-"; char msgbuf[64]{};
    char sq[16] = "-", cm[16] = "-", st[16] = "-", pe[16] = "-";
    char lb[32] = "-", ns[16] = "-", vs[8] = "-";
    if (e.sqid != 0xffff) {
      snprintf(sq, sizeof(sq), "%d", e.sqid);
      jrefi["submission_queue_id"] = e.sqid;
    }
    if (e.cmdid != 0xffff) {
      snprintf(cm, sizeof(cm), "0x%04x", e.cmdid);
      jrefi["command_id"] = e.cmdid;
    }
    if (e.status_field != 0xffff) {
      snprintf(st, sizeof(st), "0x%04x", e.status_field);
      uint16_t s = e.status_field >> 1;
      msg = nvme_status_to_info_str(msgbuf, s);
      jrefi += {
        { "status_field", {
          { "value", s },
          { "do_not_retry", !!(s & 0x4000) },
          { "status_code_type", (s >> 8) & 0x7 },
          { "status_code" , (uint8_t)s },
          { "string", msg }
        }},
        { "phase_tag", !!(e.status_field & 0x0001) }
      };
    }
    if (e.parm_error_location != 0xffff) {
      snprintf(pe, sizeof(pe), "0x%03x", e.parm_error_location);
      jrefi["parm_error_location"] = e.parm_error_location;
    }
    if (e.lba != 0xffffffffffffffffULL) {
      snprintf(lb, sizeof(lb), "%" PRIu64, e.lba);
      jrefi["lba"]["value"].set_unsafe_uint64(e.lba);
    }
    if (e.nsid != nvme_broadcast_nsid) {
      snprintf(ns, sizeof(ns), "%u", e.nsid);
      jrefi["nsid"] = e.nsid;
    }
    if (e.vs != 0x00) {
      snprintf(vs, sizeof(vs), "0x%02x", e.vs);
      jrefi["vendor_specific"] = e.vs;
    }
    // TODO: TRTYPE, command/transport specific information

    jout("%3u %10" PRIu64 " %5s %7s %7s %6s %12s %5s %5s  %s\n",
         i, e.error_count, sq, cm, st, pe, lb, ns, vs, msg);
  }

  if (unread_entries)
    jout("... (%u entries not read)\n", unread_entries);
  jout("\n");
}

static void print_self_test_log(const nvme_self_test_log & self_test_log, unsigned nsid)
{
  // Figure 99 of NVM Express Base Specification Revision 1.3d, March 20, 2019
  // Figure 203 of NVM Express Base Specification Revision 1.4c, March 9, 2021
  json::ref jref = jglb["nvme_self_test_log"];
  jout("Self-test Log (NVMe Log 0x06, NSID 0x%x)\n", nsid);
  jref["nsid"] = (nsid != nvme_broadcast_nsid ? (int64_t)nsid : -1);

  const char * s; char buf[32];
  switch (self_test_log.current_operation & 0xf) {
    case 0x0: s = "No self-test in progress"; break;
    case 0x1: s = "Short self-test in progress"; break;
    case 0x2: s = "Extended self-test in progress"; break;
    case 0xe: s = "Vendor specific self-test in progress"; break;
    default:  snprintf(buf, sizeof(buf), "Unknown status (0x%x)",
                       self_test_log.current_operation & 0xf);
              s = buf; break;
  }
  jout("Self-test status: %s", s);
  jref["current_self_test_operation"] += {
    { "value", self_test_log.current_operation & 0xf },
    { "string", s }
  };
  if (self_test_log.current_operation & 0xf) {
    jout(" (%d%% completed)", self_test_log.current_completion & 0x7f);
    jref["current_self_test_completion_percent"] = self_test_log.current_completion & 0x7f;
  }
  jout("\n");

  int cnt = 0;
  for (unsigned i = 0; i < 20; i++) {
    const nvme_self_test_result & r = self_test_log.results[i];
    uint8_t op = r.self_test_status >> 4;
    uint8_t res = r.self_test_status & 0xf;
    if (!op || res == 0xf)
      continue; // unused entry

    json::ref jrefi = jref["table"][i];
    const char * t; char buf2[32];
    switch (op) {
      case 0x1: t = "Short"; break;
      case 0x2: t = "Extended"; break;
      case 0xe: t = "Vendor specific"; break;
      default:  snprintf(buf2, sizeof(buf2), "Unknown (0x%x)", op);
                t = buf2; break;
    }

    switch (res) {
      case 0x0: s = "Completed without error"; break;
      case 0x1: s = "Aborted: Self-test command"; break;
      case 0x2: s = "Aborted: Controller Reset"; break;
      case 0x3: s = "Aborted: Namespace removed"; break;
      case 0x4: s = "Aborted: Format NVM command"; break;
      case 0x5: s = "Fatal or unknown test error"; break;
      case 0x6: s = "Completed: unknown failed segment"; break;
      case 0x7: s = "Completed: failed segments"; break;
      case 0x8: s = "Aborted: unknown reason"; break;
      case 0x9: s = "Aborted: sanitize operation"; break;
      default:  snprintf(buf, sizeof(buf), "Unknown result (0x%x)", res);
                s = buf; break;
    }

    uint64_t poh = uile64_to_uint(r.power_on_hours);

    jrefi += {
      { "self_test_code", { { "value", op }, { "string", t } } },
      { "self_test_result", { { "value", res }, { "string", s } } },
      { "power_on_hours", poh }
    };

    char sg[8] = "-", ns[16] = "-", lb[32] = "-", st[8] = "-", sc[8] = "-";
    if (res == 0x7) {
      snprintf(sg, sizeof(sg), "%d", r.segment);
      jrefi["segment"] = r.segment;
    }
    if (r.valid & 0x01) {
      if (r.nsid == nvme_broadcast_nsid)
        ns[0] = '*', ns[1] = 0;
      else
        snprintf(ns, sizeof(ns), "%u", r.nsid);
      // Broadcast = -1
      jrefi["nsid"] = (r.nsid != nvme_broadcast_nsid ? (int64_t)r.nsid : -1);
    }
    if (r.valid & 0x02) {
      uint64_t lba = uile64_to_uint(r.lba);
      snprintf(lb, sizeof(lb), "%" PRIu64, lba);
      jrefi["lba"] = lba;
    }
    if (r.valid & 0x04) {
      snprintf(st, sizeof(st), "0x%x", r.status_code_type);
      jrefi["status_code_type"] = r.status_code_type;
    }
    if (r.valid & 0x08) {
      snprintf(sc, sizeof(sc), "0x%02x", r.status_code);
      jrefi["status_code"] = r.status_code;
    }

    if (++cnt == 1)
      jout("Num  Test_Description  Status                       Power_on_Hours  Failing_LBA  NSID Seg SCT Code\n");
    jout("%2u   %-17s %-33s %9" PRIu64 " %12s %5s %3s %3s %4s\n", i, t, s, poh, lb, ns, sg, st, sc);
  }

  if (!cnt)
    jout("No Self-tests Logged\n");
  jout("\n");
}

// Print current values of NVMe features (Get Features, SEL=0).
// Only mandatory features and optional features indicated as supported by
// Identify Controller are read to avoid entries in the Error Information Log.
// Error Recovery (FID 0x05) is not read because some devices reject it and
// add an entry to the Error Information Log.
// Return false if no feature could be read (except if Get Features is not
// supported at all by the OS interface or USB bridge).
static bool print_features(nvme_device * device, const nvme_id_ctrl & id_ctrl)
{
  enum { f_arb = 0x01, f_pm = 0x02, f_temp = 0x04, f_vwc = 0x06,
         f_nq = 0x07, f_ic = 0x08, f_wa = 0x0a, f_aec = 0x0b, f_apst = 0x0c,
         f_hmb = 0x0d, f_hctm = 0x10 };
  static const struct {
    uint8_t fid; const char * name; const char * jname;
  } features[] = {
    { f_arb,  "Arbitration",                     "arbitration" },
    { f_pm,   "Power Management",                "power_management" },
    { f_temp, "Temperature Threshold",           "temperature_threshold" },
    { f_vwc,  "Volatile Write Cache",            "volatile_write_cache" },
    { f_nq,   "Number of Queues",                "number_of_queues" },
    { f_ic,   "Interrupt Coalescing",            "interrupt_coalescing" },
    { f_wa,   "Write Atomicity Normal",          "write_atomicity_normal" },
    { f_aec,  "Asynchronous Event Configuration","async_event_configuration" },
    { f_apst, "Autonomous Power State Transition","autonomous_power_state_transition" },
    { f_hmb,  "Host Memory Buffer",              "host_memory_buffer" },
    { f_hctm, "Host Controlled Thermal Mgmt",    "host_controlled_thermal_management" },
  };

  json::ref jref = jglb["nvme_features"];

  std::vector<uint8_t> data_buf(0x1000);
  char buf[64], buf2[64];
  const bool is_usb = !strncmp(device->get_dev_type(), "snt", 3);
  unsigned cnt = 0, cnt_ok = 0;
  for (const auto & f : features) {
    // Skip optional features which are not supported
    bool sup;
    switch (f.fid) {
      case f_vwc:  sup = !!(id_ctrl.vwc & 0x01); break;
      case f_apst: sup = !!(id_ctrl.apsta & 0x01); break;
      case f_hmb:  sup = !!id_ctrl.hmpre; break;
      case f_hctm: sup = !!(id_ctrl.hctma & 0x0001); break;
      default:     sup = true; break; // mandatory
    }
    if (!sup)
      continue;
    // Do not read features which return a data structure through USB bridges
    // because larger transfers may hang or reset the bridge (see sntjmicron)
    if (is_usb && (f.fid == f_apst || f.fid == f_hmb))
      continue;

    // Features which return a data structure: always provide a buffer because
    // the device transfers the data even if only the result value is used
    void * data = nullptr; unsigned size = 0;
    if (f.fid == f_apst) { data = data_buf.data(); size = 256; }
    else if (f.fid == f_hmb) { data = data_buf.data(); size = 0x1000; }

    uint32_t v = 0;
    bool ok = nvme_get_features(device, f.fid, 0, v, data, size);
    if (!cnt++) {
      if (!ok && device->get_errno() == ENOSYS) {
        // Not supported by OS interface or USB bridge: print one message only
        jinf("NVMe Features not available: %s\n\n", device->get_errmsg());
        return true;
      }
      jout("Supported Features (NVMe Get Features, current values)\n");
      jout("FID  Name                               Value\n");
    }
    json::ref jf = jref[f.jname];
    jf["fid"] = f.fid;
    if (!ok) {
      // Keep the error visible in JSON output, continue with next feature
      jout("0x%02x %-34s - (%s)\n", f.fid, f.name, device->get_errmsg());
      jf["read_error"] = device->get_errmsg();
      continue;
    }

    jf["value"] = v;
    cnt_ok++;

    std::string s;
    switch (f.fid) {
      case f_arb: {
          unsigned ab = v & 0x7;
          if (ab == 7)
            s = "Burst: no limit"; // JSON: value omitted
          else {
            s = strprintf("Burst: %u", 1U << ab);
            jf["arbitration_burst"] = 1U << ab;
          }
          // Weights are 0's based values
          unsigned lpw = ((v >> 8) & 0xff) + 1, mpw = ((v >> 16) & 0xff) + 1,
                   hpw = ((v >> 24) & 0xff) + 1;
          s += strprintf(", Weights Low: %u, Medium: %u, High: %u", lpw, mpw, hpw);
          jf["low_priority_weight"] = lpw;
          jf["medium_priority_weight"] = mpw;
          jf["high_priority_weight"] = hpw;
        }
        break;
      case f_pm:
        s = strprintf("Power State: %u, Workload Hint: %u", v & 0x1f, (v >> 5) & 0x7);
        jf["power_state"] = v & 0x1f;
        jf["workload_hint"] = (v >> 5) & 0x7;
        break;
      case f_temp:
        // TMPSEL=0, THSEL=0: Over Temperature Threshold of Composite Temperature.
        // The Under Temperature Threshold is not read because support is optional
        // and not indicated by Identify Controller.
        s = strprintf("Over: %s", kelvin_to_str(buf, v & 0xffff));
        if (v & 0xffff)
          jf["over_threshold"] = (int)(v & 0xffff) - 273;
        break;
      case f_vwc:
        s = ((v & 1) ? "Enabled" : "Disabled");
        jf["enabled"] = !!(v & 1);
        break;
      case f_nq:
        s = strprintf("Submission Queues: %u, Completion Queues: %u",
                      (v & 0xffff) + 1, (v >> 16) + 1);
        jf["submission_queues"] = (v & 0xffff) + 1;
        jf["completion_queues"] = (v >> 16) + 1;
        break;
      case f_ic:
        s = strprintf("Threshold: %u, Time: %u us", (v & 0xff) + 1, ((v >> 8) & 0xff) * 100);
        jf["threshold"] = (v & 0xff) + 1;
        jf["time_us"] = ((v >> 8) & 0xff) * 100;
        break;
      case f_wa:
        s = ((v & 1) ? "Disable Normal: yes" : "Disable Normal: no");
        jf["disable_normal"] = !!(v & 1);
        break;
      case f_aec:
        s = strprintf("SMART Warnings: 0x%02x%s%s%s%s", v & 0xff,
                      ((v & 0x100) ? ", Namespace Attr." : ""),
                      ((v & 0x200) ? ", Firmware Act." : ""),
                      ((v & 0x400) ? ", Telemetry Log" : ""),
                      ((v & ~0x7ffU) ? ", *Other*" : ""));
        jf["smart_warnings"] = v & 0xff;
        jf["namespace_attribute_notices"] = !!(v & 0x100);
        jf["firmware_activation_notices"] = !!(v & 0x200);
        jf["telemetry_log_notices"] = !!(v & 0x400);
        jf["other"] = v & ~0x7ffU;
        break;
      case f_apst:
        s = ((v & 1) ? "Enabled" : "Disabled");
        jf["enabled"] = !!(v & 1);
        break;
      case f_hmb:
        s = ((v & 1) ? "Enabled" : "Disabled");
        jf["enabled"] = !!(v & 1);
        if (v & 1) {
          // Host Memory Buffer Attributes: HSIZE in units of memory page size
          uint32_t hsize = sg_get_unaligned_le32(data_buf.data());
          s += strprintf(", Size: %u pages", hsize);
          jf["size_pages"] = hsize;
        }
        break;
      case f_hctm:
        if (!v)
          s = "Disabled";
        else
          s = strprintf("TMT1: %s, TMT2: %s", kelvin_to_str(buf, v >> 16),
                        kelvin_to_str(buf2, v & 0xffff));
        if (v >> 16)
          jf["tmt1"] = (int)(v >> 16) - 273;
        if (v & 0xffff)
          jf["tmt2"] = (int)(v & 0xffff) - 273;
        break;
    }
    jout("0x%02x %-34s %s\n", f.fid, f.name, s.c_str());
  }

  jout("\n");
  return (cnt_ok > 0);
}

/////////////////////////////////////////////////////////////////////////////
// Additional NVMe logs (decoded from raw little endian buffers)

// Read complete log page, print error if incomplete
static bool read_nvme_log(nvme_device * device, unsigned char lid, std::vector<uint8_t> & buf,
                          bool lpo_sup, const char * name)
{
  unsigned n = nvme_read_log_page(device, nvme_broadcast_nsid, lid, buf.data(),
                                  buf.size(), lpo_sup);
  if (n < buf.size()) {
    jerr("Read %s (NVMe Log 0x%02x) failed: %s\n\n", name, lid, device->get_errmsg());
    return false;
  }
  return true;
}

// Copy printable ASCII string, remove trailing blanks
static std::string nvme_ascii(const uint8_t * p, unsigned len)
{
  std::string s;
  for (unsigned i = 0; i < len && p[i]; i++)
    s += ((' ' <= p[i] && p[i] <= '~') ? (char)p[i] : '?');
  while (!s.empty() && s.back() == ' ')
    s.pop_back();
  return s;
}

// Firmware Slot Information Log (0x03)
static bool print_fw_slot_log(nvme_device * device, const nvme_id_ctrl & id_ctrl, bool lpo_sup)
{
  std::vector<uint8_t> b(512);
  if (!read_nvme_log(device, 0x03, b, lpo_sup, "Firmware Slot Information Log"))
    return false;

  json::ref jref = jglb["nvme_firmware_slot_log"];
  unsigned active = b[0] & 0x7, next = (b[0] >> 4) & 0x7;
  unsigned nslots = (id_ctrl.frmw >> 1) & 0x7;
  if (!nslots)
    nslots = 7;
  bool slot1_ro = !!(id_ctrl.frmw & 0x01);

  jout("Firmware Slot Information (NVMe Log 0x03)\n");
  jout("Active Slot:     %u\n", active);
  jref["active_slot"] = active;
  if (next) {
    jout("Next Reset Slot: %u\n", next);
    jref["next_reset_slot"] = next;
  }
  jout("Slot Firmware\n");
  for (unsigned i = 0; i < nslots; i++) {
    std::string fw = nvme_ascii(b.data() + 8 + i * 8, 8);
    json::ref jrefi = jref["table"][i];
    jrefi["slot"] = i + 1;
    jrefi["active"] = (active == i + 1);
    if (i == 0)
      jrefi["read_only"] = slot1_ro;
    if (!fw.empty())
      jrefi["firmware"] = fw;
    std::string flags;
    if (active == i + 1)
      flags += " (active)";
    if (i == 0 && slot1_ro)
      flags += " (read-only)";
    if (flags.empty())
      jout(" %u   %s\n", i + 1, (fw.empty() ? "-" : fw.c_str()));
    else
      jout(" %u   %-8s%s\n", i + 1, (fw.empty() ? "-" : fw.c_str()), flags.c_str());
  }
  jout("\n");
  return true;
}

static const char * nvme_admin_cmd_name(unsigned op)
{
  switch (op) {
    case 0x00: return "Delete I/O Submission Queue";
    case 0x01: return "Create I/O Submission Queue";
    case 0x02: return "Get Log Page";
    case 0x04: return "Delete I/O Completion Queue";
    case 0x05: return "Create I/O Completion Queue";
    case 0x06: return "Identify";
    case 0x08: return "Abort";
    case 0x09: return "Set Features";
    case 0x0a: return "Get Features";
    case 0x0c: return "Asynchronous Event Request";
    case 0x0d: return "Namespace Management";
    case 0x10: return "Firmware Commit";
    case 0x11: return "Firmware Image Download";
    case 0x14: return "Device Self-test";
    case 0x15: return "Namespace Attachment";
    case 0x18: return "Keep Alive";
    case 0x19: return "Directive Send";
    case 0x1a: return "Directive Receive";
    case 0x1c: return "Virtualization Management";
    case 0x1d: return "NVMe-MI Send";
    case 0x1e: return "NVMe-MI Receive";
    case 0x20: return "Capacity Management";
    case 0x24: return "Lockdown";
    case 0x7c: return "Doorbell Buffer Config";
    case 0x7f: return "Fabrics Commands";
    case 0x80: return "Format NVM";
    case 0x81: return "Security Send";
    case 0x82: return "Security Receive";
    case 0x84: return "Sanitize";
    case 0x86: return "Get LBA Status";
    default:   return (op >= 0xc0 ? "Vendor specific" : "Unknown");
  }
}

static const char * nvme_io_cmd_name(unsigned op)
{
  switch (op) {
    case 0x00: return "Flush";
    case 0x01: return "Write";
    case 0x02: return "Read";
    case 0x04: return "Write Uncorrectable";
    case 0x05: return "Compare";
    case 0x08: return "Write Zeroes";
    case 0x09: return "Dataset Management";
    case 0x0c: return "Verify";
    case 0x0d: return "Reservation Register";
    case 0x0e: return "Reservation Report";
    case 0x11: return "Reservation Acquire";
    case 0x15: return "Reservation Release";
    case 0x18: return "Cancel";
    case 0x19: return "Copy";
    default:   return (op >= 0x80 ? "Vendor specific" : "Unknown");
  }
}

// Commands Supported and Effects Log (0x05)
static bool print_cmd_effects_log(nvme_device * device, bool lpo_sup)
{
  // USB bridges may truncate the log without returning an error
  if (!strncmp(device->get_dev_type(), "snt", 3)) {
    jerr("Commands Supported and Effects Log cannot be read through USB bridges\n\n");
    return false;
  }

  std::vector<uint8_t> b(4096);
  if (!read_nvme_log(device, 0x05, b, lpo_sup, "Commands Supported and Effects Log"))
    return false;

  json::ref jref = jglb["nvme_commands_supported_and_effects_log"];
  jout("Commands Supported and Effects (NVMe Log 0x05)\n");
  for (int io = 0; io < 2; io++) {
    jout("%s Commands:\n", (!io ? "Admin" : "I/O"));
    jout("Opcode Name                          Effects\n");
    json::ref jtab = jref[(!io ? "admin_commands" : "io_commands")];
    unsigned cnt = 0;
    for (unsigned op = 0; op < 256; op++) {
      uint32_t e = sg_get_unaligned_le32(b.data() + io * 1024 + op * 4);
      if (!(e & 0x1)) // CSUPP
        continue;
      const char * name = (!io ? nvme_admin_cmd_name(op) : nvme_io_cmd_name(op));
      std::string s;
      if (e & 0x02) s += " LBCC";
      if (e & 0x04) s += " NCC";
      if (e & 0x08) s += " NIC";
      if (e & 0x10) s += " CCC";
      unsigned cse = (e >> 16) & 0x7;
      if (cse) s += strprintf(" CSE:%u", cse);
      if (e & 0x80000) s += " UUID";
      jout(" 0x%02x  %-30s%s\n", op, name, (s.empty() ? " -" : s.c_str()));
      json::ref jrefi = jtab[cnt++];
      jrefi["opcode"] = op;
      jrefi["name"] = name;
      jrefi["value"] = e;
    }
    if (!cnt)
      jout(" (none)\n");
  }
  jout("Effects: LBCC: Logical Block Content Change, NCC: Namespace Capability Change,\n"
       "         NIC: Namespace Inventory Change, CCC: Controller Capability Change,\n"
       "         CSE: Command Submission and Execution restrictions, UUID: UUID Selection\n\n");
  return true;
}

// Telemetry Controller-Initiated Log (0x08), header only
static bool print_telemetry_ctrl_log(nvme_device * device, bool lpo_sup)
{
  // USB bridges may not pass Retain Asynchronous Event (RAE), see nvme_read_log_page_1()
  if (!strncmp(device->get_dev_type(), "snt", 3)) {
    jerr("Telemetry Controller-Initiated Log cannot be safely read through USB bridges\n\n");
    return false;
  }

  std::vector<uint8_t> b(512);
  if (!read_nvme_log(device, 0x08, b, lpo_sup, "Telemetry Controller-Initiated Log"))
    return false;

  json::ref jref = jglb["nvme_telemetry_controller_initiated_log"];
  jout("Telemetry Controller-Initiated Log (NVMe Log 0x08, header)\n");
  if (b[0] != 0x08)
    jout("Warning: unexpected Log Identifier 0x%02x\n", b[0]);
  jref["log_identifier"] = b[0];
  unsigned oui = b[5] | (b[6] << 8) | (b[7] << 16);
  unsigned da1 = sg_get_unaligned_le16(b.data() +  8);
  unsigned da2 = sg_get_unaligned_le16(b.data() + 10);
  unsigned da3 = sg_get_unaligned_le16(b.data() + 12);
  uint32_t da4 = sg_get_unaligned_le32(b.data() + 16);
  jout("IEEE OUI Identifier:                0x%06x\n", oui);
  jref["ieee_oui_identifier"] = oui;
  jout("Data Area 1 Last Block:             %u\n", da1);
  jout("Data Area 2 Last Block:             %u\n", da2);
  jout("Data Area 3 Last Block:             %u\n", da3);
  jref["data_area_1_last_block"] = da1;
  jref["data_area_2_last_block"] = da2;
  jref["data_area_3_last_block"] = da3;
  if (da4) {
    jout("Data Area 4 Last Block:             %u\n", da4);
    jref["data_area_4_last_block"] = da4;
  }
  jout("Data Available:                     %s\n", (b[382] ? "Yes" : "No"));
  jout("Data Generation Number:             %u\n", b[383]);
  jref["data_available"] = !!b[382];
  jref["data_generation_number"] = b[383];
  // Reason Identifier: skip if empty (all zero or blank)
  bool rsn = false, printable = true;
  for (unsigned i = 384; i < 512; i++) {
    if (b[i] && b[i] != ' ')
      rsn = true;
    if (b[i] && !(' ' <= b[i] && b[i] <= '~'))
      printable = false;
  }
  if (rsn) {
    if (printable) {
      std::string r = nvme_ascii(b.data() + 384, 128);
      jout("Reason Identifier:                  %s\n", r.c_str());
      jref["reason_identifier"] = r;
    }
    else {
      jout("Reason Identifier:\n");
      dStrHex(b.data() + 384, 128, 0);
      for (unsigned i = 0; i < 128; i++)
        jref["reason_identifier_raw"][i] = b[384 + i];
    }
  }
  jout("\n");
  return true;
}

static const char * fmt_est_time(char (& buf)[32], uint32_t t)
{
  if (t == 0xffffffff)
    return "not reported";
  if (!t)
    return "0 (completes with command)";
  snprintf(buf, sizeof(buf), "%u s", t);
  return buf;
}

// Sanitize Status Log (0x81)
static bool print_sanitize_log(nvme_device * device, const nvme_id_ctrl & id_ctrl, bool lpo_sup)
{
  std::vector<uint8_t> b(512);
  if (!read_nvme_log(device, 0x81, b, lpo_sup, "Sanitize Status Log"))
    return false;

  json::ref jref = jglb["nvme_sanitize_status_log"];
  unsigned sprog = sg_get_unaligned_le16(b.data() + 0);
  unsigned sstat = sg_get_unaligned_le16(b.data() + 2);
  unsigned st = sstat & 0x7;
  static const char * const status_names[] = {
    "Never sanitized", "Completed successfully", "In progress", "Failed",
    "Completed successfully (No-Deallocate ignored)"
  };
  const char * stn = (st < 5 ? status_names[st] : "Reserved");
  uint32_t cap = id_ctrl.sanicap;

  jout("Sanitize Status (NVMe Log 0x81)\n");
  std::string caps;
  if (cap & 0x1) caps += " Crypto_Erase";
  if (cap & 0x2) caps += " Block_Erase";
  if (cap & 0x4) caps += " Overwrite";
  jout("Sanitize Capabilities:             %s\n", caps.c_str());
  jout("Most Recent Sanitize Operation:     %s", stn);
  if (st == 2)
    jout(" (%u%%)", (unsigned)(sprog * 100ULL / 65536));
  jout("\n");
  jref["status"]["value"] = st;
  jref["status"]["string"] = stn;
  if (st == 2)
    jref["progress_percent"] = (unsigned)(sprog * 100ULL / 65536);
  if ((sstat >> 3) & 0x1f) {
    jout("Overwrite Passes Completed:         %u\n", (sstat >> 3) & 0x1f);
    jref["overwrite_passes_completed"] = (sstat >> 3) & 0x1f;
  }
  jout("Global Data Erased:                 %s\n", ((sstat & 0x100) ? "Yes" : "No"));
  jref["global_data_erased"] = !!(sstat & 0x100);

  char tb[32];
  static const struct { unsigned off, capbit; const char * name, * jname; } est[] = {
    {  8, 0x4, "Overwrite",                 "overwrite" },
    { 12, 0x2, "Block Erase",               "block_erase" },
    { 16, 0x1, "Crypto Erase",              "crypto_erase" },
    { 20, 0x4, "Overwrite No-Dealloc",      "overwrite_no_deallocate" },
    { 24, 0x2, "Block Erase No-Dealloc",    "block_erase_no_deallocate" },
    { 28, 0x1, "Crypto Erase No-Dealloc",   "crypto_erase_no_deallocate" },
  };
  // No-Deallocate estimates are only valid if NODMMAS (SANICAP bits 31:30) is 10b
  bool nd_valid = (((cap >> 30) & 0x3) == 0x2);
  for (const auto & e : est) {
    if (!(cap & e.capbit))
      continue;
    if (e.off >= 20 && !nd_valid)
      continue;
    uint32_t t = sg_get_unaligned_le32(b.data() + e.off);
    jout("Est. Time %-26s%s\n", (std::string(e.name) + ":").c_str(), fmt_est_time(tb, t));
    if (t != 0xffffffff)
      jref["estimated_time_seconds"][e.jname] = t;
  }
  jout("\n");
  return true;
}

// OCP Datacenter NVMe SSD: SMART / Health Information Extended (0xC0)
static bool print_ocp_smart_log(nvme_device * device, bool lpo_sup)
{
  std::vector<uint8_t> b(512);
  if (!read_nvme_log(device, 0xc0, b, lpo_sup, "OCP SMART / Health Information Extended Log"))
    return false;

  static const uint8_t guid[16] = {
    0xc5, 0xaf, 0x10, 0x28, 0xea, 0xbf, 0xf2, 0xa4,
    0x9c, 0x4f, 0x6f, 0x7c, 0xc9, 0x14, 0xd5, 0xaf
  };
  json::ref jref = jglb["nvme_ocp_smart_extended_log"];
  jout("OCP SMART / Health Information Extended (NVMe Log 0xC0)\n");
  jref["guid_valid"] = !memcmp(b.data() + 496, guid, sizeof(guid));
  if (memcmp(b.data() + 496, guid, sizeof(guid))) {
    jout("Log Page GUID does not match, vendor specific format:\n");
    dStrHex(b.data(), 512, 0);
    for (unsigned i = 0; i < 512; i++)
      jref["raw"][i] = b[i];
    jout("\n");
    return true;
  }

  const uint8_t * p = b.data();
  char buf[64];
  auto u48 = [](const uint8_t * q) -> uint64_t {
    return sg_get_unaligned_le32(q) | ((uint64_t)sg_get_unaligned_le16(q + 4) << 32);
  };
  auto line128 = [&](const char * name, const char * jname, unsigned off, unsigned bpu) {
    uint64_t lo = sg_get_unaligned_le64(p + off), hi = sg_get_unaligned_le64(p + off + 8);
    jout("%-36s%s\n", name, uint128_format_with_sep_and_cap(buf, hi, lo, bpu));
    jref[jname].set_unsafe_uint128(hi, lo);
  };
  auto line64 = [&](const char * name, const char * jname, uint64_t v) {
    jout("%-36s%s\n", name, format_with_thousands_sep(buf, sizeof(buf), v));
    jref[jname].set_unsafe_uint64(v);
  };

  unsigned lpver = sg_get_unaligned_le16(p + 494);
  jout("Log Page Version:                   %u\n", lpver);
  jref["log_page_version"] = lpver;
  jout("DSSD Specification Version:         %u.%u.%u.%u\n", p[103],
       sg_get_unaligned_le16(p + 101), sg_get_unaligned_le16(p + 99), p[98]);
  jref["dssd_specification_version"] = strprintf("%u.%u.%u.%u", p[103],
    sg_get_unaligned_le16(p + 101), sg_get_unaligned_le16(p + 99), p[98]);
  line128("Physical Media Units Written:", "physical_media_units_written", 0, 1);
  line128("Physical Media Units Read:", "physical_media_units_read", 16, 1);
  jout("%-36s%" PRIu64 " (normalized: %u)\n", "Bad User NAND Blocks:", u48(p + 32),
       sg_get_unaligned_le16(p + 38));
  jref["bad_user_nand_blocks"]["raw"].set_unsafe_uint64(u48(p + 32));
  jref["bad_user_nand_blocks"]["normalized"] = sg_get_unaligned_le16(p + 38);
  jout("%-36s%" PRIu64 " (normalized: %u)\n", "Bad System NAND Blocks:", u48(p + 40),
       sg_get_unaligned_le16(p + 46));
  jref["bad_system_nand_blocks"]["raw"].set_unsafe_uint64(u48(p + 40));
  jref["bad_system_nand_blocks"]["normalized"] = sg_get_unaligned_le16(p + 46);
  line64("XOR Recovery Count:", "xor_recovery_count", sg_get_unaligned_le64(p + 48));
  line64("Uncorrectable Read Error Count:", "uncorrectable_read_error_count", sg_get_unaligned_le64(p + 56));
  line64("Soft ECC Error Count:", "soft_ecc_error_count", sg_get_unaligned_le64(p + 64));
  line64("End to End Detected Errors:", "end_to_end_detected_errors", sg_get_unaligned_le32(p + 72));
  line64("End to End Corrected Errors:", "end_to_end_corrected_errors", sg_get_unaligned_le32(p + 76));
  jout("%-36s%u%%\n", "System Data Used:", p[80]);
  jref["system_data_used_percent"] = p[80];
  line64("Refresh Counts:", "refresh_counts", sg_get_unaligned_le32(p + 81) | ((uint64_t)sg_get_unaligned_le16(p + 85) << 32) | ((uint64_t)p[87] << 48));
  line64("User Data Erase Count (max):", "user_data_erase_count_max", sg_get_unaligned_le32(p + 88));
  line64("User Data Erase Count (min):", "user_data_erase_count_min", sg_get_unaligned_le32(p + 92));
  jout("%-36s%u (current status: 0x%02x)\n", "Thermal Throttling Events:", p[96], p[97]);
  jref["thermal_throttling"]["events"] = p[96];
  jref["thermal_throttling"]["status"] = p[97];
  line64("PCIe Correctable Error Count:", "pcie_correctable_error_count", sg_get_unaligned_le64(p + 104));
  line64("Incomplete Shutdowns:", "incomplete_shutdowns", sg_get_unaligned_le32(p + 112));
  jout("%-36s%u%%\n", "Free Blocks:", p[120]);
  jref["free_blocks_percent"] = p[120];
  unsigned caph = sg_get_unaligned_le16(p + 128);
  if (caph == 0xffff) // No capacitor
    jout("%-36s-\n", "Capacitor Health:");
  else {
    jout("%-36s%u%%\n", "Capacitor Health:", caph);
    jref["capacitor_health_percent"] = caph;
  }
  line64("Unaligned I/O:", "unaligned_io", sg_get_unaligned_le64(p + 136));
  line64("Security Version Number:", "security_version_number", sg_get_unaligned_le64(p + 144));
  line64("Total NUSE:", "total_nuse", sg_get_unaligned_le64(p + 152));
  line128("PLP Start Count:", "plp_start_count", 160, 0);
  line128("Endurance Estimate:", "endurance_estimate", 176, 0);
  line64("PCIe Link Retraining Count:", "pcie_link_retraining_count", sg_get_unaligned_le64(p + 192));
  line64("Power State Change Count:", "power_state_change_count", sg_get_unaligned_le64(p + 200));
  jout("\n");
  return true;
}

int nvmePrintMain(nvme_device * device, const nvme_print_options & options)
{
  if (!(   options.drive_info || options.drive_capabilities
        || options.smart_check_status || options.smart_vendor_attrib
        || options.smart_selftest_log || options.error_log_entries
        || options.log_page_size || options.smart_selftest_type
        || options.get_features
        || options.fw_slot_log
        || options.cmd_effects_log
        || options.telemetry_log
        || options.sanitize_log
        || options.ocp_smart_log                                   )) {
    pout("NVMe device successfully opened\n\n"
         "Use 'smartctl -a' (or '-x') to print SMART (and more) information\n\n");
    return 0;
  }

  // Show unset optional values only if debugging is enabled
  bool show_all = (nvme_debugmode > 0);

  // Read Identify Controller always
  nvme_id_ctrl id_ctrl;
  if (!nvme_read_id_ctrl(device, id_ctrl)) {
    jerr("Read NVMe Identify Controller failed: %s\n", device->get_errmsg());
    return FAILID;
  }

  // Print Identify Controller/Namespace info
  if (options.drive_info || options.drive_capabilities) {
    pout("=== START OF INFORMATION SECTION ===\n");
    nvme_id_ns id_ns; memset(&id_ns, 0, sizeof(id_ns));

    unsigned nsid = device->get_nsid();
    if (nsid == nvme_broadcast_nsid) {
      // Broadcast namespace
      if (!id_ctrl.nn) {
        // No namespaces, don't print namespace information
        nsid = 0;
      }
      else if (id_ctrl.nn == 1) {
        // No namespace management, get size from single namespace
        nsid = 1;
        if (!nvme_read_id_ns(device, nsid, id_ns))
          nsid = 0;
      }
    }
    else {
        // Identify current namespace
        if (!nvme_read_id_ns(device, nsid, id_ns)) {
          jerr("Read NVMe Identify Namespace 0x%x failed: %s\n", nsid, device->get_errmsg());
          return FAILID;
        }
    }

    if (options.drive_info)
      print_drive_info(id_ctrl, id_ns, nsid, show_all);
    if (options.drive_capabilities)
      print_drive_capabilities(id_ctrl, id_ns, nsid, show_all);
    pout("\n");
  }

  if (   options.smart_check_status || options.smart_vendor_attrib
      || options.error_log_entries || options.smart_selftest_log  )
    pout("=== START OF SMART DATA SECTION ===\n");

  // Print SMART Status and SMART/Health Information
  int retval = 0;
  if (options.smart_check_status || options.smart_vendor_attrib) {
    // Use individual NSID if SMART/Health Information per namespace is supported
    unsigned smart_log_nsid = ((id_ctrl.lpa & 0x01) ? device->get_nsid()
                               : nvme_broadcast_nsid                    );

    nvme_smart_log smart_log;
    if (!nvme_read_smart_log(device, smart_log_nsid, smart_log)) {
      jerr("Read NVMe SMART/Health Information (NSID 0x%x) failed: %s\n\n", smart_log_nsid,
           device->get_errmsg());
      return FAILSMART;
    }

    if (options.smart_check_status) {
      print_critical_warning(smart_log.critical_warning);
      if (smart_log.critical_warning)
        retval |= FAILSTATUS;
    }

    if (options.smart_vendor_attrib) {
      print_smart_log(smart_log, id_ctrl, smart_log_nsid, show_all);
    }
  }

  // Print current values of features
  if (options.get_features) {
    if (!print_features(device, id_ctrl))
      retval |= FAILSMART;
  }

  // Check for Log Page Offset support
  bool lpo_sup = !!(id_ctrl.lpa & 0x04);

  // Print Error Information Log
  if (options.error_log_entries) {
    // Assume missing log if only one entry is reported (id_ctrl.elpe = 0).
    // This log is mandatory but some devices which emulate NVMe SMART/Health
    // Information do not provide it.
    if (!(id_ctrl.elpe || options.error_log_entries == 1))
      pout("Error Information (NVMe Log 0x01) not supported"
           " (guessed, override with '-l error,1')\n\n");
    else {
      unsigned max_entries = id_ctrl.elpe + 1; // 0's based value
      unsigned want_entries = options.error_log_entries;
      if (want_entries > max_entries)
        want_entries = max_entries;
      std::vector<uint8_t> error_log_buf(want_entries * sizeof(nvme_error_log_page));
      nvme_error_log_page * error_log =
        reinterpret_cast<nvme_error_log_page *>(error_log_buf.data());

      unsigned read_entries = nvme_read_error_log(device, error_log, want_entries, lpo_sup);
      if (!read_entries) {
        jerr("Read %u entries from Error Information Log failed: %s\n\n",
             want_entries, device->get_errmsg());
        return retval | FAILSMART;
      }
      if (read_entries < want_entries)
        jerr("Read Error Information Log failed, %u entries missing: %s\n",
             want_entries - read_entries, device->get_errmsg());

      print_error_log(error_log, read_entries, max_entries);
    }
  }

  // Check for self-test support
  bool self_test_sup = !!(id_ctrl.oacs & 0x0010);

  // Read and print Self-test log, check for running test
  int self_test_completion = -1;
  if (options.smart_selftest_log || options.smart_selftest_type) {
    if (!self_test_sup)
      pout("Self-tests not supported\n\n");
    else {
      nvme_self_test_log self_test_log;
      unsigned self_test_log_nsid = nvme_broadcast_nsid;
      if (!nvme_read_self_test_log(device, self_test_log_nsid, self_test_log)) {
        jerr("Read Self-test Log failed: %s\n\n", device->get_errmsg());
        return retval | FAILSMART;
      }

      if (options.smart_selftest_log)
        print_self_test_log(self_test_log, self_test_log_nsid);

      if (self_test_log.current_operation & 0xf)
        self_test_completion = self_test_log.current_completion & 0x7f;
    }
  }

  // Print additional logs
  if (options.fw_slot_log) {
    if (!print_fw_slot_log(device, id_ctrl, lpo_sup))
      retval |= FAILSMART;
  }
  if (options.cmd_effects_log) {
    if (!(id_ctrl.lpa & 0x02))
      jinf("Commands Supported and Effects Log not supported\n\n");
    else if (!print_cmd_effects_log(device, lpo_sup))
      retval |= FAILSMART;
  }
  if (options.telemetry_log) {
    if (!(id_ctrl.lpa & 0x08))
      jinf("Telemetry Controller-Initiated Log not supported\n\n");
    else if (!print_telemetry_ctrl_log(device, lpo_sup))
      retval |= FAILSMART;
  }
  if (options.sanitize_log) {
    if (!(id_ctrl.sanicap & 0x7)) {
      if (!options.sanitize_log_if_sup)
        jinf("Sanitize Status Log not supported\n\n");
    }
    else if (!print_sanitize_log(device, id_ctrl, lpo_sup))
      retval |= FAILSMART;
  }
  if (options.ocp_smart_log) {
    if (!print_ocp_smart_log(device, lpo_sup))
      retval |= FAILSMART;
  }

  // Dump log page
  if (options.log_page_size) {
    // Align size to dword boundary
    unsigned size = ((options.log_page_size + 4-1) / 4) * 4;
    std::vector<uint8_t> log_buf(size);

    unsigned nsid;
    switch (options.log_page) {
    case 1:
    case 2:
    case 3:
      nsid = nvme_broadcast_nsid;
      break;
    default:
      nsid = device->get_nsid();
      break;
    }
    unsigned read_bytes = nvme_read_log_page(device, nsid, options.log_page, log_buf.data(),
                                             size, lpo_sup);
    if (!read_bytes) {
      jerr("Read NVMe Log 0x%02x (NSID 0x%x) failed: %s\n\n", options.log_page, nsid,
           device->get_errmsg());
      return retval | FAILSMART;
    }
    if (read_bytes < size)
      jerr("Read NVMe Log 0x%02x failed, 0x%x bytes missing: %s\n",
           options.log_page, size - read_bytes, device->get_errmsg());

    pout("NVMe Log 0x%02x (NSID 0x%x, 0x%04x bytes)\n", options.log_page, nsid, read_bytes);
    dStrHex(log_buf.data(), read_bytes, 0);
    pout("\n");
  }

  // Start self-test
  if (self_test_sup && options.smart_selftest_type) {
    bool self_test_abort = (options.smart_selftest_type == 0xf);
    if (!self_test_abort && self_test_completion >= 0) {
      pout("Can't start self-test without aborting current test (%2d%% completed)\n"
           "Use smartctl -X to abort test\n", self_test_completion);
      retval |= FAILSMART;
    }
    else {
      // TODO: Support NSID=0 to test controller
      unsigned self_test_nsid = device->get_nsid();
      if (!nvme_self_test(device, options.smart_selftest_type, self_test_nsid)) {
        jerr("NVMe Self-test cmd with type=0x%x, nsid=0x%x failed: %s\n\n",
             options.smart_selftest_type, self_test_nsid, device->get_errmsg());
        return retval | FAILSMART;
      }

      if (!self_test_abort)
        pout("Self-test has begun (NSID 0x%x)\n"
             "Use smartctl -X to abort test\n", self_test_nsid);
      else
        pout("Self-test aborted! (NSID 0x%x)\n", self_test_nsid);
    }
  }

  return retval;
}
