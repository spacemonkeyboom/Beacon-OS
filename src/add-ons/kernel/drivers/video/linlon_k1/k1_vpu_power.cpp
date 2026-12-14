/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, The Beacon Project.
 *
 * SpacemiT K1 VPU power domain, clock and reset. Beacon code; the
 * sequence mirrors powervr_jh7110's PowerVRDeviceK1.cpp (MIT), which
 * brings up the GPU domain the same way.
 *
 * Facts (no code copied):
 * - power domain SPT_PD_VPU (vendor k1-x.dtsi, x1-pm_domain.c order):
 *   APMU + 0xa8 control: bit 2 SLEEP1, bit 3 SLEEP2, bit 1 isolation
 *   release; APMU + 0xf0 bit 1 = domain on. Order: SLEEP1, SLEEP1 +
 *   SLEEP2, isolation, ~20 us apart, then poll the status bit. The VPU
 *   registers must never be read while the domain is off (an access to a
 *   powered-down K1 block hangs the bus, NoBlobs E004 / FINDINGS GPU).
 * - clock APMU_VPU_CLK_RES_CTRL (APMU + 0xa4), mainline ccu-k1.c
 *   CCU_MUX_DIV_GATE_FC_DEFINE(vpu_clk, ..., 13, 3, BIT(21), 10, 3,
 *   BIT(3)): divider bits 15:13 (rate = parent / (n + 1)), FC bit 21,
 *   mux bits 12:10 (0 pll1_d4 614.4, 1 pll1_d5 491.52, 2 pll1_d3 819.2,
 *   3 pll1_d6 409.6 MHz, 4-7 pll3/pll2 taps not used), gate bit 3.
 * - reset RESET_VPU = bit 0 of the same register, 1 = out of reset
 *   (mainline reset-spacemit-k1.c RESET_DATA(APMU_VPU_CLK_RES_CTRL, 0,
 *   BIT(0))).
 * - pll1 taps gated in MPMU_ACGR (MPMU + 0x1024): bit 14 pll1_d3_819p2,
 *   bit 15 pll1_d4_614p4, bit 21 pll1_d5_491p52, bit 0 pll1_d6_409p6.
 * - Linux mvx_dev.c sets 819.2 MHz (clk_set_rate(819200000)).
 */


#include "k1_vpu_power.h"

#include <string.h>

#include <KernelExport.h>
#include <driver_settings.h>


#define K1_APMU_PAGE			0xd4282000
#define K1_APMU_OFFSET			0x800
#define K1_MPMU_ACGR_PAGE		0xd4051000
#define K1_MPMU_ACGR_OFFSET		0x024

#define APMU_VPU_CLK_RES_CTRL	0x0a4
#define APMU_VPU_PWR_CTRL		0x0a8
#define APMU_PWR_STATUS			0x0f0

#define VPU_PWR_ISOLATION		(1u << 1)
#define VPU_PWR_SLEEP1			(1u << 2)
#define VPU_PWR_SLEEP2			(1u << 3)
#define PWR_STATUS_VPU			(1u << 1)

#define VPU_CLK_RESET			(1u << 0)	// 1 = out of reset
#define VPU_CLK_GATE			(1u << 3)
#define VPU_CLK_MUX_SHIFT		10
#define VPU_CLK_MUX_MASK		(7u << VPU_CLK_MUX_SHIFT)
#define VPU_CLK_DIV_SHIFT		13
#define VPU_CLK_DIV_MASK		(7u << VPU_CLK_DIV_SHIFT)
#define VPU_CLK_FC				(1u << 21)


struct k1_vpu_parent {
	uint32	mux;
	uint32	rate;
	uint32	acgrBit;
};

static const k1_vpu_parent kParents[] = {
	{ 2, 819200000, 14 },	// pll1_d3_819p2 (what Linux runs)
	{ 0, 614400000, 15 },	// pll1_d4_614p4
	{ 1, 491520000, 21 },	// pll1_d5_491p52
	{ 3, 409600000, 0 },	// pll1_d6_409p6
};


bool
k1_vpu_verbose(void)
{
	static int32 sVerbose = -1;
	if (sVerbose < 0) {
		void* handle = load_driver_settings("linlon_k1");
		sVerbose = 0;
		if (handle != NULL) {
			sVerbose = get_driver_boolean_parameter(handle, "verbose", false,
				true) ? 1 : 0;
			unload_driver_settings(handle);
		}
	}
	return sVerbose == 1;
}


#define SUMMARY(x...)	dprintf("linlon_k1: " x)
#define TRACE(x...)		do { if (k1_vpu_verbose()) dprintf("linlon_k1: " x); } while (false)


static inline void
fence()
{
	__asm__ __volatile__("fence iorw, iorw" ::: "memory");
}


static inline uint32
apmu_read(k1_vpu_power* power, uint32 offset)
{
	return power->apmu[offset / 4];
}


static inline void
apmu_write(k1_vpu_power* power, uint32 offset, uint32 value, const char* what)
{
	TRACE("%s: APMU+%#" B_PRIx32 " <- %#" B_PRIx32 "\n", what, offset, value);
	fence();
	power->apmu[offset / 4] = value;
	fence();
	TRACE("%s: APMU+%#" B_PRIx32 " = %#" B_PRIx32 "\n", what, offset,
		power->apmu[offset / 4]);
}


status_t
k1_vpu_power_map(k1_vpu_power* power)
{
	memset(power, 0, sizeof(*power));
	power->apmuArea = -1;
	power->mpmuArea = -1;

	void* address;
	power->apmuArea = map_physical_memory("linlon_k1 apmu", K1_APMU_PAGE,
		B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	if (power->apmuArea < 0)
		return power->apmuArea;
	power->apmu = (volatile uint32*)((addr_t)address + K1_APMU_OFFSET);

	power->mpmuArea = map_physical_memory("linlon_k1 mpmu", K1_MPMU_ACGR_PAGE,
		B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	if (power->mpmuArea < 0) {
		status_t status = power->mpmuArea;
		k1_vpu_power_unmap(power);
		return status;
	}
	power->acgr = (volatile uint32*)((addr_t)address + K1_MPMU_ACGR_OFFSET);
	return B_OK;
}


void
k1_vpu_power_unmap(k1_vpu_power* power)
{
	if (power->apmuArea >= 0)
		delete_area(power->apmuArea);
	if (power->mpmuArea >= 0)
		delete_area(power->mpmuArea);
	power->apmuArea = power->mpmuArea = -1;
	power->apmu = power->acgr = NULL;
}


status_t
k1_vpu_power_up(k1_vpu_power* power, uint32 limitHz)
{
	if (power->apmu == NULL || power->acgr == NULL)
		return B_NO_INIT;

	uint32 status = apmu_read(power, APMU_PWR_STATUS);
	uint32 control = apmu_read(power, APMU_VPU_PWR_CTRL);
	uint32 clock = apmu_read(power, APMU_VPU_CLK_RES_CTRL);
	SUMMARY("power-up: PWR_STATUS %#" B_PRIx32 " VPU_PWR_CTRL %#" B_PRIx32
		" VPU_CLK_RES_CTRL %#" B_PRIx32 " ACGR %#" B_PRIx32 "\n", status,
		control, clock, *power->acgr);

	if ((status & PWR_STATUS_VPU) == 0) {
		control |= VPU_PWR_SLEEP1;
		apmu_write(power, APMU_VPU_PWR_CTRL, control, "domain SLEEP1");
		spin(25);
		control |= VPU_PWR_SLEEP1 | VPU_PWR_SLEEP2;
		apmu_write(power, APMU_VPU_PWR_CTRL, control, "domain SLEEP2");
		spin(25);
		control |= VPU_PWR_ISOLATION;
		apmu_write(power, APMU_VPU_PWR_CTRL, control, "domain isolation");
		spin(15);

		bigtime_t start = system_time();
		while ((apmu_read(power, APMU_PWR_STATUS) & PWR_STATUS_VPU) == 0) {
			if (system_time() - start > 50000) {
				SUMMARY("VPU power domain does not come up (PWR_STATUS %#"
					B_PRIx32 ", VPU_PWR_CTRL %#" B_PRIx32 ")\n",
					apmu_read(power, APMU_PWR_STATUS),
					apmu_read(power, APMU_VPU_PWR_CTRL));
				return B_TIMED_OUT;
			}
			spin(5);
		}
		SUMMARY("VPU power domain on after %" B_PRId64 " us\n",
			system_time() - start);
	} else
		SUMMARY("VPU power domain already on\n");

	// fastest pll1 tap / divider at or below the limit
	const k1_vpu_parent* best = NULL;
	uint32 bestDivider = 0;
	uint32 bestRate = 0;
	for (size_t i = 0; i < B_COUNT_OF(kParents); i++) {
		for (uint32 divider = 1; divider <= 8; divider++) {
			uint32 rate = kParents[i].rate / divider;
			if (rate <= limitHz && rate > bestRate) {
				best = &kParents[i];
				bestDivider = divider;
				bestRate = rate;
			}
		}
	}
	if (best == NULL) {
		best = &kParents[3];
		bestDivider = 8;
		bestRate = best->rate / 8;
	}

	// parent tap (ACGR is shared: only set our bit)
	if ((*power->acgr & (1u << best->acgrBit)) == 0) {
		TRACE("ACGR: turning on bit %" B_PRIu32 " (%#" B_PRIx32 ")\n",
			best->acgrBit, *power->acgr);
		cpu_status state = disable_interrupts();
		*power->acgr |= 1u << best->acgrBit;
		fence();
		restore_interrupts(state);
	}

	// VPU in reset, clock on, then mux/divider and the change request
	clock = apmu_read(power, APMU_VPU_CLK_RES_CTRL);
	clock &= ~VPU_CLK_RESET;
	apmu_write(power, APMU_VPU_CLK_RES_CTRL, clock, "VPU reset");
	spin(10);
	clock |= VPU_CLK_GATE;
	apmu_write(power, APMU_VPU_CLK_RES_CTRL, clock, "VPU clock gate");
	clock = (clock & ~(VPU_CLK_DIV_MASK | VPU_CLK_MUX_MASK | VPU_CLK_FC))
		| ((bestDivider - 1) << VPU_CLK_DIV_SHIFT)
		| (best->mux << VPU_CLK_MUX_SHIFT);
	apmu_write(power, APMU_VPU_CLK_RES_CTRL, clock, "VPU clock rate");
	apmu_write(power, APMU_VPU_CLK_RES_CTRL, clock | VPU_CLK_FC,
		"VPU clock change");
	bigtime_t start = system_time();
	while ((apmu_read(power, APMU_VPU_CLK_RES_CTRL) & VPU_CLK_FC) != 0) {
		if (system_time() - start > 5000) {
			SUMMARY("VPU clock change not acknowledged (%#" B_PRIx32 ")\n",
				apmu_read(power, APMU_VPU_CLK_RES_CTRL));
			break;
		}
		spin(5);
	}
	spin(100);

	clock = apmu_read(power, APMU_VPU_CLK_RES_CTRL) | VPU_CLK_RESET;
	apmu_write(power, APMU_VPU_CLK_RES_CTRL, clock, "VPU reset release");
	spin(100);
	power->clockHz = bestRate;
	SUMMARY("VPU clock %" B_PRIu32 " kHz (mux %" B_PRIu32 ", divider %"
		B_PRIu32 "), out of reset, VPU_CLK_RES_CTRL %#" B_PRIx32 "\n",
		bestRate / 1000, best->mux, bestDivider,
		apmu_read(power, APMU_VPU_CLK_RES_CTRL));
	return B_OK;
}


void
k1_vpu_power_down(k1_vpu_power* power)
{
	if (power->apmu == NULL)
		return;
	uint32 clock = apmu_read(power, APMU_VPU_CLK_RES_CTRL);
	apmu_write(power, APMU_VPU_CLK_RES_CTRL, clock & ~VPU_CLK_RESET,
		"VPU reset (power-down)");
}


uint32
k1_vpu_power_status(k1_vpu_power* power)
{
	return power->apmu != NULL ? apmu_read(power, APMU_PWR_STATUS) : 0;
}


uint32
k1_vpu_clock_control(k1_vpu_power* power)
{
	return power->apmu != NULL ? apmu_read(power, APMU_VPU_CLK_RES_CTRL) : 0;
}


uint32
k1_vpu_power_control(k1_vpu_power* power)
{
	return power->apmu != NULL ? apmu_read(power, APMU_VPU_PWR_CTRL) : 0;
}
