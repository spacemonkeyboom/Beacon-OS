/*
 * Copyright 2019-2021 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *   Alexander von Gluck IV <kallisti5@unixzen.com>
 */

#include <arch_cpu_defs.h>
#include <arch_dtb.h>
#include <arch_smp.h>
#include <boot/platform.h>
#include <boot/stage2.h>

extern "C" {
#include <libfdt.h>
}

#include "dtb.h"
#include "efi_platform.h"


uint32 gBootHart = 0;
static uint64 sTimerFrequency = 10000000;

static addr_range sPlic = {0};
static addr_range sClint = {0};
static addr_range sCcache = {0};
static bool sNonCoherentDisplaySoC = false;
static bool sJh7110S = false;

// Beacon: SoC family and memory-system facts (arch_kernel_args.h). The
// extension bits come from the cpu nodes when the DT lists them (mainline
// "riscv,isa-extensions" / "riscv,isa" with _z* suffixes) or from the SoC
// table below when it does not (the K1 vendor U-Boot DT only says
// "rv64imafdcv").
static uint32 sSocId = kRiscvSocUnknown;


//! Beacon: true once dtb_init() saw a SpacemiT K1 root (M1e diagnostics).
bool
arch_dtb_is_k1()
{
	return sSocId == kRiscvSocK1;
}
static bool sIsaZicbom = false;
static bool sIsaSvpbmt = false;
static uint32 sCbomBlockSize = 0;
static bool sTimebaseFromDt = false;

// Beacon: K1 low-2-GiB mode (RESEARCH-v2 finding 4): DWC3 USB only reaches
// the low 2 GiB and the other buses remap high RAM differently, so until
// the kernel translates dma-ranges (M2) keep RAM above 2 GiB away from the
// page allocator. Set to 0 to give the kernel all RAM.
static const uint64 kK1DmaLimit = 0x80000000ULL;
// The K1 timer runs at 24 MHz (vendor and mainline Linux DTs); the vendor
// U-Boot DT says 10 MHz.
static const uint64 kK1TimebaseFrequency = 24000000;
static const uint32 kK1CacheBlockSize = 64;

// Beacon: arch_jh7110_cpufreq.cpp
extern "C" uint64 beacon_jh7110_cpu_boost(const void* fdt, bool isJh7110S,
	uint64 timerFrequency);
// Beacon: arch_k1_cpufreq.cpp
extern "C" uint64 beacon_k1_cpu_boost(const void* fdt, uint32 bootHart,
	uint64 timerFrequency);


// Beacon: does a "riscv,isa" string name this multi-letter extension
// (rv64imafdc_zicbom_svpbmt...)? Extensions are separated by '_'.
static bool
isa_string_has(const char* isa, int len, const char* extension)
{
	size_t extLen = strlen(extension);
	const char* end = isa;
	while (end < isa + len && *end != '\0')
		end++;
	const char* p = strchr(isa, '_');
	while (p != NULL && p < end) {
		p++;
		const char* next = strchr(p, '_');
		size_t partLen = (next != NULL && next < end ? next : end) - p;
		if (partLen == extLen) {
			size_t i = 0;
			while (i < extLen && (p[i] | 0x20) == extension[i])
				i++;
			if (i == extLen)
				return true;
		}
		p = next;
	}
	return false;
}


static void
beacon_scan_cpu_extensions(const void* fdt, int node)
{
	int len;
	const char* list = (const char*)fdt_getprop(fdt, node,
		"riscv,isa-extensions", &len);
	if (list != NULL) {
		if (dtb_has_fdt_string(list, len, "zicbom"))
			sIsaZicbom = true;
		if (dtb_has_fdt_string(list, len, "svpbmt"))
			sIsaSvpbmt = true;
	}
	const char* isa = (const char*)fdt_getprop(fdt, node, "riscv,isa", &len);
	if (isa != NULL) {
		if (isa_string_has(isa, len, "zicbom"))
			sIsaZicbom = true;
		if (isa_string_has(isa, len, "svpbmt"))
			sIsaSvpbmt = true;
	}
	if (uint32* prop = (uint32*)fdt_getprop(fdt, node, "riscv,cbom-block-size",
			NULL))
		sCbomBlockSize = fdt32_to_cpu(*prop);
}


// Beacon: try one cbo.clean on a0 with a private trap vector. Returns 0 if
// it ran, 1 if it trapped (no Zicbom, or firmware left menvcfg.CBCFE off so
// S-mode may not use it). Interrupts are off during the probe; the trap
// handler skips the 4-byte instruction and returns.
extern "C" uint64 beacon_probe_cbo_clean(addr_t address);
asm(
	".text\n"
	".balign 4\n"
	".global beacon_probe_cbo_clean\n"
	"beacon_probe_cbo_clean:\n"
	"	csrrci	t4, sstatus, 2\n"		// SIE off, old sstatus in t4
	"	csrr	t1, stvec\n"
	"	lla	t2, 1f\n"
	"	csrw	stvec, t2\n"
	"	li	t0, 0\n"
	"	.insn	i 0x0f, 2, x0, 1(a0)\n"	// cbo.clean (a0)
	"	j	2f\n"
	".balign 4\n"
	"1:	li	t0, 1\n"
	"	csrr	t3, sepc\n"
	"	addi	t3, t3, 4\n"
	"	csrw	sepc, t3\n"
	"	sret\n"
	"2:	csrw	stvec, t1\n"
	"	andi	t4, t4, 2\n"
	"	csrs	sstatus, t4\n"			// restore SIE
	"	mv	a0, t0\n"
	"	ret\n"
);


static int sCacheOpsState = -1;	// -1 untested, 0 unusable, 1 Zicbom works


static bool
beacon_cache_ops_usable()
{
	if (sCacheOpsState < 0) {
		sCacheOpsState = 0;
		if (sIsaZicbom) {
			static uint64 probeTarget[8] __attribute__((aligned(64)));
			if (beacon_probe_cbo_clean((addr_t)probeTarget) == 0)
				sCacheOpsState = 1;
			dprintf("Zicbom: cbo.clean %s\n", sCacheOpsState == 1
				? "works in S-mode" : "traps (no Zicbom or menvcfg.CBCFE off)");
		}
	}
	return sCacheOpsState == 1;
}


void
arch_handle_fdt(const void* fdt, int node)
{
	const char* deviceType = (const char*)fdt_getprop(fdt, node,
		"device_type", NULL);

	const char* name = fdt_get_name(fdt, node, NULL);
	if (strcmp(name, "chosen") == 0) {
		if (uint32* prop = (uint32*)fdt_getprop(fdt, node, "boot-hartid", NULL))
			gBootHart = fdt32_to_cpu(*prop);
	} else if (strcmp(name, "cpus") == 0) {
		if (uint32* prop = (uint32*)fdt_getprop(fdt, node, "timebase-frequency", NULL)) {
			sTimerFrequency = fdt32_to_cpu(*prop);
			sTimebaseFromDt = true;
		}
	}

	if (deviceType != NULL) {
		if (strcmp(deviceType, "cpu") == 0) {
			// TODO: improve incompatible CPU detection
			if (!(fdt_getprop(fdt, node, "mmu-type", NULL) != NULL))
				return;

			// Beacon: skip harts marked unavailable, and monitor-only cores
			// that have no S-mode/MMU even when the DT claims otherwise
			// (the JH7110 U-Boot DT marks its S7 core "okay" with an
			// mmu-type; starting it traps inside OpenSBI).
			int statusLen;
			const char* status = (const char*)fdt_getprop(fdt, node,
				"status", &statusLen);
			if (status != NULL && strcmp(status, "okay") != 0
				&& strcmp(status, "ok") != 0) {
				dprintf("cpu node %s: status \"%s\", skipped\n", name, status);
				return;
			}
			int cpuCompatLen;
			const char* cpuCompat = (const char*)fdt_getprop(fdt, node,
				"compatible", &cpuCompatLen);
			if (cpuCompat != NULL
				&& (dtb_has_fdt_string(cpuCompat, cpuCompatLen, "sifive,s7")
					|| dtb_has_fdt_string(cpuCompat, cpuCompatLen, "sifive,e51")
					|| dtb_has_fdt_string(cpuCompat, cpuCompatLen, "sifive,e7"))) {
				dprintf("cpu node %s: monitor core (no S-mode), skipped\n", name);
				return;
			}
			// Beacon: the Milk-V Mars 2023 U-Boot DT (and other older JH7110
			// trees) lists the S7 monitor core (hart 0) as a normal "okay"
			// cpu with an mmu-type and no "sifive,s7" compatible; starting it
			// traps inside OpenSBI right after ExitBootServices. Haiku needs
			// F and D anyway, so skip any hart whose base ISA lacks them
			// (the S7 is rv64imac). Same test as Linux's riscv_isa check for
			// usable harts, keyed on the single-letter base.
			int isaLen;
			const char* isa = (const char*)fdt_getprop(fdt, node, "riscv,isa",
				&isaLen);
			if (isa != NULL && isaLen > 4 && strncmp(isa, "rv64", 4) == 0) {
				bool hasF = false, hasD = false;
				for (const char* c = isa + 4; *c != '\0' && *c != '_'; c++) {
					if (*c == 'f' || *c == 'g')
						hasF = true;
					if (*c == 'd' || *c == 'g')
						hasD = true;
				}
				if (!hasF || !hasD) {
					dprintf("cpu node %s: ISA \"%s\" has no F/D (monitor core), "
						"skipped\n", name, isa);
					return;
				}
			}

			beacon_scan_cpu_extensions(fdt, node);

			platform_cpu_info* info;
			arch_smp_register_cpu(&info);
			if (info == NULL)
				return;
			info->id = fdt32_to_cpu(*(uint32*)fdt_getprop(fdt, node,
				"reg", NULL));
			dprintf("cpu\n");
			dprintf("  id: %" B_PRIu32 "\n", info->id);

			int subNode = fdt_subnode_offset(fdt, node, "interrupt-controller");
			if (subNode < 0) {
				dprintf("  [!] no interrupt controller\n");
			} else {
				info->phandle = fdt_get_phandle(fdt, subNode);
				dprintf("  phandle: %" B_PRIu32 "\n", info->phandle);
			}
		}
	}
	int compatibleLen;
	const char* compatible = (const char*)fdt_getprop(fdt, node,
		"compatible", &compatibleLen);

	if (compatible == NULL)
		return;

	// Root node: the StarFive JH7110's display engine (DC8200) does not snoop
	// the CPU caches.
	// The VisionFive 2 Lite vendor U-Boot DT lists only "starfive,jh7110s"
	// (the lower-clocked JH7110S, same display engine and memory map).
	if (dtb_has_fdt_string(compatible, compatibleLen, "starfive,jh7110")
		|| dtb_has_fdt_string(compatible, compatibleLen, "starfive,jh7110s")) {
		sNonCoherentDisplaySoC = true;
		if (!dtb_has_fdt_string(compatible, compatibleLen, "starfive,jh7110"))
			sJh7110S = true;
		// From RenkuOS (PR #490, atomozero), MIT: the display controller
		// reads memory behind the L2 cache, so draw through the uncached
		// "system port" view of the DDR (0x4_4000_0000, the memory port at
		// 0x4000_0000 plus this offset, JH7110 TRM table 2-4).
		gFrameBufferAliasOffset = 0x400000000ULL;
		dprintf("JH7110: frame buffer through the uncached DDR port\n");
	}

	// Root node: SpacemiT K1 (mainline "spacemit,k1"; vendor U-Boot DTs
	// "spacemit,k1x" on the Milk-V Jupiter and "ky,x1" on the Orange Pi RV2,
	// the same chip). No bus master snoops the caches (the whole soc bus is
	// "dma-noncoherent"). The X60 cores have Zicbom (64-byte blocks) and
	// Svpbmt, which the vendor DT does not list. None of the JH7110 code
	// above runs here (no ccache, no display replay, no cpu boost).
	if (node == 0 && (dtb_has_fdt_string(compatible, compatibleLen, "spacemit,k1")
		|| dtb_has_fdt_string(compatible, compatibleLen, "spacemit,k1x")
		|| dtb_has_fdt_string(compatible, compatibleLen, "spacemit,k1-x")
		|| dtb_has_fdt_string(compatible, compatibleLen, "ky,x1"))) {
		sSocId = kRiscvSocK1;
		sIsaZicbom = true;
		sIsaSvpbmt = true;
		if (sCbomBlockSize == 0)
			sCbomBlockSize = kK1CacheBlockSize;
		dprintf("SpacemiT K1 (%s): non-coherent DMA, Zicbom, Svpbmt\n",
			compatible);
	}
	if (node == 0 && sNonCoherentDisplaySoC)
		sSocId = kRiscvSocJh7110;

	if (dtb_has_fdt_string(compatible, compatibleLen, "starfive,jh7110-ccache")
		|| dtb_has_fdt_string(compatible, compatibleLen, "sifive,fu740-c000-ccache")
		|| dtb_has_fdt_string(compatible, compatibleLen, "sifive,ccache0")) {
		dtb_get_reg(fdt, node, 0, sCcache);
		return;
	}

	if (dtb_has_fdt_string(compatible, compatibleLen, "riscv,clint0")) {
		dtb_get_reg(fdt, node, 0, sClint);
		return;
	}

	if (dtb_has_fdt_string(compatible, compatibleLen, "riscv,plic0")
		|| dtb_has_fdt_string(compatible, compatibleLen, "sifive,plic-1.0.0")) {
		dtb_get_reg(fdt, node, 0, sPlic);
		int propSize;
		if (uint32* prop = (uint32*)fdt_getprop(fdt, node, "interrupts-extended", &propSize)) {
			dprintf("PLIC contexts\n");
			uint32 contextId = 0;
			for (uint32 *it = prop; (uint8_t*)it - (uint8_t*)prop < propSize; it += 2) {
				uint32 phandle = fdt32_to_cpu(*it);
				uint32 interrupt = fdt32_to_cpu(*(it + 1));
				if (interrupt == sExternInt) {
					platform_cpu_info* cpuInfo = arch_smp_find_cpu(phandle);
					dprintf("  context %" B_PRIu32 ": %" B_PRIu32 "\n", contextId, phandle);
					if (cpuInfo != NULL) {
						cpuInfo->plicContext = contextId;
						dprintf("    cpu id: %" B_PRIu32 "\n", cpuInfo->id);
					}
				}
				contextId++;
			}
		}
		return;
	}
}


void
arch_dtb_set_kernel_args(void)
{
	dprintf("bootHart: %" B_PRIu32 "\n", gBootHart);
	dprintf("timerFrequency: %" B_PRIu64 "\n", sTimerFrequency);
	gKernelArgs.arch_args.timerFrequency = sTimerFrequency;

//	gKernelArgs.arch_args.htif  = {.start = 0x40008000, .size = 0x10};
	gKernelArgs.arch_args.htif  = {.start = 0, .size = 0};
	gKernelArgs.arch_args.plic  = sPlic;
	gKernelArgs.arch_args.clint = sClint;

	// Beacon: JH7110 boards boot at 1.0 GHz; raise vdd_cpu and PLL0 to the
	// rated clock (before the display snapshot taken at ExitBootServices,
	// so its replay keeps the new dividers).
	gKernelArgs.arch_args.cpuFrequency = 0;
	if (sNonCoherentDisplaySoC && gKernelArgs.arch_args.fdt != NULL) {
		gKernelArgs.arch_args.cpuFrequency = beacon_jh7110_cpu_boost(
			gKernelArgs.arch_args.fdt, sJh7110S, sTimerFrequency);
	}

	// Beacon: SoC and memory-system facts for the kernel.
	gKernelArgs.arch_args.socId = sSocId;
	gKernelArgs.arch_args.memAttrBackend
		= sIsaSvpbmt ? kRiscvMemAttrSvpbmt : kRiscvMemAttrNone;
	gKernelArgs.arch_args.cacheOpsBackend
		= beacon_cache_ops_usable() ? kRiscvCacheOpsZicbom : kRiscvCacheOpsNone;
	gKernelArgs.arch_args.cacheBlockSize = sCbomBlockSize != 0
		? sCbomBlockSize : 64;
	gKernelArgs.arch_args.dmaNonCoherent = 0;
	gKernelArgs.arch_args.dmaLimit = 0;
	if (sSocId == kRiscvSocK1) {
		gKernelArgs.arch_args.dmaNonCoherent = 1;
		gKernelArgs.arch_args.dmaLimit = kK1DmaLimit;
		if (!sTimebaseFromDt || sTimerFrequency != kK1TimebaseFrequency) {
			dprintf("K1: timebase-frequency %" B_PRIu64 " in the DT, using %"
				B_PRIu64 " (the K1 timer is 24 MHz)\n", sTimerFrequency,
				kK1TimebaseFrequency);
			sTimerFrequency = kK1TimebaseFrequency;
			gKernelArgs.arch_args.timerFrequency = sTimerFrequency;
		}
		// Beacon: K1 clusters to their rated 1.6 GHz (P1 BUCK1 to 1.05 V
		// first). After the 24 MHz timebase fix above: it measures with it.
		if (gKernelArgs.arch_args.fdt != NULL) {
			gKernelArgs.arch_args.cpuFrequency = beacon_k1_cpu_boost(
				gKernelArgs.arch_args.fdt, gBootHart, sTimerFrequency);
		}
	}
	// M9: K1 only, so JH7110 boot logs stay as in 0.7.
	if (sSocId == kRiscvSocK1)
	dprintf("K1: soc %" B_PRIu32 ", memAttr %" B_PRIu32 ", cacheOps %" B_PRIu32
		" (block %" B_PRIu32 "), dmaNonCoherent %" B_PRIu32 ", dmaLimit %#"
		B_PRIx64 "\n", gKernelArgs.arch_args.socId,
		gKernelArgs.arch_args.memAttrBackend,
		gKernelArgs.arch_args.cacheOpsBackend,
		gKernelArgs.arch_args.cacheBlockSize,
		gKernelArgs.arch_args.dmaNonCoherent,
		(uint64)gKernelArgs.arch_args.dmaLimit);

	if (sNonCoherentDisplaySoC && sCcache.size != 0) {
		gKernelArgs.arch_args.ccache = sCcache;
		dprintf("ccache: %#" B_PRIx64 " (%#" B_PRIx64 "), display not cache "
			"coherent: kernel will flush the frame buffer\n",
			(uint64)sCcache.start, (uint64)sCcache.size);
	} else
		gKernelArgs.arch_args.ccache = {.start = 0, .size = 0};
}


// Beacon: EFI block reads on the K1 (non-coherent DMA). Called by
// EfiDevice::ReadAt before and after each ReadBlocks: cbo.flush writes back
// any dirty line in the buffer (so it cannot later overwrite the DMA data)
// and invalidates it (so the CPU then reads what the DMA wrote). See
// docs/beacon/FINDINGS.md.
extern "C" void
beacon_dma_read_sync(addr_t start, size_t size)
{
	if (size == 0 || sSocId != kRiscvSocK1 || !beacon_cache_ops_usable())
		return;
	const size_t block = sCbomBlockSize != 0 ? sCbomBlockSize : 64;
	addr_t end = start + size;
	asm volatile("fence rw, rw" ::: "memory");
	for (addr_t line = start & ~(addr_t)(block - 1); line < end; line += block)
		asm volatile(".insn i 0x0f, 2, x0, 2(%0)" :: "r"(line) : "memory");
	asm volatile("fence rw, rw" ::: "memory");
}


// Beacon: the JH7110 display engine does not snoop the CPU caches, so frame
// buffer writes made by the loader show up as noise until they leave the L2
// cache. Push a range out through the SiFive ccache Flush64 register (the
// kernel does the same periodically once it runs). Physical addresses are
// identity mapped while EFI boot services are active.
extern "C" void
beacon_flush_display_range(addr_t start, size_t size)
{
	if (size == 0)
		return;

	// Beacon (K1 and other Zicbom SoCs whose display does not snoop): write
	// the lines back with cbo.flush. The loader runs with the MMU off (U-Boot
	// leaves satp bare), so the physical address is the address to use.
	if (sSocId == kRiscvSocK1 && beacon_cache_ops_usable()) {
		const size_t block = sCbomBlockSize != 0 ? sCbomBlockSize : 64;
		addr_t end = start + size;
		asm volatile("fence rw, rw" ::: "memory");
		for (addr_t line = start & ~(addr_t)(block - 1); line < end;
				line += block) {
			asm volatile(".insn i 0x0f, 2, x0, 2(%0)"	// cbo.flush
				:: "r"(line) : "memory");
		}
		asm volatile("fence rw, rw" ::: "memory");
		return;
	}

	if (!sNonCoherentDisplaySoC || sCcache.size == 0)
		return;
	// Flush64 takes the cached (memory port) address; map an uncached-alias
	// address back to it.
	if (gFrameBufferAliasOffset != 0 && start >= gFrameBufferAliasOffset)
		start -= gFrameBufferAliasOffset;

	const size_t kLineSize = 64;
	const size_t kFlush64 = 0x200;
	volatile uint64* flush64 = (volatile uint64*)(addr_t)(sCcache.start + kFlush64);
	addr_t end = start + size;
	__sync_synchronize();
	for (addr_t line = start & ~(addr_t)(kLineSize - 1); line < end;
			line += kLineSize)
		*flush64 = line;
	__sync_synchronize();
}


// #pragma mark - Beacon M9: loader trap report (Milk-V Jupiter bring-up)


/*!	Until the kernel installs its own stvec, a fault in the loader lands in
	the firmware's (U-Boot's) handler, which prints addresses relative to
	U-Boot and resets: on the Jupiter's first boot that report came through
	a garbled console and could not be mapped to loader code. On the K1 (or
	with the beacon_trace load option) this handler takes over: it prints
	scause/sepc/stval/ra/sp, the loader image base and sepc/ra as offsets
	into BOOTRISCV64.EFI (map them with the loader's symbols), three times
	in plain ASCII, then waits for the watchdog / power cycle. It runs on
	its own stack, so a stack overflow can still be reported. Only t0-t2
	of the faulting context are lost. The kernel replaces stvec at entry.
*/
#include <efi/protocol/loaded-image.h>
#include <arch/riscv64/beacon_k1_diag.h>

static uint64 sBeaconImageBase = 0;
static uint64 sBeaconImageSize = 0;

extern "C" void beacon_loader_trap_entry(void);
extern "C" void beacon_loader_trap(uint64 ra, uint64 sp);
asm(
	".text\n"
	".balign 4\n"
	".global beacon_loader_trap_entry\n"
	"beacon_loader_trap_entry:\n"
	"	csrci	sstatus, 2\n"			// SIE off
	"	mv	t1, sp\n"
	"	lla	t0, beacon_loader_trap_stack_end\n"
	"	andi	sp, t0, -16\n"
	"	mv	a0, ra\n"
	"	mv	a1, t1\n"
	"	call	beacon_loader_trap\n"
	"1:	wfi\n"
	"	j	1b\n"
	".bss\n"
	".balign 16\n"
	"beacon_loader_trap_stack:\n"
	"	.space	8192\n"
	"beacon_loader_trap_stack_end:\n"
	".text\n"
);


static const char*
beacon_scause_name(uint64 cause)
{
	if ((int64)cause < 0)
		return "interrupt";
	switch (cause) {
		case 0: return "instruction misaligned";
		case 1: return "instruction access fault";
		case 2: return "illegal instruction";
		case 3: return "breakpoint";
		case 4: return "load misaligned";
		case 5: return "load access fault";
		case 6: return "store misaligned";
		case 7: return "store access fault";
		case 8: return "ecall from U";
		case 9: return "ecall from S";
		case 12: return "instruction page fault";
		case 13: return "load page fault";
		case 15: return "store page fault";
		default: return "other";
	}
}


extern "C" void
beacon_loader_trap(uint64 ra, uint64 sp)
{
	uint64 cause, epc, tval, satp;
	asm volatile("csrr %0, scause" : "=r"(cause));
	asm volatile("csrr %0, sepc" : "=r"(epc));
	asm volatile("csrr %0, stval" : "=r"(tval));
	asm volatile("csrr %0, satp" : "=r"(satp));
	uint64 base = sBeaconImageBase;
	bool epcIn = epc >= base && epc < base + sBeaconImageSize;
	bool raIn = ra >= base && ra < base + sBeaconImageSize;
	for (int i = 0; i < 3; i++) {
		dprintf("\nBEACON LOADER TRAP %d/3: scause %#" B_PRIx64 " (%s)\n",
			i + 1, cause, beacon_scause_name(cause));
		dprintf("BEACON LOADER TRAP: sepc %#" B_PRIx64 " stval %#" B_PRIx64
			" ra %#" B_PRIx64 " sp %#" B_PRIx64 " satp %#" B_PRIx64 "\n", epc,
			tval, ra, sp, satp);
		dprintf("BEACON LOADER TRAP: image base %#" B_PRIx64 " size %#"
			B_PRIx64 "; sepc %s+%#" B_PRIx64 ", ra %s+%#" B_PRIx64 "\n",
			base, sBeaconImageSize, epcIn ? "loader" : "OUTSIDE",
			epcIn ? epc - base : epc, raIn ? "loader" : "OUTSIDE",
			raIn ? ra - base : ra);
	}
	dprintf("BEACON LOADER TRAP: stopped; power-cycle the board (the "
		"firmware watchdog may reset it)\n");
}


extern "C" void
beacon_loader_trap_install(void)
{
	if (sSocId != kRiscvSocK1 && !gBeaconK1Trace)
		return;
	efi_guid guid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
	efi_loaded_image_protocol* image = NULL;
	if (kBootServices->HandleProtocol(kImage, &guid, (void**)&image)
			== EFI_SUCCESS && image != NULL) {
		sBeaconImageBase = (uint64)(addr_t)image->ImageBase;
		sBeaconImageSize = image->ImageSize;
	}
	asm volatile("csrw stvec, %0" : : "r"((addr_t)beacon_loader_trap_entry));
	dprintf("Beacon: loader trap handler on (image base %#" B_PRIx64
		", size %#" B_PRIx64 ")%s\n", sBeaconImageBase, sBeaconImageSize,
		gBeaconK1Trace ? ", beacon_trace on" : "");
}
