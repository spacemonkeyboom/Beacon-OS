/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Copyright 2026, The Beacon Project.
 * Ported from the Linux mvx driver, if/mvx_mmu.c:
 *   (C) COPYRIGHT 2021-2021 Arm Technology (China) Co., Ltd.
 *   SPDX-License-Identifier: GPL-2.0-only
 * See linlon_mmu.h and THIRD_PARTY.md.
 *
 * Differences from Linux: no dma_map_page()/dma_sync (the page supplier
 * returns non-cacheable pages), kernel pointers of L2 tables kept in
 * linlon_mmu::l2_table instead of phys_to_virt(), no dma-buf and no secure
 * (external L2) pages, no debugfs.
 */


#include "linlon_mmu.h"

#include <stdlib.h>
#include <string.h>


#define VA_BITS			32
#define INDEX_SHIFT		10
#define INDEX_MASK		((1u << INDEX_SHIFT) - 1)
#define PTE_AP_SHIFT	0
#define PTE_AP_MASK		0x3u
#define PTE_PA_SHIFT	2
#define PTE_PA_MASK		((1u << 28) - 1)
#define PTE_ATTR_SHIFT	30
#define PTE_ATTR_MASK	0x3u

// mvx_mmu_map_pages(): the rest of a reservation maps "physical address
// PAGE_SIZE" with no access, which cannot corrupt memory
#define DUMMY_PAGE_BUS	LINLON_PAGE_SIZE


static inline unsigned
l1_index(linlon_va va)
{
	return (va >> (LINLON_PAGE_SHIFT + INDEX_SHIFT)) & INDEX_MASK;
}


static inline unsigned
l2_index(linlon_va va)
{
	return (va >> LINLON_PAGE_SHIFT) & INDEX_MASK;
}


static inline uint64_t
pte_bus(linlon_pte pte)
{
	return ((uint64_t)(pte >> PTE_PA_SHIFT) & PTE_PA_MASK) << LINLON_PAGE_SHIFT;
}


extern "C" linlon_pte
linlon_mmu_set_pte(linlon_mmu_attr attr, uint64_t bus, linlon_mmu_access access)
{
	return ((uint32_t)attr << PTE_ATTR_SHIFT)
		| ((uint32_t)((bus >> LINLON_PAGE_SHIFT) & PTE_PA_MASK) << PTE_PA_SHIFT)
		| ((uint32_t)access << PTE_AP_SHIFT);
}


extern "C" int
linlon_mmu_init(linlon_mmu* mmu, const linlon_page_ops* ops)
{
	memset(mmu, 0, sizeof(*mmu));
	mmu->ops = ops;
	if (ops->alloc(ops->cookie, &mmu->l1) != LINLON_OK)
		return LINLON_ENOMEM;
	mmu->l1_table = (linlon_pte*)mmu->l1.kva;
	return LINLON_OK;
}


extern "C" void
linlon_mmu_destroy(linlon_mmu* mmu)
{
	if (mmu->ops == NULL)
		return;
	for (unsigned i = 0; i < LINLON_PTE_PER_TABLE; i++) {
		if (mmu->l2_table[i] == NULL)
			continue;
		linlon_page page = { mmu->l2_bus[i], mmu->l2_table[i] };
		mmu->l1_table[i] = 0;
		mmu->ops->free(mmu->ops->cookie, &page);
		mmu->l2_table[i] = NULL;
	}
	if (mmu->l1_table != NULL)
		mmu->ops->free(mmu->ops->cookie, &mmu->l1);
	mmu->l1_table = NULL;
	mmu->ops = NULL;
}


extern "C" linlon_pte
linlon_mmu_l0_pte(const linlon_mmu* mmu)
{
	return linlon_mmu_set_pte(LINLON_ATTR_PRIVATE, mmu->l1.bus,
		LINLON_ACCESS_READ_WRITE);
}


//!	mvx_mmu.c ptw(): pointer to the L2 entry of `va`, allocating the L2
//!	table when `alloc` is set.
static volatile linlon_pte*
ptw(linlon_mmu* mmu, linlon_va va, bool alloc)
{
	unsigned index = l1_index(va);
	if (mmu->l2_table[index] == NULL) {
		if (!alloc)
			return NULL;
		linlon_page page;
		if (mmu->ops->alloc(mmu->ops->cookie, &page) != LINLON_OK)
			return NULL;
		mmu->l2_table[index] = (linlon_pte*)page.kva;
		mmu->l2_bus[index] = page.bus;
		mmu->l2_count++;
		((volatile linlon_pte*)mmu->l1_table)[index] = linlon_mmu_set_pte(
			LINLON_ATTR_PRIVATE, page.bus, LINLON_ACCESS_READ_ONLY);
	}
	return (volatile linlon_pte*)mmu->l2_table[index] + l2_index(va);
}


static int
map_page(linlon_mmu* mmu, linlon_va va, uint64_t bus, linlon_mmu_attr attr,
	linlon_mmu_access access)
{
	if (((uint64_t)va | bus) & LINLON_PAGE_MASK)
		return LINLON_EFAULT;
	if (bus >> LINLON_PA_BITS)
		return LINLON_EFAULT;

	volatile linlon_pte* pte = ptw(mmu, va, true);
	if (pte == NULL)
		return LINLON_ENOMEM;
	if (pte_bus(*pte) != 0)
		return LINLON_EAGAIN;
	*pte = linlon_mmu_set_pte(attr, bus, access);
	return LINLON_OK;
}


static void
unmap_page(linlon_mmu* mmu, linlon_va va)
{
	volatile linlon_pte* pte = ptw(mmu, va, false);
	if (pte != NULL)
		*pte = 0;
}


extern "C" int
linlon_mmu_map_pa(linlon_mmu* mmu, linlon_va va, uint64_t bus, size_t size,
	linlon_mmu_attr attr, linlon_mmu_access access)
{
	size_t offset;
	for (offset = 0; offset < size; offset += LINLON_PAGE_SIZE) {
		int ret = map_page(mmu, va + offset, bus + offset, attr, access);
		if (ret != LINLON_OK) {
			while (offset > 0) {
				offset -= LINLON_PAGE_SIZE;
				unmap_page(mmu, va + offset);
			}
			return ret;
		}
	}
	return LINLON_OK;
}


extern "C" void
linlon_mmu_unmap_va(linlon_mmu* mmu, linlon_va va, size_t size)
{
	for (size_t offset = 0; offset < size; offset += LINLON_PAGE_SIZE)
		unmap_page(mmu, va + offset);
}


extern "C" linlon_pte
linlon_mmu_lookup(const linlon_mmu* mmu, linlon_va va)
{
	const linlon_pte* table = mmu->l2_table[l1_index(va)];
	if (table == NULL)
		return 0;
	return ((const volatile linlon_pte*)table)[l2_index(va)];
}


//	#pragma mark - pages


static linlon_pages*
pages_new(size_t capacity)
{
	size_t size = sizeof(linlon_pages) + capacity * sizeof(linlon_page);
	linlon_pages* pages = (linlon_pages*)malloc(size);
	if (pages != NULL)
		memset(pages, 0, size);
	if (pages != NULL)
		pages->capacity = capacity;
	return pages;
}


extern "C" linlon_pages*
linlon_pages_alloc(const linlon_page_ops* ops, size_t count, size_t capacity)
{
	if (capacity < count)
		capacity = count;
	linlon_pages* pages = pages_new(capacity);
	if (pages == NULL)
		return NULL;
	pages->ops = ops;
	for (pages->count = 0; pages->count < count; pages->count++) {
		if (ops->alloc(ops->cookie, &pages->page[pages->count])
				!= LINLON_OK) {
			linlon_pages_free(pages);
			return NULL;
		}
	}
	return pages;
}


extern "C" linlon_pages*
linlon_pages_wrap(const uint64_t* bus, size_t count)
{
	linlon_pages* pages = pages_new(count);
	if (pages == NULL)
		return NULL;
	for (size_t i = 0; i < count; i++) {
		pages->page[i].bus = bus[i];
		pages->page[i].kva = NULL;
	}
	pages->count = count;
	return pages;
}


//!	mvx_mmu.c remap_pages(): after a resize, pages past the new count map
//!	the dummy page again, new pages are mapped in.
static int
remap_pages(linlon_pages* pages, size_t oldCount)
{
	if (pages->mmu == NULL)
		return LINLON_OK;
	while (pages->count < oldCount) {
		oldCount--;
		linlon_va va = pages->va + oldCount * LINLON_PAGE_SIZE;
		unmap_page(pages->mmu, va);
		int ret = map_page(pages->mmu, va, DUMMY_PAGE_BUS,
			LINLON_ATTR_PRIVATE, LINLON_ACCESS_NO);
		if (ret != LINLON_OK)
			return ret;
	}
	while (pages->count > oldCount) {
		linlon_va va = pages->va + oldCount * LINLON_PAGE_SIZE;
		unmap_page(pages->mmu, va);
		int ret = map_page(pages->mmu, va, pages->page[oldCount].bus,
			pages->attr, pages->access);
		if (ret != LINLON_OK)
			return ret;
		oldCount++;
	}
	return LINLON_OK;
}


extern "C" int
linlon_pages_resize(linlon_pages* pages, size_t count)
{
	if (pages->ops == NULL)
		return LINLON_EINVAL;
	if (count > pages->capacity)
		return LINLON_ENOMEM;
	size_t oldCount = pages->count;
	while (pages->count > count) {
		pages->count--;
		pages->ops->free(pages->ops->cookie, &pages->page[pages->count]);
		pages->page[pages->count].bus = 0;
		pages->page[pages->count].kva = NULL;
	}
	while (pages->count < count) {
		if (pages->ops->alloc(pages->ops->cookie, &pages->page[pages->count])
				!= LINLON_OK) {
			remap_pages(pages, oldCount);
			return LINLON_ENOMEM;
		}
		pages->count++;
	}
	return remap_pages(pages, oldCount);
}


extern "C" void
linlon_pages_free(linlon_pages* pages)
{
	if (pages == NULL)
		return;
	linlon_pages_unmap(pages);
	if (pages->ops != NULL) {
		for (size_t i = 0; i < pages->count; i++)
			pages->ops->free(pages->ops->cookie, &pages->page[i]);
	}
	free(pages);
}


extern "C" int
linlon_pages_map(linlon_mmu* mmu, linlon_va va, linlon_pages* pages,
	linlon_mmu_attr attr, linlon_mmu_access access)
{
	size_t i;
	int ret = LINLON_OK;
	for (i = 0; i < pages->count; i++) {
		ret = map_page(mmu, va + i * LINLON_PAGE_SIZE, pages->page[i].bus,
			attr, access);
		if (ret != LINLON_OK)
			goto unmap;
	}
	for (; i < pages->capacity; i++) {
		ret = map_page(mmu, va + i * LINLON_PAGE_SIZE, DUMMY_PAGE_BUS,
			LINLON_ATTR_PRIVATE, LINLON_ACCESS_NO);
		if (ret != LINLON_OK)
			goto unmap;
	}
	pages->mmu = mmu;
	pages->va = va;
	pages->attr = attr;
	pages->access = access;
	return LINLON_OK;

unmap:
	while (i-- > 0)
		unmap_page(mmu, va + i * LINLON_PAGE_SIZE);
	return ret;
}


extern "C" void
linlon_pages_unmap(linlon_pages* pages)
{
	if (pages->mmu == NULL)
		return;
	for (size_t i = 0; i < pages->capacity; i++)
		unmap_page(pages->mmu, pages->va + i * LINLON_PAGE_SIZE);
	pages->mmu = NULL;
	pages->va = 0;
}


extern "C" int
linlon_pages_write(linlon_pages* pages, size_t offset, const void* data,
	size_t size)
{
	const uint8_t* src = (const uint8_t*)data;
	while (size > 0) {
		size_t index = offset >> LINLON_PAGE_SHIFT;
		if (index >= pages->count || pages->page[index].kva == NULL)
			return LINLON_EFAULT;
		size_t inPage = offset & LINLON_PAGE_MASK;
		size_t n = LINLON_PAGE_SIZE - inPage;
		if (n > size)
			n = size;
		memcpy((uint8_t*)pages->page[index].kva + inPage, src, n);
		src += n;
		offset += n;
		size -= n;
	}
	return LINLON_OK;
}
