/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, The Beacon Project.
 *
 * SpacemiT K1 VPU power domain, clock and reset (APMU). Beacon code, no
 * third-party code: register facts from the vendor DT power-domain@
 * SPT_PD_VPU, mainline ccu-k1.c / reset-spacemit-k1.c and RT-Thread's
 * K1 clock/reset tables (see THIRD_PARTY.md).
 */
#ifndef LINLON_K1_VPU_POWER_H
#define LINLON_K1_VPU_POWER_H


#include <OS.h>


struct k1_vpu_power {
	area_id				apmuArea;
	area_id				mpmuArea;
	volatile uint32*	apmu;		// APMU base 0xd4282800
	volatile uint32*	acgr;		// MPMU_ACGR 0xd4051024
	uint32				clockHz;	// programmed VPU clock
};


status_t	k1_vpu_power_map(k1_vpu_power* power);
void		k1_vpu_power_unmap(k1_vpu_power* power);

//! Domain on, parent tap on, VPU clock at <= limitHz (819.2 MHz max),
//! VPU reset released. Never touches VPU registers.
status_t	k1_vpu_power_up(k1_vpu_power* power, uint32 limitHz);
//! VPU back into reset; domain and clock stay on.
void		k1_vpu_power_down(k1_vpu_power* power);

uint32		k1_vpu_power_status(k1_vpu_power* power);	// APMU+0xf0
uint32		k1_vpu_clock_control(k1_vpu_power* power);	// APMU+0xa4
uint32		k1_vpu_power_control(k1_vpu_power* power);	// APMU+0xa8

bool		k1_vpu_verbose(void);


#endif	// LINLON_K1_VPU_POWER_H
