/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, The Beacon Project.
 *
 * See linlon_pool.h. Beacon code, no third-party code.
 */


#include "linlon_pool.h"

#include <stdlib.h>
#include <string.h>

#include <KernelExport.h>

#include <arch/riscv64/arch_memory_attr.h>


#define INFO(x...)	dprintf("linlon_k1: " x)

#define CHUNK_SIZE	(LINLON_POOL_CHUNK_PAGES * B_PAGE_SIZE)


bool
linlon_cpu_to_bus(phys_addr_t phys, uint64* bus)
{
	const uint64 k2G = 0x80000000ull;
	const uint64 k4G = 0x100000000ull;
	if (phys < k2G) {
		*bus = phys;
		return true;
	}
	if (phys < k4G)
		return false;
	uint64 value = phys - k2G;
	if (value >> LINLON_PA_BITS)
		return false;
	*bus = value;
	return true;
}


//!	Bus address of every page of a locked area; false if one is not
//!	reachable by the VPU.
static bool
area_bus_pages(const uint8* base, size_t size, uint64* bus)
{
	for (size_t offset = 0; offset < size; offset += B_PAGE_SIZE) {
		physical_entry entry;
		if (get_memory_map(base + offset, B_PAGE_SIZE, &entry, 1) != B_OK)
			return false;
		if (!linlon_cpu_to_bus(entry.address, &bus[offset / B_PAGE_SIZE]))
			return false;
	}
	return true;
}


static status_t
make_uncached(area_id area)
{
	if (!riscv_dma_non_coherent())
		return B_OK;
	return riscv_dma_area_uncached(area, "linlon_k1");
}


static linlon_pool_chunk*
chunk_create()
{
	linlon_pool_chunk* chunk = (linlon_pool_chunk*)malloc(sizeof(*chunk));
	if (chunk == NULL)
		return NULL;
	memset(chunk, 0, sizeof(*chunk));
	void* address;
	chunk->area = create_area("linlon_k1 pool", &address,
		B_ANY_KERNEL_ADDRESS, CHUNK_SIZE, B_FULL_LOCK,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
	if (chunk->area < 0) {
		free(chunk);
		return NULL;
	}
	chunk->base = (uint8*)address;
	status_t status = make_uncached(chunk->area);
	if (status != B_OK || !area_bus_pages(chunk->base, CHUNK_SIZE,
			chunk->bus)) {
		INFO("pool chunk unusable (%s)\n", status != B_OK
			? strerror(status) : "page out of VPU reach");
		delete_area(chunk->area);
		free(chunk);
		return NULL;
	}
	return chunk;
}


static int
pool_alloc(void* cookie, linlon_page* page)
{
	linlon_pool* pool = (linlon_pool*)cookie;
	linlon_pool_chunk* chunk = NULL;
	for (uint32 i = 0; i < pool->chunk_count; i++) {
		if (pool->chunks[i]->used < LINLON_POOL_CHUNK_PAGES) {
			chunk = pool->chunks[i];
			break;
		}
	}
	if (chunk == NULL) {
		if (pool->chunk_count >= LINLON_POOL_MAX_CHUNKS)
			return LINLON_ENOMEM;
		chunk = chunk_create();
		if (chunk == NULL)
			return LINLON_ENOMEM;
		pool->chunks[pool->chunk_count++] = chunk;
	}
	for (uint32 word = 0; word < LINLON_POOL_CHUNK_PAGES / 32; word++) {
		if (chunk->bitmap[word] == 0xffffffff)
			continue;
		uint32 bit = __builtin_ctz(~chunk->bitmap[word]);
		uint32 index = word * 32 + bit;
		chunk->bitmap[word] |= 1u << bit;
		chunk->used++;
		pool->pages_used++;
		page->kva = chunk->base + index * B_PAGE_SIZE;
		page->bus = chunk->bus[index];
		memset(page->kva, 0, B_PAGE_SIZE);
		return LINLON_OK;
	}
	return LINLON_ENOMEM;
}


static void
pool_free(void* cookie, const linlon_page* page)
{
	linlon_pool* pool = (linlon_pool*)cookie;
	for (uint32 i = 0; i < pool->chunk_count; i++) {
		linlon_pool_chunk* chunk = pool->chunks[i];
		uint8* kva = (uint8*)page->kva;
		if (kva < chunk->base || kva >= chunk->base + CHUNK_SIZE)
			continue;
		uint32 index = (kva - chunk->base) / B_PAGE_SIZE;
		uint32 mask = 1u << (index % 32);
		if ((chunk->bitmap[index / 32] & mask) == 0) {
			INFO("pool: double free of page %" B_PRIu32 "\n", index);
			return;
		}
		chunk->bitmap[index / 32] &= ~mask;
		chunk->used--;
		pool->pages_used--;
		return;
	}
	INFO("pool: free of unknown page %p\n", page->kva);
}


void
linlon_pool_init(linlon_pool* pool)
{
	memset(pool, 0, sizeof(*pool));
	pool->ops.alloc = pool_alloc;
	pool->ops.free = pool_free;
	pool->ops.cookie = pool;
}


void
linlon_pool_destroy(linlon_pool* pool)
{
	for (uint32 i = 0; i < pool->chunk_count; i++) {
		delete_area(pool->chunks[i]->area);
		free(pool->chunks[i]);
		pool->chunks[i] = NULL;
	}
	pool->chunk_count = 0;
	pool->pages_used = 0;
}


//	#pragma mark - buffers


status_t
linlon_dma_buffer_alloc(linlon_dma_buffer* buffer, const char* name,
	size_t size, bool cached)
{
	memset(buffer, 0, sizeof(*buffer));
	buffer->area = -1;
	size = (size + B_PAGE_SIZE - 1) & ~(size_t)(B_PAGE_SIZE - 1);
	if (size == 0)
		return B_BAD_VALUE;
	// cache maintenance needs the Zicbom/T-Head ops; without them use NC
	if (cached && riscv_dma_non_coherent() && !riscv_cache_ops_available())
		cached = false;

	void* address;
	buffer->area = create_area(name, &address, B_ANY_KERNEL_ADDRESS, size,
		B_FULL_LOCK, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
	if (buffer->area < 0)
		return buffer->area;
	buffer->kva = (uint8*)address;
	buffer->size = size;
	buffer->cached = cached;

	status_t status = B_OK;
	if (!cached)
		status = make_uncached(buffer->area);
	uint64* bus = (uint64*)malloc(size / B_PAGE_SIZE * sizeof(uint64));
	if (status == B_OK && bus == NULL)
		status = B_NO_MEMORY;
	if (status == B_OK && !area_bus_pages(buffer->kva, size, bus))
		status = B_BAD_ADDRESS;
	if (status == B_OK) {
		buffer->pages = linlon_pages_wrap(bus, size / B_PAGE_SIZE);
		if (buffer->pages == NULL)
			status = B_NO_MEMORY;
	}
	free(bus);
	if (status != B_OK) {
		linlon_dma_buffer_free(buffer);
		return status;
	}
	memset(buffer->kva, 0, size);
	if (cached)
		linlon_dma_buffer_to_device(buffer);
	return B_OK;
}


void
linlon_dma_buffer_free(linlon_dma_buffer* buffer)
{
	if (buffer->pages != NULL)
		linlon_pages_free(buffer->pages);
	if (buffer->area >= 0)
		delete_area(buffer->area);
	memset(buffer, 0, sizeof(*buffer));
	buffer->area = -1;
}


void
linlon_dma_buffer_to_device(linlon_dma_buffer* buffer)
{
	if (buffer->cached && riscv_dma_non_coherent())
		riscv_cache_flush_range((addr_t)buffer->kva, buffer->size);
}


void
linlon_dma_buffer_from_device(linlon_dma_buffer* buffer, size_t size)
{
	if (size > buffer->size)
		size = buffer->size;
	if (buffer->cached && riscv_dma_non_coherent())
		riscv_cache_invalidate_range((addr_t)buffer->kva, size);
}
