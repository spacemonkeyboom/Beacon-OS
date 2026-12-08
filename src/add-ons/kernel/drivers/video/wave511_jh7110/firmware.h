/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * Firmware load for the JH7110 Wave511 decoder.
 *
 * wave511_firmware_load() returns B_NOT_ALLOWED. It does not map the
 * decoder window, allocate DMA, or open a file, and it does not call
 * wave511_firmware_load_chagall().
 *
 * wave511_firmware_load_chagall() is the load. The caller passes the
 * path of chagall.bin (949120 bytes). Attach calls it once the product
 * code reads 0x5110. GPIO is not used.
 *
 * wave511_firmware_find_chagall() returns the first chagall.bin that
 * exists: the wave511_firmware package (/boot/system/data/firmware/
 * wave511/), then the same folder under /boot/system/non-packaged/data/,
 * then /boot/home/chagall.bin (test images before 0.5.2). If none exists
 * it returns the package path, so the load error names where it belongs.
 *
 * wave511_firmware_running() is true once INIT_VPU finished and the
 * firmware reported success. The decode test refuses to run before.
 *
 * Init register offsets follow wave5 (BSD-3-Clause option); see
 * THIRD_PARTY.md.
 */


#ifndef WAVE511_JH7110_FIRMWARE_H
#define WAVE511_JH7110_FIRMWARE_H


#include <SupportDefs.h>


status_t wave511_firmware_load();
status_t wave511_firmware_load_chagall(const char* path);
const char* wave511_firmware_find_chagall();
bool wave511_firmware_running();
bool wave511_firmware_started();	// chagall.bin was handed to the VCPU once
// Resets a wedged VPU and starts chagall.bin again (2026-12-06). `stopped`
// tells whether the VPU can no longer touch memory, also on failure.
status_t wave511_firmware_recover(bool& stopped);


#endif	/* WAVE511_JH7110_FIRMWARE_H */
