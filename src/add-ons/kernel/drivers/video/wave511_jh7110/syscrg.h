/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * JH7110 VDEC power, SYS clocks, and SYS resets for the Wave511 probe.
 * wave511_syscrg_arm() is the only entry. The November 30 2026 boot
 * logged the clocks and resets, so the arm flag is 1 and this call
 * writes the PMU and the SYSCRG. No third-party code. The decoder
 * window is not mapped here. GPIO is not used.
 */
#ifndef WAVE511_JH7110_SYSCRG_H
#define WAVE511_JH7110_SYSCRG_H


#include <SupportDefs.h>


status_t wave511_syscrg_arm();
bool wave511_syscrg_did_enable();
status_t wave511_syscrg_hold_resets();


#endif
