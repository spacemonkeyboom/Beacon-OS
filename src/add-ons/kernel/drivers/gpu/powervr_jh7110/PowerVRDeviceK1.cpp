/*
 * Copyright 2026, The Beacon Project.
 * SPDX-License-Identifier: MIT
 *
 * Beacon K1 M7: the SpacemiT K1 glue of powervr_jh7110. The K1 (Orange Pi
 * RV2, Milk-V Jupiter, Banana Pi BPI-F3) has an Imagination BXE-2-32 MC1,
 * BVNC 36.29.52.182, with the same MIPS firmware processor, firmware
 * interface (1.1 build 6976702) and Rogue XE register layout as the
 * JH7110's BXE-4-32; what differs is all here:
 *
 * - registers at 0xcac00000, PLIC source 75 (vendor x1.dtsi imggpu node;
 *   NoBlobs' mainline GPU node agrees);
 * - power: the APMU GPU power domain (APMU + 0xd0 control: bit 2 SLEEP1,
 *   bit 3 SLEEP2, bit 1 isolation release; APMU + 0xf0 bit 0 status),
 *   from the vendor DT power-domain@SPT_PD_GPU and the order of the
 *   vendor x1-pm_domain.c (facts only; NoBlobs' k1-apmu-pd notes give the
 *   same sequence). The GPU registers must never be touched while the
 *   domain is off: that hangs the SoC bus (NoBlobs E004), so nothing here
 *   reads them before the status bit says the domain is on;
 * - clock and reset: APMU_GPU_CLK_RES_CTRL (APMU + 0xcc): gate bit 4,
 *   divider bits 14:12 (rate = parent / (n + 1)), frequency-change bit 15,
 *   mux bits 20:18 (0 pll1_d4 614.4 MHz, 1 pll1_d5 491.52 MHz, 2 pll1_d3
 *   819.2 MHz, 3 pll1_d6 409.6 MHz, 4-7 pll3/pll2 taps not used here),
 *   reset bit 1 (0 = in reset); the pll1 taps are gated in MPMU_ACGR
 *   (MPMU + 0x1024: bit 15 pll1_d4, bit 21 pll1_d5, bit 0 pll1_d6). From
 *   mainline ccu-k1.c / reset-spacemit-k1.c / k1-syscon.h and RT-Thread's
 *   ccu-spacemit-k1x.c / reset-spacemit-k1x.c (facts only);
 * - DMA is not coherent (vendor DT dma-noncoherent; the IMG DDK runs the
 *   K1 with PVRSRV_DEVICE_SNOOP_EMULATED): every Sync() is a Zicbom write
 *   back + invalidate of the physical range (riscv_cache_flush_physical_
 *   range());
 * - the GPU's bus addresses: the K1 places RAM above 2 GiB at CPU physical
 *   0x1_0000_0000, and the GPU's "dram_range1" interconnect sees it at
 *   0x8000_0000 (vendor x1.dtsi dma-ranges; the IMG DDK's phys_cpu2gpu()
 *   in ky/sysconfig.c, Dual MIT/GPLv2, does the same subtraction). Memory
 *   below 2 GiB is identity mapped. BusAddress() is applied where client
 *   pages enter the GPU MMU; the firmware memory, page tables and
 *   parameter buffer pages are 32-bit allocations, which Beacon keeps
 *   below 2 GiB on the K1 (M6 DMA-limit policy), so they need none.
 *
 * Bring-up is off the boot path: init_hardware() only looks at the device
 * tree; the domain, clock and firmware start on the first open() of
 * /dev/gpu/powervr_jh7110 (Mesa or powervr_test). Every risky register
 * write is traced before and after ("powervr_jh7110: K1: ..."), so a bus
 * hang shows where it stopped. Off switch: "k1_gpu false" in
 * ~/config/settings/kernel/drivers/powervr_jh7110; "k1_core_clock_mhz <n>"
 * picks the fastest K1 rate at or below n (default 409, highest 614).
 *
 * Built only where the kernel has the K1 DMA helpers
 * (<arch/riscv64/arch_memory_attr.h>, Beacon K1 trees); elsewhere the K1
 * path compiles to stubs and the driver stays JH7110-only.
 */


#include "PowerVRDevice.h"

#include <stdlib.h>
#include <string.h>

#include <KernelExport.h>
#include <driver_settings.h>
#include <vm/vm.h>

#if __has_include(<arch/riscv64/arch_memory_attr.h>)
#	include <arch/riscv64/arch_memory_attr.h>
#	define POWERVR_HAVE_K1	1
#else
#	define POWERVR_HAVE_K1	0
#endif


// Beacon M9: per-write bring-up traces only with "k1_verbose on" in
// ~/config/settings/kernel/drivers/powervr_jh7110 (K1 path only; the
// JH7110 path never reads it). K1_SUMMARY and failures always.
static bool
k1_gpu_verbose()
{
	static int32 sVerbose = -1;
	if (sVerbose < 0) {
		void* handle = load_driver_settings("powervr_jh7110");
		sVerbose = 0;
		if (handle != NULL) {
			sVerbose = get_driver_boolean_parameter(handle, "k1_verbose",
				false, true) ? 1 : 0;
			unload_driver_settings(handle);
		}
	}
	return sVerbose == 1;
}
#define K1_SUMMARY(x...)			dprintf("powervr_jh7110: K1: " x)
#define K1_TRACE(x...)				do { if (k1_gpu_verbose()) dprintf("powervr_jh7110: K1: " x); } while (false)

#define K1_GPU_REGISTERS			0xcac00000
#define K1_GPU_REGISTERS_SIZE		0x80000
#define K1_APMU_PAGE				0xd4282000
#define K1_APMU_OFFSET				0x800		// APMU at 0xd4282800
#define K1_MPMU_ACGR_PAGE			0xd4051000
#define K1_MPMU_ACGR_OFFSET			0x024		// MPMU 0xd4050000 + 0x1024

#define APMU_GPU_CLK_RES_CTRL		0x0cc
#define APMU_GPU_PWR_CTRL			0x0d0
#define APMU_PWR_STATUS				0x0f0

#define GPU_PWR_ISOLATION			(1u << 1)	// 1 = isolation released
#define GPU_PWR_SLEEP1				(1u << 2)
#define GPU_PWR_SLEEP2				(1u << 3)
#define PWR_STATUS_GPU				(1u << 0)

#define GPU_CLK_RESET				(1u << 1)	// 1 = out of reset
#define GPU_CLK_GATE				(1u << 4)
#define GPU_CLK_DIV_SHIFT			12
#define GPU_CLK_DIV_MASK			(7u << GPU_CLK_DIV_SHIFT)
#define GPU_CLK_FC					(1u << 15)
#define GPU_CLK_MUX_SHIFT			18
#define GPU_CLK_MUX_MASK			(7u << GPU_CLK_MUX_SHIFT)

#define K1_HIGH_RAM					0x100000000ULL
#define K1_GPU_HIGH_RAM_OFFSET		0x80000000ULL

#define K1_DEFAULT_CLOCK			409600000
#define K1_MAX_CLOCK				614400000


struct k1_gpu_parent {
	uint32	mux;
	uint32	rate;
	uint32	acgrBit;
};

// the pll1 taps; 819.2 MHz (mux 2) is above what the vendor runs (614.4)
static const k1_gpu_parent kK1Parents[] = {
	{ 0, 614400000, 15 },	// pll1_d4_614p4
	{ 1, 491520000, 21 },	// pll1_d5_491p52
	{ 3, 409600000, 0 },	// pll1_d6_409p6
};


#if POWERVR_HAVE_K1

static inline void
k1_fence()
{
	__asm__ __volatile__("fence iorw, iorw" ::: "memory");
}


static inline uint32
apmu_read(volatile uint32* apmu, uint32 offset)
{
	return apmu[offset / 4];
}


//!	One traced APMU write: a bus hang leaves the "before" line last.
static inline void
apmu_write(volatile uint32* apmu, uint32 offset, uint32 value,
	const char* what)
{
	K1_TRACE("%s: APMU+%#" B_PRIx32 " <- %#" B_PRIx32 "\n", what, offset,
		value);
	k1_fence();
	apmu[offset / 4] = value;
	k1_fence();
	K1_TRACE("%s: APMU+%#" B_PRIx32 " = %#" B_PRIx32 "\n", what, offset,
		apmu[offset / 4]);
}


static uint64
k1_settings_clock()
{
	uint64 limit = K1_DEFAULT_CLOCK;
	void* settings = load_driver_settings("powervr_jh7110");
	if (settings != NULL) {
		const char* value = get_driver_parameter(settings,
			"k1_core_clock_mhz", NULL, NULL);
		if (value != NULL) {
			uint64 mhz = strtoul(value, NULL, 10);
			if (mhz >= 50 && mhz <= 1000)
				limit = mhz * 1000000 + 999999;
		}
		unload_driver_settings(settings);
	}
	return limit;
}

#endif	// POWERVR_HAVE_K1


/*static*/ uint64
PowerVRDevice::K1BusAddress(phys_addr_t physical)
{
	if (physical >= K1_HIGH_RAM)
		return physical - K1_GPU_HIGH_RAM_OFFSET;
	return physical;
}


/*static*/ bool
PowerVRDevice::K1Supported()
{
#if POWERVR_HAVE_K1
	return riscv_soc_is_k1();
#else
	return false;
#endif
}


/*!	The settings off switch: "k1_gpu false" in the powervr_jh7110 driver
	settings keeps the driver off the K1 (nothing published).
*/
/*static*/ bool
PowerVRDevice::K1Enabled()
{
	bool enabled = true;
	void* settings = load_driver_settings("powervr_jh7110");
	if (settings != NULL) {
		enabled = get_driver_boolean_parameter(settings, "k1_gpu", true,
			true);
		unload_driver_settings(settings);
	}
	return enabled;
}


/*!	A client mapping of buffer pages without the CPU caches (what the
	JH7110 does through its uncached DDR alias): Svpbmt NC on the K1. False
	when the kernel has no PTE memory types; the caller then keeps the
	buffer cached and synced.
*/
/*static*/ bool
PowerVRDevice::K1UncachedMapping(area_id area, phys_addr_t physicalBase)
{
#if POWERVR_HAVE_K1
	if (!riscv_memory_types_available())
		return false;
	// B_WRITE_COMBINING_MEMORY is Svpbmt NC here; B_UNCACHED_MEMORY keeps
	// the PMA (cached for RAM), see arch_memory_attr.cpp, as
	// riscv_dma_area_uncached() does
	return vm_set_area_memory_type(area, physicalBase,
		B_WRITE_COMBINING_MEMORY) == B_OK;
#else
	(void)area;
	(void)physicalBase;
	return false;
#endif
}


status_t
PowerVRDevice::_K1MapRegisters()
{
#if POWERVR_HAVE_K1
	if (fK1Areas[0] >= 0)
		return B_OK;

	struct {
		phys_addr_t	base;
		size_t		size;
		const char*	name;
	} maps[] = {
		{ K1_GPU_REGISTERS, K1_GPU_REGISTERS_SIZE, "powervr registers" },
		{ K1_APMU_PAGE, B_PAGE_SIZE, "powervr k1 apmu" },
		{ K1_MPMU_ACGR_PAGE, B_PAGE_SIZE, "powervr k1 mpmu" },
	};
	void* addresses[3];
	for (int i = 0; i < 3; i++) {
		fK1Areas[i] = map_physical_memory(maps[i].name, maps[i].base,
			maps[i].size, B_ANY_KERNEL_ADDRESS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &addresses[i]);
		if (fK1Areas[i] < 0) {
			status_t status = fK1Areas[i];
			K1_SUMMARY("cannot map %s: %s\n", maps[i].name, strerror(status));
			_K1UnmapRegisters();
			return status;
		}
	}
	fRegisters = (volatile uint8*)addresses[0];
	fK1Apmu = (volatile uint32*)((addr_t)addresses[1] + K1_APMU_OFFSET);
	fK1Mpmu = (volatile uint32*)((addr_t)addresses[2] + K1_MPMU_ACGR_OFFSET);
	return B_OK;
#else
	return B_NOT_SUPPORTED;
#endif
}


void
PowerVRDevice::_K1UnmapRegisters()
{
	for (int i = 0; i < 3; i++) {
		if (fK1Areas[i] >= 0)
			delete_area(fK1Areas[i]);
		fK1Areas[i] = -1;
	}
	fRegisters = NULL;
	fK1Apmu = NULL;
	fK1Mpmu = NULL;
}


/*!	Power domain on (if off), parent clock tap on, GPU clock gated on at
	the settings rate, then the GPU reset is released. The reset is
	asserted first, so the GPU starts from its reset state.
*/
status_t
PowerVRDevice::_K1PowerUp()
{
#if POWERVR_HAVE_K1
	if (fK1Apmu == NULL || fK1Mpmu == NULL)
		return B_NO_INIT;

	uint32 status = apmu_read(fK1Apmu, APMU_PWR_STATUS);
	uint32 control = apmu_read(fK1Apmu, APMU_GPU_PWR_CTRL);
	uint32 clock = apmu_read(fK1Apmu, APMU_GPU_CLK_RES_CTRL);
	K1_TRACE("power-up: PWR_STATUS %#" B_PRIx32 " GPU_PWR_CTRL %#" B_PRIx32
		" GPU_CLK_RES_CTRL %#" B_PRIx32 " ACGR %#" B_PRIx32 "\n", status,
		control, clock, *fK1Mpmu);

	if ((status & PWR_STATUS_GPU) == 0) {
		// the vendor order: SLEEP1, SLEEP1 + SLEEP2, then the isolation
		// released, ~20 us apart
		control |= GPU_PWR_SLEEP1;
		apmu_write(fK1Apmu, APMU_GPU_PWR_CTRL, control, "domain SLEEP1");
		spin(25);
		control |= GPU_PWR_SLEEP1 | GPU_PWR_SLEEP2;
		apmu_write(fK1Apmu, APMU_GPU_PWR_CTRL, control, "domain SLEEP2");
		spin(25);
		control |= GPU_PWR_ISOLATION;
		apmu_write(fK1Apmu, APMU_GPU_PWR_CTRL, control, "domain isolation");
		spin(15);

		bigtime_t start = system_time();
		while ((apmu_read(fK1Apmu, APMU_PWR_STATUS) & PWR_STATUS_GPU) == 0) {
			if (system_time() - start > 50000) {
				K1_SUMMARY("GPU power domain does not come up (PWR_STATUS %#"
					B_PRIx32 ")\n", apmu_read(fK1Apmu, APMU_PWR_STATUS));
				return B_TIMED_OUT;
			}
			spin(5);
		}
		K1_TRACE("GPU power domain on after %" B_PRId64 " us\n",
			system_time() - start);
	} else
		K1_TRACE("GPU power domain already on\n");

	// the fastest pll1 tap / divider at or below the settings clock
	uint64 limit = k1_settings_clock();
	if (limit > K1_MAX_CLOCK)
		limit = K1_MAX_CLOCK;
	const k1_gpu_parent* best = NULL;
	uint32 bestDivider = 0;
	uint64 bestRate = 0;
	for (size_t i = 0; i < B_COUNT_OF(kK1Parents); i++) {
		for (uint32 divider = 1; divider <= 8; divider++) {
			uint64 rate = kK1Parents[i].rate / divider;
			if (rate <= limit && rate > bestRate) {
				best = &kK1Parents[i];
				bestDivider = divider;
				bestRate = rate;
			}
		}
	}
	if (best == NULL) {
		best = &kK1Parents[2];
		bestDivider = 8;
		bestRate = best->rate / 8;
	}

	// the parent tap (MPMU_ACGR is shared with other clocks: only set the
	// bit, with interrupts off)
	if ((*fK1Mpmu & (1u << best->acgrBit)) == 0) {
		K1_TRACE("ACGR: turning on bit %" B_PRIu32 " (%#" B_PRIx32 ")\n",
			best->acgrBit, *fK1Mpmu);
		cpu_status state = disable_interrupts();
		*fK1Mpmu |= 1u << best->acgrBit;
		k1_fence();
		restore_interrupts(state);
		K1_TRACE("ACGR now %#" B_PRIx32 "\n", *fK1Mpmu);
	}

	// GPU in reset, clock on, then the rate (mux and divider, then the
	// frequency-change request, which the hardware clears when done)
	clock = apmu_read(fK1Apmu, APMU_GPU_CLK_RES_CTRL);
	clock &= ~GPU_CLK_RESET;
	apmu_write(fK1Apmu, APMU_GPU_CLK_RES_CTRL, clock, "GPU reset");
	spin(10);
	clock |= GPU_CLK_GATE;
	apmu_write(fK1Apmu, APMU_GPU_CLK_RES_CTRL, clock, "GPU clock gate");
	clock = (clock & ~(GPU_CLK_DIV_MASK | GPU_CLK_MUX_MASK | GPU_CLK_FC))
		| ((bestDivider - 1) << GPU_CLK_DIV_SHIFT)
		| (best->mux << GPU_CLK_MUX_SHIFT);
	apmu_write(fK1Apmu, APMU_GPU_CLK_RES_CTRL, clock, "GPU clock rate");
	apmu_write(fK1Apmu, APMU_GPU_CLK_RES_CTRL, clock | GPU_CLK_FC,
		"GPU clock change");
	bigtime_t start = system_time();
	while ((apmu_read(fK1Apmu, APMU_GPU_CLK_RES_CTRL) & GPU_CLK_FC) != 0) {
		if (system_time() - start > 5000) {
			K1_SUMMARY("GPU clock change not acknowledged (%#" B_PRIx32 ")\n",
				apmu_read(fK1Apmu, APMU_GPU_CLK_RES_CTRL));
			break;
		}
		spin(5);
	}
	spin(100);

	clock = apmu_read(fK1Apmu, APMU_GPU_CLK_RES_CTRL) | GPU_CLK_RESET;
	apmu_write(fK1Apmu, APMU_GPU_CLK_RES_CTRL, clock, "GPU reset release");
	spin(100);
	K1_SUMMARY("GPU clock %" B_PRIu64 " kHz (mux %" B_PRIu32 ", divider %"
		B_PRIu32 "), out of reset\n", bestRate / 1000, best->mux,
		bestDivider);
	return B_OK;
#else
	return B_NOT_SUPPORTED;
#endif
}


/*!	Puts the GPU back into reset. Domain and clock stay on (as on the
	JH7110), so a later register read cannot hit a powered-down domain.
*/
void
PowerVRDevice::_K1PowerDown()
{
#if POWERVR_HAVE_K1
	if (fK1Apmu == NULL)
		return;
	uint32 clock = apmu_read(fK1Apmu, APMU_GPU_CLK_RES_CTRL);
	apmu_write(fK1Apmu, APMU_GPU_CLK_RES_CTRL, clock & ~GPU_CLK_RESET,
		"GPU reset (power-down)");
#endif
}


//!	The GPU clock as programmed; 0 if the mux selects a tap not used here.
uint64
PowerVRDevice::_K1CoreClock()
{
#if POWERVR_HAVE_K1
	if (fK1Apmu == NULL)
		return 0;
	uint32 clock = apmu_read(fK1Apmu, APMU_GPU_CLK_RES_CTRL);
	uint32 mux = (clock & GPU_CLK_MUX_MASK) >> GPU_CLK_MUX_SHIFT;
	uint32 divider = ((clock & GPU_CLK_DIV_MASK) >> GPU_CLK_DIV_SHIFT) + 1;
	uint64 parent = 0;
	switch (mux) {
		case 0: parent = 614400000; break;
		case 1: parent = 491520000; break;
		case 2: parent = 819200000; break;
		case 3: parent = 409600000; break;
	}
	if (parent == 0) {
		K1_SUMMARY("GPU clock mux %" B_PRIu32 " unknown, assuming %d Hz\n", mux,
			K1_DEFAULT_CLOCK);
		return K1_DEFAULT_CLOCK;
	}
	return parent / divider;
#else
	return 0;
#endif
}


status_t
PowerVRDevice::_K1SetCoreClock(uint64 limit)
{
	(void)limit;
	return B_NOT_SUPPORTED;
}


//!	Write back + invalidate a physical range (Zicbom, non-coherent DMA).
void
PowerVRDevice::_K1Sync(phys_addr_t physical, size_t size)
{
#if POWERVR_HAVE_K1
	if (size == 0)
		return;
	riscv_cache_flush_physical_range(physical, size);
#else
	(void)physical;
	(void)size;
#endif
}
