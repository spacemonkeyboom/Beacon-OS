/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT License.
 *
 * Beacon: memory types in page table entries and data cache maintenance by
 * address, for RISC-V SoCs whose bus masters do not snoop the CPU caches.
 *
 * SoC-neutral layer with swappable back ends, chosen by the boot loader
 * (arch_kernel_args memAttrBackend / cacheOpsBackend):
 *   page attributes: Svpbmt (PBMT, PTE bits 61-62; SpacemiT K1) now,
 *                    XTheadMae (PTE bits 59-63; Allwinner D1 C906) later
 *   cache ops:       Zicbom (cbo.clean/inval/flush; K1) now,
 *                    XTheadCmo (th.dcache.*; D1) later
 * Without a back end everything is a no-op, which is today's behaviour on
 * the JH7110 (U74: no Svpbmt, no Zicbom).
 */
#ifndef _KERNEL_ARCH_RISCV64_MEMORY_ATTR_H
#define _KERNEL_ARCH_RISCV64_MEMORY_ATTR_H


#include <OS.h>
#include <SupportDefs.h>


struct kernel_args;


// PTE bits that carry a memory type (Svpbmt uses 61-62, XTheadMae 59-63).
#define RISCV_PTE_MEMORY_TYPE_MASK	(0x1fULL << 59)


#ifdef __cplusplus
extern "C" {
#endif

void	riscv_memory_attr_init(struct kernel_args* args);

// PTE bits for a Haiku memory type (B_UNCACHED_MEMORY,
// B_WRITE_COMBINING_MEMORY, ...; 0 = default cached memory).
uint64	riscv_pte_memory_type_bits(uint32 memoryType);

bool	riscv_memory_types_available(void);
	// true when B_WRITE_COMBINING_MEMORY really maps non-cacheable
bool	riscv_cache_ops_available(void);
uint32	riscv_cache_block_size(void);
// Virtual address ranges, mapped. Whole cache blocks are affected.
void	riscv_cache_clean_range(addr_t address, size_t size);
	// write dirty lines back to memory (before a device reads)
void	riscv_cache_flush_range(addr_t address, size_t size);
	// write back and invalidate
void	riscv_cache_invalidate_range(addr_t address, size_t size);
	// discard lines (after a device wrote); only for block-aligned buffers

// Beacon K1 M2 (USB): DMA helpers for drivers. All are no-ops (or report
// "coherent") unless the loader said DMA is non-coherent (SpacemiT K1), so
// JH7110 boards keep their old behaviour.
uint32	riscv_soc_id(void);
	// arch_kernel_args socId (kRiscvSoc*; 0 = unknown/other)
bool	riscv_soc_is_k1(void);
	// SpacemiT K1 / Ky X1 (for K1-gated bring-up traces in drivers)
bool	riscv_dma_non_coherent(void);
	// true when bus masters do not snoop the CPU caches
void	riscv_cache_flush_physical_range(phys_addr_t address, size_t size);
	// write back + invalidate a physical RAM range through the kernel's
	// physical map (for physical_entry / generic_io_vec DMA buffers)
status_t riscv_dma_area_uncached(area_id area, const char* who);
	// on non-coherent SoCs with Svpbmt: remap a (contiguous, wired) kernel
	// DMA area non-cacheable (PBMT NC), flushing its lines first. B_OK and
	// no change elsewhere; B_NOT_SUPPORTED if DMA is non-coherent but no
	// PTE memory types exist (the caller must then do cache maintenance).

#ifdef __cplusplus
}
#endif


#endif	/* _KERNEL_ARCH_RISCV64_MEMORY_ATTR_H */
