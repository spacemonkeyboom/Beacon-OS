/*
 * Copyright 2026, The Beacon Project.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _BEACON_DMA_POOL_H
#define _BEACON_DMA_POOL_H


#include <module.h>


/*!	Beacon DMA pool: one physically contiguous region below 4 GiB, taken
	by the kernel early at boot (before anything can fragment physical
	memory), from which media drivers get long contiguous DMA buffers.
	Haiku cannot move pages, so after hours of use a fresh
	B_32_BIT_CONTIGUOUS run of 12-100 MiB may no longer exist; Linux solves
	the same with CMA. See docs/beacon/DMA-POOL.md.

	Private kernel interface (built into the kernel, no ABI promise). If
	get_module() fails, there is no pool (disabled, or not this SoC): use
	create_area(B_32_BIT_CONTIGUOUS) as before. A failed alloc() should
	also fall back to create_area().

	A block is page aligned and physically contiguous. `virt` is a cached
	kernel mapping of it (the same kind of mapping create_area() gives);
	cache maintenance stays the driver's job. Blocks are not cleared unless
	BEACON_DMA_CLEAR is passed (then cleared through `virt`, so the caller
	must flush before a non-coherent device reads them).
*/

#define BEACON_DMA_POOL_MODULE_NAME	"generic/beacon_dma_pool/v1"

enum {
	BEACON_DMA_CLEAR		= 0x01,
		// zero the block (through the cached mapping)
	BEACON_DMA_LONG_LIVED	= 0x02,
		// kept for a long time (e.g. until driver unload): placed at the
		// top of the pool so it does not split the space that per-session
		// buffers come and go in
};

typedef struct beacon_dma_block {
	phys_addr_t	phys;
	void*		virt;
	size_t		size;		// rounded up to whole pages
} beacon_dma_block;

typedef struct beacon_dma_pool_stats {
	phys_addr_t	base;
	size_t		total;
	size_t		used;
	size_t		peak;
	size_t		largest_free;
	uint32		blocks;
	uint32		failures;
} beacon_dma_pool_stats;

typedef struct beacon_dma_pool_module_info {
	module_info	info;

	status_t	(*alloc)(size_t size, uint32 flags, const char* owner,
					beacon_dma_block* block);
	status_t	(*free)(const beacon_dma_block* block);
	void		(*get_stats)(beacon_dma_pool_stats* stats);
} beacon_dma_pool_module_info;


#endif	/* _BEACON_DMA_POOL_H */
