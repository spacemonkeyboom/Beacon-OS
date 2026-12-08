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
 * divider fields are left as firmware set them; only the gate bit is set,
 * with one exception since 2026-12-04: the wave511_vce divider (word 72,
 * the decoder core clock, a /1../7 divider of PLL0) is set for the VCE
 * clock limit, see set_vce_divider(). PLL0 itself is never written.
 * This file does not map the decoder window and does not touch GPIO.
 */


#include "syscrg.h"

#include <stdlib.h>
#include <string.h>

#include <KernelExport.h>
#include <OS.h>
#include <driver_settings.h>
#include <fdt_clock_reset.h>

extern "C" {
#include <libfdt.h>
}


extern void* gFDT;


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


// Decoder core clock (wave511_vce, SYS clock 72): gate + divider (1..7) of
// PLL0_OUT (Linux clk-starfive-jh7110-sys.c: JH71X0_GDIV(..., 7, PLL0_OUT)).
// Its reset divider is 2. Linux mainline runs PLL0 at 1.5 GHz
// (jh7110-common.dtsi assigned-clock-rates) and never sets this divider,
// so every JH7110 board on mainline Linux decodes at 750 MHz; RenkuOS
// (PR #689, ee02e81df5) caps it at 750 MHz "as in Linux" and measured
// 5.40 ms/frame at 687 MHz vs 7.77 ms at 344 MHz (1080p H.264). Beacon's
// loader raises PLL0 1.0 -> 1.5 GHz and keeps every PLL0 child at or below
// its old rate, so this divider goes 2 -> 3 there and the core ran at
// 500 MHz. The limit below brings it back to 750 MHz (divider 2).
// The JH7110 datasheet (v1.61, fig. 5 clock structure) draws
// clk_vdec_cclk at 625 MHz and its table 5-6 says "Video Decoder 400 MHz"
// (the bus clocks, vdec_axi / bpu, drawn at 409.6 MHz; Beacon has them at
// bus_root / 3 = 396 MHz and leaves them alone).
// Settings file ~/config/settings/kernel/drivers/wave511_jh7110:
//   vpu_clock_mhz <n>   limit in MHz (100..750); 0 = leave the divider
// JH7110S (VisionFive 2 Lite): left alone unless the settings ask.
static const uint32 kVceIndex = 72;
static const uint32 kVceMaxDivider = 7;
static const uint32 kClkDivMask = 0x00ffffff;
static const uint32 kVceDefaultLimitMhz = 750;
static const uint32 kVceMaxLimitMhz = 750;
static const uint32 kVceMinLimitMhz = 100;
static const uint32 kSysCrgBusRoot = 5;		// JH7110_SYSCLK_BUS_ROOT
static const uint32 kClockControllerPll = 1;	// jh7110_controller JH7110_PLL
static const phys_addr_t kSysSysconPhys = 0x13030000;

static uint32 sVceMhz = 0;		// decoder core clock after attach, for stats
static_assert(sizeof(kReleases) / sizeof(kReleases[0]) == 5,
	"five vpu_dec resets");


static void
io_fence()
{
	__asm__ __volatile__("fence iorw, iorw" ::: "memory");
}


// The SYS CRG reset words (0x2f8 + 4 * (index / 32)) hold 32 resets each and
// other drivers (pwmdac_jh7110, powervr_jh7110, dw_mmc, dwmac, ...) read-
// modify-write them too. With the jh7110_clock_reset module (RenkuOS, MIT)
// the write happens under its spinlock and it waits for the status bit;
// returns B_NOT_SUPPORTED if the module is missing (then the local path
// below is used, with interrupts off).
static status_t
shared_sys_reset(uint32 index, bool assert)
{
	fdt_clock_reset_module_info* clockReset;
	if (get_module(JH7110_CLOCK_RESET_MODULE_NAME,
			(module_info**)&clockReset) != B_OK) {
		return B_NOT_SUPPORTED;
	}
	status_t status = clockReset->set_reset(JH7110_CLOCK_RESET_HANDLE(
		JH7110_CLOCK_RESET_CONTROLLER_SYS, index), assert);
	put_module(JH7110_CLOCK_RESET_MODULE_NAME);
	return status;
}


static void
local_sys_reset_write(volatile uint32* assertReg, uint32 bit, bool assert)
{
	cpu_status cpu = disable_interrupts();
	if (assert)
		*assertReg = *assertReg | bit;
	else
		*assertReg = *assertReg & ~bit;
	io_fence();
	restore_interrupts(cpu);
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


// PLL rate in Hz from the jh7110_clock_reset module (under its lock), or 0.
static uint64
module_rate(uint32 handle)
{
	fdt_clock_reset_module_info* clockReset;
	if (get_module(JH7110_CLOCK_RESET_MODULE_NAME,
			(module_info**)&clockReset) != B_OK) {
		return 0;
	}
	int64 rate = clockReset->get_clock_rate(handle);
	put_module(JH7110_CLOCK_RESET_MODULE_NAME);
	return rate > 0 ? (uint64)rate : 0;
}


// PLL0 from the SYS syscon, read only (same fields as the boot loader's
// arch_jh7110_cpufreq.cpp pll0_rate()). Used when the module is missing.
static uint64
local_pll0_rate()
{
	void* mapped = NULL;
	area_id area = map_physical_memory("wave511 sys syscon",
		kSysSysconPhys, B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA,
		&mapped);
	if (area < 0)
		return 0;
	volatile uint32* regs = (volatile uint32*)mapped;
	uint32 r18 = regs[0x18 / 4];
	uint32 fbdiv = regs[0x1c / 4] & 0xfff;
	uint32 r20 = regs[0x20 / 4];
	uint32 prediv = regs[0x24 / 4] & 0x3f;
	delete_area(area);

	bool integer = (r18 & (1u << 24)) != 0 && (r18 & (1u << 25)) != 0;
	if (prediv == 0 || (r20 & (1u << 27)) != 0)
		return 0;
	uint64 hz = 24000000ULL * fbdiv;
	if (!integer)
		hz += (24000000ULL * (r20 & 0xffffff)) >> 24;
	return (hz / prediv) >> ((r20 >> 28) & 3);
}


static bool
is_jh7110s()
{
	// mainline lists "starfive,jh7110s" in the root node, the vendor DT
	// only it (same test as powervr_jh7110)
	return gFDT != NULL
		&& fdt_node_check_compatible(gFDT, 0, "starfive,jh7110s") == 0;
}


// The VCE limit in MHz, 0 to leave the divider as it is.
static uint32
vce_limit_mhz(bool lite, const char*& source)
{
	uint32 limit = lite ? 0 : kVceDefaultLimitMhz;
	source = lite ? "JH7110S default: unchanged" : "default";
	void* settings = load_driver_settings("wave511_jh7110");
	if (settings == NULL)
		return limit;
	const char* value = get_driver_parameter(settings, "vpu_clock_mhz",
		NULL, NULL);
	if (value != NULL) {
		uint32 mhz = strtoul(value, NULL, 10);
		if (mhz == 0) {
			limit = 0;
			source = "settings: unchanged";
		} else if (mhz >= kVceMinLimitMhz && mhz <= kVceMaxLimitMhz) {
			limit = mhz;
			source = "settings";
		} else {
			ERROR("vpu_clock_mhz %s outside %" B_PRIu32 "..%" B_PRIu32
				" (or 0); using %" B_PRIu32 "\n", value, kVceMinLimitMhz,
				kVceMaxLimitMhz, limit);
		}
	}
	unload_driver_settings(settings);
	return limit;
}


// Called with the vpu_dec resets still held (before release_resets()), so
// the core is not running while its divider changes: gate off, divider,
// gate on (gate_clocks() sets the gate again right after).
static void
set_vce_divider(volatile uint32* crg)
{
	uint64 pll0 = module_rate(JH7110_CLOCK_RESET_HANDLE(kClockControllerPll,
		0));
	const char* pllSource = "clock_reset";
	if (pll0 == 0) {
		pll0 = local_pll0_rate();
		pllSource = "syscon";
	}
	uint32 raw = crg[kVceIndex];
	uint32 oldDiv = raw & kClkDivMask;
	uint32 pllMhz = (uint32)(pll0 / 1000000);
	uint32 oldMhz = oldDiv != 0 ? pllMhz / oldDiv : 0;

	bool lite = is_jh7110s();
	const char* source;
	uint32 limit = vce_limit_mhz(lite, source);

	uint64 busRoot = module_rate(JH7110_CLOCK_RESET_HANDLE(
		JH7110_CLOCK_RESET_CONTROLLER_SYS, kSysCrgBusRoot));
	if (busRoot != 0) {
		uint32 axiDiv = crg[69] & kClkDivMask;
		uint32 bpuDiv = crg[71] & kClkDivMask;
		INFO("bus clocks (unchanged): bus_root %" B_PRIu64 " MHz, vdec_axi /%"
			B_PRIu32 " = %" B_PRIu64 " MHz, wave511_bpu /%" B_PRIu32 " = %"
			B_PRIu64 " MHz\n", busRoot / 1000000, axiDiv,
			axiDiv != 0 ? busRoot / axiDiv / 1000000 : 0, bpuDiv,
			bpuDiv != 0 ? busRoot / bpuDiv / 1000000 : 0);
	}

	if (pll0 == 0 || oldDiv == 0 || limit == 0) {
		sVceMhz = oldMhz;
		INFO("VCE clock: PLL0 %" B_PRIu32 " MHz (%s), divider %" B_PRIu32
			" = %" B_PRIu32 " MHz, left as it is (%s%s)\n", pllMhz,
			pllSource, oldDiv, oldMhz, pll0 == 0 ? "PLL0 unknown, " : "",
			oldDiv == 0 ? "divider 0" : source);
		return;
	}

	uint64 limitHz = (uint64)limit * 1000000;
	uint32 newDiv = (uint32)((pll0 + limitHz - 1) / limitHz);	// round up
	if (newDiv < 1)
		newDiv = 1;
	if (newDiv > kVceMaxDivider)
		newDiv = kVceMaxDivider;
	uint32 newMhz = pllMhz / newDiv;
	if (newDiv != oldDiv) {
		uint32 value = (raw & ~kClkDivMask) | newDiv;
		crg[kVceIndex] = value & ~kClkEnable;
		io_fence();
		crg[kVceIndex] = value;
		io_fence();
	}
	sVceMhz = newMhz;
	INFO("VCE clock: PLL0 %" B_PRIu32 " MHz (%s), divider %" B_PRIu32 " -> %"
		B_PRIu32 ", %" B_PRIu32 " -> %" B_PRIu32 " MHz (limit %" B_PRIu32
		" MHz, %s%s) raw=%#" B_PRIx32 "\n", pllMhz, pllSource, oldDiv, newDiv,
		oldMhz, newMhz, limit, source, lite ? ", JH7110S" : "",
		crg[kVceIndex]);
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

	// Decoder core clock divider, before its gate and before the resets.
	set_vce_divider(crg);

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
		status_t shared = shared_sys_reset(index, false);
		if (shared == B_NOT_SUPPORTED)
			local_sys_reset_write(assertReg, bit, false);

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
		if (shared_sys_reset(index, true) == B_NOT_SUPPORTED)
			local_sys_reset_write(assertReg, bit, true);
	}
	INFO("five vpu_dec resets asserted again (decoder held)\n");
	sWave511SyscrgDidEnable = false;
	unmap(crgArea);
	return B_OK;
}


// Recovery (2026-12-06): asserts the five vpu_dec resets, waits, and
// releases them again (clocks stay on, the divider is not touched). Used
// when the Wave511 soft reset did not complete, and to bring the block
// back after wave511_syscrg_hold_resets().
status_t
wave511_syscrg_reset_cycle()
{
	area_id crgArea = -1;
	volatile uint32* crg = NULL;
	status_t status = map_rw("wave511 syscrg cycle", kSysCrgPhys, crgArea, crg);
	if (status != B_OK)
		return status;
	for (uint32 i = 0; i < sizeof(kReleases) / sizeof(kReleases[0]); i++) {
		uint32 index = kReleases[i].index;
		uint32 bit = 1u << (index % 32);
		volatile uint32* assertReg = crg + (kRstAssertByte / 4) + index / 32;
		if (shared_sys_reset(index, true) == B_NOT_SUPPORTED)
			local_sys_reset_write(assertReg, bit, true);
	}
	sWave511SyscrgDidEnable = false;
	snooze(1000);
	status = release_resets(crg);
	unmap(crgArea);
	if (status == B_OK)
		sWave511SyscrgDidEnable = true;
	INFO("vpu_dec reset lines cycled: %s\n", strerror(status));
	return status;
}


uint32
wave511_syscrg_vce_mhz()
{
	return sVceMhz;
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
