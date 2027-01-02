// Modified December 2026 - January 2027 by Markus Debus (unofficial FixSomeBits version), see doc/CHANGELOG.md
/*
 * nvmeprint.h
 *
 * Home page of code is: https://www.smartmontools.org
 *
 * Copyright (C) 2016-22 Christian Franke
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef NVMEPRINT_H
#define NVMEPRINT_H

#include <smartmon/nvmecmds.h>

// options for nvmePrintMain
struct nvme_print_options
{
  bool drive_info = false;
  bool drive_capabilities = false;
  bool smart_check_status = false;
  bool smart_vendor_attrib = false;
  bool smart_selftest_log = false;
  unsigned char smart_selftest_type = 0; // 0 = no test, 1 = short, 2 = extended, 0xf = abort
  unsigned error_log_entries = 0;
  unsigned char log_page = 0;
  unsigned log_page_size = 0;
  bool get_features = false; // '-g all': current values of NVMe features
  bool fw_slot_log = false; // '-l fwslot': Firmware Slot Information Log
  bool cmd_effects_log = false; // '-l cmdeffects': Commands Supported and Effects Log
  bool telemetry_log = false; // '-l telemetry': Telemetry Controller-Initiated Log header
  bool sanitize_log = false; // '-l sanitize': Sanitize Status Log
  bool sanitize_log_if_sup = false; // '-x': no message if not supported
  bool ocp_smart_log = false; // '-l ocpsmart': OCP SMART / Health Information Extended Log
};

int nvmePrintMain(smartmon::nvme_device * device, const nvme_print_options & options);

#endif // NVMEPRINT_H
