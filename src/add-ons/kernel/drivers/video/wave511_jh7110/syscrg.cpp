/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * Bring-up for the JH7110 Wave511 block, gated off. Beacon code: the
 * register facts are the SYSCRG layout already used by pwmdac_jh7110 and
 * the PMU turn-on sequence recorded in docs/beacon/WAVE511-LINUX.md.
 * Nothing here is copied from a Linux driver.
 *
 * Order, once armed: VDEC power at the PMU, then the six vpu_dec clocks,
 * then the five vpu_dec resets. Deasserting a reset while its clock is
 * still gated can hang the reset block, so the gates come first.
 *
 * Word 69 (vdec_axi) is the parent of the AXI, main, and NOC clocks. The
 * November 30 boot log showed its gate off, so the enable path sets that
 * gate before the six node clocks. The divider stays as the log showed it.
 * Word 74 is the JPEG
 * clock. Resets 51 and 52 are not in the vpu_dec list. The mux and the
 * divider fields are left as firmware set them; only the gate bit is set.
 * This file does not map the decoder window and does not touch GPIO.
 */


#include "syscrg.h"

#include <string.h>

#include <KernelExport.h>
#include <OS.h>


#define INFO(x...)	dprintf("wave511_jh7110: " x)
#define ERROR(x...)	dprintf("wave511_jh7110: ERROR: " x)


// The November 30 2026 boot logged every clock gate and every reset.
// Parents of the node clocks were gated and the five resets were held.
// This boot may turn the block on. The write path runs only because
// this flag is 1.
static volatile int32 sWave511SyscrgArmed = 1;
static bool sWave511SyscrgDidEnable = false;

static const phys_addr_t kSysCrgPhys = 0x13020000;
static const phys_addr_t kPmuPhys = 0x17030000;

static const uint32 kClkEnable = 1u << 31;

static const uint32 kRstAssertByte = 0x2f8;
static const uint32 kRstStatusByte = 0x308;

// PMU, one page at 0x17030000. VDEC is bit 3. Turn-on writes that bit alone
// at byte 0x0c, then 0xff, 0x05, 0x50 at byte 0x44, then waits until bit 3
// is set in the mode word at byte 0x80. The wait is 100 us.
static const uint32 kPmuTurnOnByte = 0x0c;
static const uint32 kPmuEncourageByte = 0x44;
static const uint32 kPmuModeByte = 0x80;
static const uint32 kVdecPowerBit = 1u << 3;
static const uint32 kEncourageOn = 0xff;
static const uint32 kEncourageLo = 0x05;
static const uint32 kEncourageHi = 0x50;
static const int kPmuWaitUs = 100;
static const int kResetWaitUs = 1000;

// Node order, not index order. noc_bus is clock 76 and comes before main.
struct named_index {
	uint32		index;
	const char*	name;
};

static const named_index kGates[] = {
	{ 70, "wave511_axi" },
	{ 71, "wave511_bpu" },
	{ 72, "wave511_vce" },
	{ 73, "wave511_apb" },
	{ 76, "noc_bus_vdec_axi" },
	{ 75, "vdec_main" },
};

static const named_index kReleases[] = {
	{ 47, "rst_axi" },
	{ 48, "rst_bpu" },
	{ 49, "rst_vce" },
	{ 50, "rst_apb" },
	{ 53, "rst_sram" },
};

static_assert(sizeof(kGates) / sizeof(kGates[0]) == 6, "six vpu_dec clocks");
static_assert(sizeof(kReleases) / sizeof(kReleases[0]) == 5,
	"five vpu_dec resets");


static void
io_fence()
{
	__asm__ __volatile__("fence iorw, iorw" ::: "memory");
}


static status_t
map_rw(const char* name, phys_addr_t phys, area_id& area, volatile uint32*& regs)
{
	void* mapped = NULL;
	area = map_physical_memory(name, phys, B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &mapped);
	if (area < 0) {
		regs = NULL;
		return (status_t)area;
	}
	regs = (volatile uint32*)mapped;
	return B_OK;
}


static void
unmap(area_id area)
{
	if (area >= 0)
		delete_area(area);
}


static void
write32(volatile uint32* base, uint32 byteOffset, uint32 value)
{
	base[byteOffset / 4] = value;
	io_fence();
}


static status_t
vdec_power_on(volatile uint32* pmu)
{
	write32(pmu, kPmuTurnOnByte, kVdecPowerBit);
	write32(pmu, kPmuEncourageByte, kEncourageOn);
	write32(pmu, kPmuEncourageByte, kEncourageLo);
	write32(pmu, kPmuEncourageByte, kEncourageHi);

	volatile uint32* mode = pmu + (kPmuModeByte / 4);
	for (int i = 0; i < kPmuWaitUs; i++) {
		if ((*mode & kVdecPowerBit) != 0) {
			INFO("PMU VDEC power bit 3 is set\n");
			return B_OK;
		}
		spin(1);
	}
	ERROR("PMU VDEC power bit 3 still clear after %d us (mode %#" B_PRIx32
		")\n", kPmuWaitUs, *mode);
	return B_TIMED_OUT;
}


static void
gate_one(volatile uint32* crg, uint32 index, const char* name)
{
	crg[index] |= kClkEnable;
	io_fence();
	INFO("gate %s index %" B_PRIu32 " raw=%#" B_PRIx32 "\n",
		name, index, crg[index]);
}


static void
gate_clocks(volatile uint32* crg)
{
	// Parent of wave511_axi, vdec_main, and noc_bus_vdec_axi. The boot
	// log showed this gate off. Divider and mux are left alone.
	gate_one(crg, 69, "vdec_axi");

	for (uint32 i = 0; i < sizeof(kGates) / sizeof(kGates[0]); i++) {
		gate_one(crg, kGates[i].index, kGates[i].name);
	}
}


static status_t
release_resets(volatile uint32* crg)
{
	for (uint32 i = 0; i < sizeof(kReleases) / sizeof(kReleases[0]); i++) {
		uint32 index = kReleases[i].index;
		uint32 bit = 1u << (index % 32);
		uint32 word = index / 32;
		volatile uint32* assertReg = crg + (kRstAssertByte / 4) + word;
		volatile uint32* statusReg = crg + (kRstStatusByte / 4) + word;
		*assertReg = *assertReg & ~bit;
		io_fence();

		bool released = false;
		for (int spinUs = 0; spinUs < kResetWaitUs; spinUs++) {
			if ((*statusReg & bit) != 0) {
				released = true;
				break;
			}
			spin(1);
		}
		if (!released) {
			ERROR("reset %s index %" B_PRIu32
				" still held after %d us (status %#" B_PRIx32
				" assert %#" B_PRIx32 ")\n",
				kReleases[i].name, index, kResetWaitUs, *statusReg,
				*assertReg);
			return B_TIMED_OUT;
		}
		INFO("reset %s index %" B_PRIu32 " released\n",
			kReleases[i].name, index);
	}
	return B_OK;
}


// Reached only when the arm flag is not 0. The flag is 1 after the
// November 30 clock log, so this boot writes the PMU and the SYSCRG.
static status_t
wave511_syscrg_enable()
{
	if (sWave511SyscrgArmed == 0)
		return B_OK;

	area_id pmuArea = -1;
	volatile uint32* pmu = NULL;
	status_t status = map_rw("wave511 pmu", kPmuPhys, pmuArea, pmu);
	if (status != B_OK) {
		ERROR("PMU map failed: %s\n", strerror(status));
		return status;
	}
	status = vdec_power_on(pmu);
	unmap(pmuArea);
	if (status != B_OK)
		return status;

	area_id crgArea = -1;
	volatile uint32* crg = NULL;
	status = map_rw("wave511 syscrg rw", kSysCrgPhys, crgArea, crg);
	if (status != B_OK) {
		ERROR("SYSCRG map failed: %s\n", strerror(status));
		return status;
	}
	gate_clocks(crg);
	status = release_resets(crg);
	unmap(crgArea);
	if (status == B_OK) {
		sWave511SyscrgDidEnable = true;
		INFO("VDEC power on, parent and six clocks gated, five resets released\n");
	}
	return status;
}


// Puts the five vpu_dec resets back into assert. Called when chagall.bin
// was handed to the VCPU and INIT_VPU did not report success, so a
// half-started VCPU cannot keep issuing bus traffic. On 2026-12-03 every
// boot that timed out in INIT_VPU also lost the AP6256 Wi-Fi on SDIO
// (bwfm: cmd52 response errors, attach failed). Clocks stay on.
status_t
wave511_syscrg_hold_resets()
{
	area_id crgArea = -1;
	volatile uint32* crg = NULL;
	status_t status = map_rw("wave511 syscrg hold", kSysCrgPhys, crgArea, crg);
	if (status != B_OK) {
		ERROR("SYSCRG map for reset hold failed: %s\n", strerror(status));
		return status;
	}
	for (uint32 i = 0; i < sizeof(kReleases) / sizeof(kReleases[0]); i++) {
		uint32 index = kReleases[i].index;
		uint32 bit = 1u << (index % 32);
		volatile uint32* assertReg = crg + (kRstAssertByte / 4) + index / 32;
		*assertReg = *assertReg | bit;
		io_fence();
	}
	INFO("five vpu_dec resets asserted again (decoder held)\n");
	sWave511SyscrgDidEnable = false;
	unmap(crgArea);
	return B_OK;
}


bool
wave511_syscrg_did_enable()
{
	return sWave511SyscrgDidEnable;
}


status_t
wave511_syscrg_arm()
{
	int32 armed = sWave511SyscrgArmed;
	if (armed == 0) {
		INFO("arm flag is 0; VDEC power, six clocks, and five resets "
			"not written\n");
		return B_OK;
	}
	return wave511_syscrg_enable();
}
