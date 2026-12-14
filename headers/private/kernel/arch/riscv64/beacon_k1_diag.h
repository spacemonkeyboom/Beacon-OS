/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, The Beacon Project.
 *
 * Beacon: compile-time switches for SpacemiT K1 bring-up diagnostic images
 * (M1e). Every switch only acts when the loader/kernel detected a K1
 * (socId); JH7110 and other boards are unaffected whatever the values.
 *
 *   BEACON_K1_DIAG_HEARTBEAT    kernel thread printing "K1: hb <ms> cpu <n>"
 *                               every 50 ms for the first 30 s, plus a
 *                               mark when each hart reaches its idle loop.
 *   BEACON_K1_DIAG_NO_CBO       the kernel never executes cbo.* (cache ops
 *                               backend forced to none: no frame buffer
 *                               flusher, no splash/console cleans). Screen
 *                               goes stale; serial still works.
 *   BEACON_K1_DIAG_SINGLE_HART  the loader starts only the boot hart.
 *   BEACON_K1_DIAG_TRACE        (or beacon_trace, see below) bring-up trace lines: kernel progress
 *                               marks, every timer test/arm/IRQ/IPI trace,
 *                               PLIC firmware state per word, disk lists,
 *                               xHCI port/device lines, loader RAM ranges.
 *
 * Beacon 0.7.1 (M9): heartbeat and traces are OFF by default; one summary
 * line per subsystem stays. Build with e.g. -DBEACON_K1_DIAG_TRACE=1 (or
 * edit the defaults below) to get the bring-up output back. Drivers have
 * their own "verbose on" settings switch (kernel/drivers/<driver>).
 */
#ifndef _BEACON_K1_DIAG_H
#define _BEACON_K1_DIAG_H

#ifndef BEACON_K1_DIAG_HEARTBEAT
#	define BEACON_K1_DIAG_HEARTBEAT		0
#endif
#ifndef BEACON_K1_DIAG_NO_CBO
#	define BEACON_K1_DIAG_NO_CBO		0
#endif
#ifndef BEACON_K1_DIAG_TRACE
#	define BEACON_K1_DIAG_TRACE			0
#endif
#ifndef BEACON_K1_DIAG_SINGLE_HART
#	define BEACON_K1_DIAG_SINGLE_HART	0
#endif

/* Beacon 0.7.1 (M9, Milk-V Jupiter bring-up): the TRACE lines can also be
 * switched on at run time, without a rebuild. At the U-Boot prompt:
 *     setenv bootargs beacon_trace
 *     load mmc 0:1 ${kernel_addr_r} EFI/BOOT/BOOTRISCV64.EFI
 *     bootefi ${kernel_addr_r} ${fdtcontroladdr}
 * U-Boot hands ${bootargs} to the EFI loader as its load options; the
 * loader sets gBeaconK1Trace and passes "beacon_trace true" on to the
 * kernel as a safe mode setting (kernel: gBeaconK1Trace, set in main.cpp).
 */
#ifdef __cplusplus
extern "C" {
#endif
extern bool gBeaconK1Trace;
#ifdef __cplusplus
}
#endif
#define BEACON_K1_TRACE_ON()	(BEACON_K1_DIAG_TRACE || gBeaconK1Trace)

#endif	// _BEACON_K1_DIAG_H
