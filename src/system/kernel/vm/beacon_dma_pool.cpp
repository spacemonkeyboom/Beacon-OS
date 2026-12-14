/*
 * Copyright 2026, The Beacon Project.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 */

/*!	Beacon DMA pool: a physically contiguous region below 4 GiB, taken once
	early at boot, handed out to media drivers in page-granular blocks.

	Why (2026-12-04, Orange Pi RV, 8 GiB, 3 GiB of it below 4 GiB): after
	hours of Netfarer, `vm_page_allocate_page_run(): Failed to allocate run
	of length 3060 (0 785920) in second iteration` and the DC8200 overlay
	(12 MiB) and Wave511 (23 MiB task buffer, ~100 MiB per 1080p stream)
	could not get their B_32_BIT_CONTIGUOUS areas any more. Haiku does not
	migrate pages, so once wired slab areas and user pages are scattered
	through low memory, no long free run comes back until reboot. Linux has
	CMA for this; this is the simple, dedicated variant: the pages are
	reserved for the pool's clients only (nothing else may use them).

	Placement inside the pool: best fit, from the bottom, for per-session
	buffers; BEACON_DMA_LONG_LIVED blocks (kept until driver unload) go to
	the top so they never split the space in the middle. Block bookkeeping
	is a small sorted array: the clients hold a few dozen blocks at most.

	Size: setting `size_mib` in the driver settings file
	`beacon_dma_pool` (~/config/settings/kernel/drivers/beacon_dma_pool);
	0 disables it. Default: on StarFive JH7110/JH7110S and SpacemiT K1
	(FDT root compatible, kPoolSocs) 256 MiB with >= 3.5 GiB RAM,
	160 MiB with >= 1.5 GiB,
	96 MiB with >= 768 MiB; off on every other machine. Never more than a
	quarter of the RAM below 4 GiB.
*/


#include <vm/beacon_dma_pool.h>

#include <stdlib.h>
#include <string.h>

#include <ByteOrder.h>
#include <KernelExport.h>
#include <OS.h>
#include <driver_settings.h>
#include <beacon_dma_pool.h>

#include <boot/kernel_args.h>
#include <debug.h>
#include <lock.h>
#include <util/AutoLock.h>
#include <vm/vm.h>
#include <vm/vm_page.h>
#include <vm/VMAddressSpace.h>


#define POOL_LOG(x...)	dprintf("beacon_dma_pool: " x)


static const phys_addr_t kFourGiB = 0x100000000ULL;
static const uint32 kMaxBlocks = 128;
static const size_t kHighWaterStep = 32 * 1024 * 1024;
static const size_t kMaxSizeMiB = 1024;

struct pool_block {
	page_num_t	start;		// first page, relative to the pool
	page_num_t	count;
	char		owner[24];
	bool		longLived;
};

static mutex sLock = MUTEX_INITIALIZER("beacon dma pool");
static area_id sArea = -1;
static uint8* sVirt = NULL;
static phys_addr_t sPhys = 0;
static page_num_t sPages = 0;
static pool_block sBlocks[kMaxBlocks];	// sorted by start
static uint32 sBlockCount = 0;
static page_num_t sUsedPages = 0;
static page_num_t sPeakPages = 0;
static size_t sLoggedHighWater = 0;
static uint32 sFailures = 0;


// #pragma mark - sizing


#ifdef __riscv
extern void* gFDT;

/*!	Root "compatible" prefixes of the SoCs whose media drivers use the
	pool: StarFive JH7110/JH7110S (dc8200_overlay, wave511_jh7110,
	powervr_jh7110) and SpacemiT K1 (saturn_overlay; mainline "spacemit,k1",
	vendor "spacemit,k1x"/"spacemit,k1-x" on the Milk-V Jupiter, "ky,x1" on
	the Orange Pi RV2). On the K1 all RAM below 4 GiB is below 2 GiB, which
	is what the Saturn DPU needs.
*/
static const char* const kPoolSocs[] = {
	"starfive,jh7110",
	"spacemit,k1",
	"ky,x1",
};


/*!	True when the FDT root node's "compatible" list has an entry starting
	with one of kPoolSocs. The kernel does not link
	libfdt; this walks the root node's properties only (they come before
	its first child node by the devicetree spec).
*/
static bool
fdt_root_has_pool_soc()
{
	const uint8* fdt = (const uint8*)gFDT;
	if (fdt == NULL)
		return false;
	const uint32* header = (const uint32*)fdt;
	if (B_BENDIAN_TO_HOST_INT32(header[0]) != 0xd00dfeed)
		return false;
	uint32 totalSize = B_BENDIAN_TO_HOST_INT32(header[1]);
	uint32 structOffset = B_BENDIAN_TO_HOST_INT32(header[2]);
	uint32 stringsOffset = B_BENDIAN_TO_HOST_INT32(header[3]);
	if (structOffset >= totalSize || stringsOffset >= totalSize)
		return false;

	uint32 pos = structOffset;
	bool inRoot = false;
	while (pos + 4 <= totalSize) {
		uint32 token = B_BENDIAN_TO_HOST_INT32(*(const uint32*)(fdt + pos));
		pos += 4;
		if (token == 1) {			// FDT_BEGIN_NODE
			if (inRoot)
				return false;		// first child: root properties done
			inRoot = true;
			while (pos < totalSize && fdt[pos] != '\0')
				pos++;
			pos = (pos + 1 + 3) & ~3u;
		} else if (token == 3) {	// FDT_PROP
			if (pos + 8 > totalSize)
				return false;
			uint32 length
				= B_BENDIAN_TO_HOST_INT32(*(const uint32*)(fdt + pos));
			uint32 nameOffset
				= B_BENDIAN_TO_HOST_INT32(*(const uint32*)(fdt + pos + 4));
			pos += 8;
			if (length > totalSize - pos
				|| nameOffset >= totalSize - stringsOffset)
				return false;
			const char* name = (const char*)fdt + stringsOffset + nameOffset;
			if (strcmp(name, "compatible") == 0) {
				const char* list = (const char*)fdt + pos;
				uint32 i = 0;
				while (i < length) {
					const char* entry = list + i;
					size_t entryLength = strnlen(entry, length - i);
					for (size_t k = 0; k < sizeof(kPoolSocs) / sizeof(kPoolSocs[0]);
							k++) {
						if (strncmp(entry, kPoolSocs[k],
								strlen(kPoolSocs[k])) == 0)
							return true;
					}
					i += entryLength + 1;
				}
				return false;
			}
			pos = (pos + length + 3) & ~3u;
		} else if (token == 4) {	// FDT_NOP
			continue;
		} else
			return false;			// FDT_END_NODE / FDT_END / garbage
	}
	return false;
}
#endif


static size_t
default_size_mib(phys_size_t totalMemory)
{
#ifdef __riscv
	if (!fdt_root_has_pool_soc())
		return 0;
	const phys_size_t MiB = 1024 * 1024;
	if (totalMemory >= 3584 * MiB)
		return 256;
	if (totalMemory >= 1536 * MiB)
		return 160;
	if (totalMemory >= 768 * MiB)
		return 96;
#endif
	(void)totalMemory;
	return 0;
}


// #pragma mark - allocator (sLock held)


static page_num_t
largest_free_locked()
{
	page_num_t largest = 0;
	page_num_t cursor = 0;
	for (uint32 i = 0; i <= sBlockCount; i++) {
		page_num_t end = i < sBlockCount ? sBlocks[i].start : sPages;
		if (end - cursor > largest)
			largest = end - cursor;
		if (i < sBlockCount)
			cursor = sBlocks[i].start + sBlocks[i].count;
	}
	return largest;
}


static void
dump_blocks_locked(bool kdl)
{
	for (uint32 i = 0; i < sBlockCount; i++) {
		const pool_block& b = sBlocks[i];
		if (kdl) {
			kprintf("  %#" B_PRIxPHYSADDR " %8" B_PRIuSIZE " KiB %s%s\n",
				sPhys + b.start * B_PAGE_SIZE,
				(size_t)b.count * B_PAGE_SIZE / 1024, b.owner,
				b.longLived ? " (long-lived)" : "");
		} else {
			POOL_LOG("  block %#" B_PRIxPHYSADDR " %" B_PRIuSIZE " KiB %s%s\n",
				sPhys + b.start * B_PAGE_SIZE,
				(size_t)b.count * B_PAGE_SIZE / 1024, b.owner,
				b.longLived ? " (long-lived)" : "");
		}
	}
}


/*!	Returns the index the new block was inserted at, or -1. */
static int32
allocate_locked(page_num_t count, bool longLived)
{
	if (sBlockCount >= kMaxBlocks || count == 0 || count > sPages)
		return -1;

	// gap i lies before block i (gap sBlockCount: after the last block)
	int32 bestGap = -1;
	page_num_t bestSize = 0;
	page_num_t bestStart = 0;
	page_num_t cursor = 0;
	for (uint32 i = 0; i <= sBlockCount; i++) {
		page_num_t end = i < sBlockCount ? sBlocks[i].start : sPages;
		page_num_t size = end - cursor;
		if (size >= count) {
			if (longLived) {
				// highest gap wins; place at its top
				bestGap = (int32)i;
				bestSize = size;
				bestStart = end - count;
			} else if (bestGap < 0 || size < bestSize) {
				bestGap = (int32)i;
				bestSize = size;
				bestStart = cursor;
			}
		}
		if (i < sBlockCount)
			cursor = sBlocks[i].start + sBlocks[i].count;
	}
	if (bestGap < 0)
		return -1;

	memmove(&sBlocks[bestGap + 1], &sBlocks[bestGap],
		(sBlockCount - bestGap) * sizeof(pool_block));
	pool_block& b = sBlocks[bestGap];
	b.start = bestStart;
	b.count = count;
	b.longLived = longLived;
	b.owner[0] = '\0';
	sBlockCount++;
	sUsedPages += count;
	if (sUsedPages > sPeakPages)
		sPeakPages = sUsedPages;
	return bestGap;
}


// #pragma mark - module interface


static status_t
pool_alloc(size_t size, uint32 flags, const char* owner,
	beacon_dma_block* block)
{
	if (block == NULL || size == 0)
		return B_BAD_VALUE;
	if (sArea < 0)
		return B_NO_INIT;

	page_num_t count = (size + B_PAGE_SIZE - 1) / B_PAGE_SIZE;
	bool longLived = (flags & BEACON_DMA_LONG_LIVED) != 0;

	MutexLocker locker(sLock);
	int32 index = allocate_locked(count, longLived);
	if (index < 0) {
		sFailures++;
		POOL_LOG("%s: %" B_PRIuSIZE " KiB failed: %" B_PRIuSIZE " of %"
			B_PRIuSIZE " KiB used in %" B_PRIu32 " blocks, largest free %"
			B_PRIuSIZE " KiB (failure %" B_PRIu32 ")\n",
			owner != NULL ? owner : "?", (size_t)count * B_PAGE_SIZE / 1024,
			(size_t)sUsedPages * B_PAGE_SIZE / 1024,
			(size_t)sPages * B_PAGE_SIZE / 1024, sBlockCount,
			(size_t)largest_free_locked() * B_PAGE_SIZE / 1024, sFailures);
		dump_blocks_locked(false);
		return B_NO_MEMORY;
	}
	pool_block& b = sBlocks[index];
	strlcpy(b.owner, owner != NULL ? owner : "?", sizeof(b.owner));
	block->phys = sPhys + b.start * B_PAGE_SIZE;
	block->virt = sVirt + b.start * B_PAGE_SIZE;
	block->size = (size_t)count * B_PAGE_SIZE;

	size_t peak = (size_t)sPeakPages * B_PAGE_SIZE;
	if (peak >= sLoggedHighWater + kHighWaterStep) {
		sLoggedHighWater = peak - peak % kHighWaterStep;
		POOL_LOG("high water %" B_PRIuSIZE " MiB of %" B_PRIuSIZE " MiB (%"
			B_PRIu32 " blocks, last: %s %" B_PRIuSIZE " KiB)\n",
			peak / (1024 * 1024), (size_t)sPages * B_PAGE_SIZE / (1024 * 1024),
			sBlockCount, b.owner, block->size / 1024);
	}
	locker.Unlock();

	// The block is ours alone now: clear it outside the lock.
	if ((flags & BEACON_DMA_CLEAR) != 0)
		memset(block->virt, 0, block->size);
	return B_OK;
}


static status_t
pool_free(const beacon_dma_block* block)
{
	if (block == NULL || sArea < 0)
		return B_BAD_VALUE;
	if (block->phys < sPhys
		|| block->phys >= sPhys + (phys_addr_t)sPages * B_PAGE_SIZE)
		return B_BAD_ADDRESS;
	page_num_t start = (block->phys - sPhys) / B_PAGE_SIZE;

	MutexLocker locker(sLock);
	for (uint32 i = 0; i < sBlockCount; i++) {
		if (sBlocks[i].start != start)
			continue;
		if ((size_t)sBlocks[i].count * B_PAGE_SIZE != block->size) {
			POOL_LOG("free: %#" B_PRIxPHYSADDR " size mismatch (%" B_PRIuSIZE
				" vs %" B_PRIuSIZE "), not freed\n", block->phys, block->size,
				(size_t)sBlocks[i].count * B_PAGE_SIZE);
			return B_BAD_VALUE;
		}
		sUsedPages -= sBlocks[i].count;
		memmove(&sBlocks[i], &sBlocks[i + 1],
			(sBlockCount - i - 1) * sizeof(pool_block));
		sBlockCount--;
		return B_OK;
	}
	POOL_LOG("free: %#" B_PRIxPHYSADDR " is not an allocated block\n",
		block->phys);
	return B_BAD_ADDRESS;
}


static void
pool_get_stats(beacon_dma_pool_stats* stats)
{
	if (stats == NULL)
		return;
	MutexLocker locker(sLock);
	stats->base = sPhys;
	stats->total = (size_t)sPages * B_PAGE_SIZE;
	stats->used = (size_t)sUsedPages * B_PAGE_SIZE;
	stats->peak = (size_t)sPeakPages * B_PAGE_SIZE;
	stats->largest_free = (size_t)largest_free_locked() * B_PAGE_SIZE;
	stats->blocks = sBlockCount;
	stats->failures = sFailures;
}


static int
dump_pool(int argc, char** argv)
{
	if (sArea < 0) {
		kprintf("beacon dma pool: not reserved\n");
		return 0;
	}
	kprintf("beacon dma pool: %" B_PRIuSIZE " KiB at %#" B_PRIxPHYSADDR
		", used %" B_PRIuSIZE " KiB, peak %" B_PRIuSIZE " KiB, largest free %"
		B_PRIuSIZE " KiB, %" B_PRIu32 " blocks, %" B_PRIu32 " failures\n",
		(size_t)sPages * B_PAGE_SIZE / 1024, sPhys,
		(size_t)sUsedPages * B_PAGE_SIZE / 1024,
		(size_t)sPeakPages * B_PAGE_SIZE / 1024,
		(size_t)largest_free_locked() * B_PAGE_SIZE / 1024, sBlockCount,
		sFailures);
	dump_blocks_locked(true);
	return 0;
}


static status_t
pool_std_ops(int32 op, ...)
{
	switch (op) {
		case B_MODULE_INIT:
			// No pool (disabled, not this SoC, or reservation failed):
			// the caller falls back to create_area().
			return sArea >= 0 ? B_OK : B_DEV_NOT_READY;
		case B_MODULE_UNINIT:
			return B_OK;
	}
	return B_ERROR;
}


extern "C" beacon_dma_pool_module_info gBeaconDmaPoolModule;
beacon_dma_pool_module_info gBeaconDmaPoolModule = {
	{
		BEACON_DMA_POOL_MODULE_NAME,
		B_KEEP_LOADED,
		pool_std_ops
	},
	pool_alloc,
	pool_free,
	pool_get_stats
};


// #pragma mark - boot


void
beacon_dma_pool_init(kernel_args* args)
{
	phys_size_t totalMemory = 0;
	phys_size_t lowMemory = 0;
	for (uint32 i = 0; i < args->num_physical_memory_ranges; i++) {
		phys_addr_t start = args->physical_memory_range[i].start;
		phys_size_t size = args->physical_memory_range[i].size;
		totalMemory += size;
		if (start < kFourGiB)
			lowMemory += start + size > kFourGiB ? kFourGiB - start : size;
	}

	size_t sizeMiB = default_size_mib(totalMemory);
	const char* source = "default";
	void* settings = load_driver_settings("beacon_dma_pool");
	if (settings != NULL) {
		const char* value = get_driver_parameter(settings, "size_mib", NULL,
			NULL);
		if (value != NULL) {
			sizeMiB = strtoul(value, NULL, 0);
			source = "setting";
		}
		unload_driver_settings(settings);
	}
	if (sizeMiB > kMaxSizeMiB)
		sizeMiB = kMaxSizeMiB;
	size_t limitMiB = (size_t)(lowMemory / 4 / (1024 * 1024));
	if (sizeMiB > limitMiB)
		sizeMiB = limitMiB;
	if (sizeMiB == 0) {
		dprintf("beacon_dma_pool: off (%s; %" B_PRIu64 " MiB below 4 GiB)\n",
			source, (uint64)(lowMemory / (1024 * 1024)));
		return;
	}

	size_t size = sizeMiB * 1024 * 1024;
	virtual_address_restrictions virtualRestrictions = {};
	virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
	physical_address_restrictions physicalRestrictions = {};
	physicalRestrictions.high_address = kFourGiB;
	physicalRestrictions.alignment = 1024 * 1024;
	void* virt = NULL;
	// Not cleared here (a quarter second at boot); blocks are cleared on
	// request (BEACON_DMA_CLEAR).
	area_id area = create_area_etc(VMAddressSpace::KernelID(),
		"beacon dma pool", size, B_CONTIGUOUS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, CREATE_AREA_DONT_CLEAR, 0,
		&virtualRestrictions, &physicalRestrictions, &virt);
	if (area < 0) {
		dprintf("beacon_dma_pool: reserving %" B_PRIuSIZE " MiB below 4 GiB "
			"failed: %s; drivers use create_area()\n", sizeMiB,
			strerror(area));
		return;
	}
	physical_entry entry;
	if (get_memory_map(virt, size, &entry, 1) != B_OK || entry.size < size
		|| entry.address + size > kFourGiB) {
		dprintf("beacon_dma_pool: reserved area is not one run below 4 GiB; "
			"dropped\n");
		delete_area(area);
		return;
	}

	sArea = area;
	sVirt = (uint8*)virt;
	sPhys = entry.address;
	sPages = size / B_PAGE_SIZE;
	add_debugger_command("dmapool", &dump_pool,
		"Show the Beacon DMA pool and its blocks");
	dprintf("beacon_dma_pool: %" B_PRIuSIZE " MiB at %#" B_PRIxPHYSADDR
		" (%s; RAM %" B_PRIu64 " MiB, %" B_PRIu64 " MiB below 4 GiB)\n",
		sizeMiB, sPhys, source, (uint64)(totalMemory / (1024 * 1024)),
		(uint64)(lowMemory / (1024 * 1024)));
}
