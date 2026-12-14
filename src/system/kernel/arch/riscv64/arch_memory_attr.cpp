/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT License.
 *
 * Beacon: memory types in page table entries and data cache maintenance by
 * address (see arch_memory_attr.h). Written from the RISC-V privileged
 * specification (Svpbmt) and the Zicbom specification; no code copied.
 */


#include <arch/riscv64/arch_memory_attr.h>
#include <arch/riscv64/beacon_k1_diag.h>

#include <arch/riscv64/arch_vm_translation_map.h>
#include <boot/kernel_args.h>
#include <debug.h>
#include <KernelExport.h>
#include <OS.h>
#include <safemode.h>
#include <string.h>
#include <vm/vm.h>


// Svpbmt PBMT field values (PTE bits 62:61)
static const uint64 kPbmtShift = 61;
static const uint64 kPbmtNC = 1;	// non-cacheable, idempotent, weakly ordered
static const uint64 kPbmtIO = 2;	// non-cacheable, non-idempotent, strong
	// (reserved for M1: device memory mapped through RAM-like PMAs)

// Safe-mode / kernel settings switch to run without PTE memory types, in
// case a firmware leaves menvcfg.PBMTE off on a core that has Svpbmt (the
// PBMT bits then make every such PTE fault).
static const char* kNoPbmtSetting = "beacon_no_pbmt";

static uint32 sMemAttrBackend = kRiscvMemAttrNone;
static uint32 sCacheOpsBackend = kRiscvCacheOpsNone;
static uint32 sCacheBlockSize = 64;
static uint32 sSocId = 0;
static bool sDmaNonCoherent = false;


void
riscv_memory_attr_init(kernel_args* args)
{
	sMemAttrBackend = args->arch_args.memAttrBackend;
	sCacheOpsBackend = args->arch_args.cacheOpsBackend;
	sSocId = args->arch_args.socId;
	sDmaNonCoherent = args->arch_args.dmaNonCoherent != 0;
	if (args->arch_args.cacheBlockSize >= 16
		&& (args->arch_args.cacheBlockSize
			& (args->arch_args.cacheBlockSize - 1)) == 0)
		sCacheBlockSize = args->arch_args.cacheBlockSize;

	if (sMemAttrBackend != kRiscvMemAttrNone
		&& get_safemode_boolean_early(args, kNoPbmtSetting, false)) {
		dprintf("memory attributes: %s set, PTE memory types off\n",
			kNoPbmtSetting);
		sMemAttrBackend = kRiscvMemAttrNone;
	}
	if (sMemAttrBackend == kRiscvMemAttrXTheadMae) {
		// TODO (MQ-Pro, MQ0): XTheadMae needs the cacheable bits on *normal*
		// memory too, in the loader's tables as well; until that exists,
		// leave the PTEs alone.
		dprintf("memory attributes: XTheadMae back end not written yet\n");
		sMemAttrBackend = kRiscvMemAttrNone;
	}
#if BEACON_K1_DIAG_NO_CBO
	if (args->arch_args.socId == kRiscvSocK1
		&& sCacheOpsBackend != kRiscvCacheOpsNone) {
		dprintf("K1 diag: no-cbo image, cache ops forced off (no frame "
			"buffer flusher, stale screen expected)\n");
		sCacheOpsBackend = kRiscvCacheOpsNone;
	}
#endif
	if (sCacheOpsBackend == kRiscvCacheOpsXTheadCmo) {
		dprintf("cache ops: XTheadCmo back end not written yet\n");
		sCacheOpsBackend = kRiscvCacheOpsNone;
	}

	dprintf("memory attributes: %s; cache ops: %s, %" B_PRIu32 "-byte blocks; "
		"DMA %s, limit %#" B_PRIx64 "\n",
		sMemAttrBackend == kRiscvMemAttrSvpbmt ? "Svpbmt" : "none",
		sCacheOpsBackend == kRiscvCacheOpsZicbom ? "Zicbom" : "none",
		sCacheBlockSize,
		args->arch_args.dmaNonCoherent ? "non-coherent" : "coherent",
		(uint64)args->arch_args.dmaLimit);
}


uint64
riscv_pte_memory_type_bits(uint32 memoryType)
{
	if (sMemAttrBackend != kRiscvMemAttrSvpbmt)
		return 0;

	switch (memoryType & B_MEMORY_TYPE_MASK) {
		case B_WRITE_COMBINING_MEMORY:
			// Frame buffers: written by the CPU, scanned out by a display
			// engine that does not snoop the caches (K1 DPU).
			return kPbmtNC << kPbmtShift;
		case B_UNCACHED_MEMORY:
			// map_physical_memory() defaults to this for every mapping,
			// RAM included, and drivers may still use atomics on such RAM.
			// M0 keeps PMA (cached for RAM, I/O for device regions, as
			// before); the DMA work (M1) decides per use.
		default:
			return 0;
	}
}


bool
riscv_memory_types_available(void)
{
	return sMemAttrBackend == kRiscvMemAttrSvpbmt;
}


bool
riscv_cache_ops_available(void)
{
	return sCacheOpsBackend == kRiscvCacheOpsZicbom;
}


uint32
riscv_cache_block_size(void)
{
	return sCacheBlockSize;
}


// cbo.* are I-type MISC-MEM (opcode 0x0f, funct3 2) with rd = x0 and the
// operation in imm[11:0]: 0 inval, 1 clean, 2 flush. Spelled with .insn so
// no -march change is needed.
#define CBO_LOOP(op, start, size) \
	do { \
		addr_t _end = (start) + (size); \
		asm volatile("fence rw, rw" ::: "memory"); \
		for (addr_t _line = (start) & ~(addr_t)(sCacheBlockSize - 1); \
				_line < _end; _line += sCacheBlockSize) { \
			asm volatile(".insn i 0x0f, 2, x0, " #op "(%0)" \
				:: "r"(_line) : "memory"); \
		} \
		asm volatile("fence rw, rw" ::: "memory"); \
	} while (false)


void
riscv_cache_clean_range(addr_t address, size_t size)
{
	if (sCacheOpsBackend == kRiscvCacheOpsZicbom && size != 0)
		CBO_LOOP(1, address, size);
}


void
riscv_cache_flush_range(addr_t address, size_t size)
{
	if (sCacheOpsBackend == kRiscvCacheOpsZicbom && size != 0)
		CBO_LOOP(2, address, size);
}


void
riscv_cache_invalidate_range(addr_t address, size_t size)
{
	// With menvcfg.CBIE = 01 the hardware turns this into a flush, which
	// is also safe.
	if (sCacheOpsBackend == kRiscvCacheOpsZicbom && size != 0)
		CBO_LOOP(0, address, size);
}


// #pragma mark - Beacon K1 M2: DMA helpers for drivers


uint32
riscv_soc_id(void)
{
	return sSocId;
}


bool
riscv_soc_is_k1(void)
{
	return sSocId == kRiscvSocK1;
}


bool
riscv_dma_non_coherent(void)
{
	return sDmaNonCoherent;
}


void
riscv_cache_flush_physical_range(phys_addr_t address, size_t size)
{
	if (!sDmaNonCoherent || sCacheOpsBackend != kRiscvCacheOpsZicbom
		|| size == 0) {
		return;
	}
	// Caches are physically tagged, so the kernel's physical map alias
	// reaches the same lines as any other mapping of this memory.
	CBO_LOOP(2, (addr_t)VirtFromPhys(address), size);
}


status_t
riscv_dma_area_uncached(area_id area, const char* who)
{
	if (!sDmaNonCoherent)
		return B_OK;

	static int32 sReported = 0;
	if (sMemAttrBackend != kRiscvMemAttrSvpbmt) {
		if (atomic_add(&sReported, 1) < 4) {
			dprintf("K1: dma: %s: non-coherent DMA but no PTE memory types; "
				"area %" B_PRId32 " stays cached\n", who, area);
		}
		return B_NOT_SUPPORTED;
	}

	// The physical base only matters to arch_vm_set_memory_type(), which
	// is a no-op on riscv64. RISCV64VMTranslationMap::Protect() flushes
	// the lines of each page as it turns non-cacheable.
	status_t status = vm_set_area_memory_type(area, 0,
		B_WRITE_COMBINING_MEMORY);
	if (atomic_add(&sReported, 1) < 4 || status != B_OK) {
		dprintf("K1: dma: %s: area %" B_PRId32 " mapped non-cacheable "
			"(Svpbmt NC): %s\n", who, area, strerror(status));
	}
	return status;
}
