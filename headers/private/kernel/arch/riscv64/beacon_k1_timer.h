/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, The Beacon Project.
 *
 * Beacon: SpacemiT K1 supervisor timer path (M1f). arch_timer.cpp tests
 * the ways S-mode can arm its timer (stimecmp/Sstc, SBI TIME, legacy SBI
 * set_timer) once at boot and keeps the first one that raises sip.STIP.
 * Every hook returns at once (false / no-op) when the SoC is not a K1,
 * so JH7110 boards keep the stock SBI TIME path.
 */
#ifndef _BEACON_K1_TIMER_H
#define _BEACON_K1_TIMER_H

#include <SupportDefs.h>

#ifdef __cplusplus
extern "C" {
#endif

// arch_cpu_init_percpu(): per-hart stimecmp check (non-boot harts).
void	beacon_k1_timer_init_percpu(int32 cpu);
// Timer trap: disarm with the chosen path. false = not a K1, use stock code.
bool	beacon_k1_timer_irq_ack(int32 cpu);
// Software interrupt trap and IPI sends: first few traced on the K1.
void	beacon_k1_note_ipi(int32 cpu);
void	beacon_k1_note_ipi_send(uint64 hartMask, uint64 hartMaskBase,
			long error);
// main(): real trap delivery test, interrupts briefly on (boot hart only).
void	beacon_k1_timer_delivery_test(void);

#ifdef __cplusplus
}
#endif

#endif	// _BEACON_K1_TIMER_H
