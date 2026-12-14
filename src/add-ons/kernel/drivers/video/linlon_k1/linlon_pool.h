/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, The Beacon Project.
 *
 * VPU-reachable memory for linlon_k1 (Beacon code, no third-party code):
 *  - linlon_pool: 4 KiB pages for page tables, firmware text/BSS, message
 *    queues and firmware RPC allocations, carved from 1 MiB kernel areas
 *    that are mapped non-cacheable (Svpbmt NC) on the non-coherent K1;
 *  - linlon_dma_buffer: one area per frame or bitstream buffer, cached
 *    (with cache maintenance) or non-cacheable, with its page bus list.
 * Bus addresses follow the K1 dma-ranges: RAM below 2 GiB is seen 1:1,
 * RAM at 4 GiB and up 2 GiB lower (phys_cpu2vpu() of the Linux driver).
 */
#ifndef LINLON_POOL_H
#define LINLON_POOL_H


#include <OS.h>

#include "linlon_mmu.h"


#define LINLON_POOL_CHUNK_PAGES		256
#define LINLON_POOL_MAX_CHUNKS		512		// 512 MiB


struct linlon_pool_chunk {
	area_id		area;
	uint8*		base;
	uint32		used;
	uint32		bitmap[LINLON_POOL_CHUNK_PAGES / 32];
	uint64		bus[LINLON_POOL_CHUNK_PAGES];
};

struct linlon_pool {
	linlon_pool_chunk*	chunks[LINLON_POOL_MAX_CHUNKS];
	uint32				chunk_count;
	uint32				pages_used;
	linlon_page_ops		ops;
};

//! CPU physical address -> VPU bus address; false if the VPU cannot
//! reach it (2..4 GiB, or beyond its 40-bit space).
bool		linlon_cpu_to_bus(phys_addr_t phys, uint64* bus);

void		linlon_pool_init(linlon_pool* pool);
//! Frees every chunk. Only after the VPU stopped using the memory.
void		linlon_pool_destroy(linlon_pool* pool);


struct linlon_dma_buffer {
	area_id			area;
	uint8*			kva;
	size_t			size;		// page multiple
	bool			cached;
	linlon_pages*	pages;		// wrapped bus list, for linlon_pages_map
};

status_t	linlon_dma_buffer_alloc(linlon_dma_buffer* buffer, const char* name,
				size_t size, bool cached);
void		linlon_dma_buffer_free(linlon_dma_buffer* buffer);
//! Before the VPU owns a cached buffer: write back and drop its lines.
void		linlon_dma_buffer_to_device(linlon_dma_buffer* buffer);
//! After the VPU wrote a cached buffer: drop stale lines (`size` bytes).
void		linlon_dma_buffer_from_device(linlon_dma_buffer* buffer,
				size_t size);


#endif	// LINLON_POOL_H
