/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Copyright 2026, The Beacon Project.
 * Ported from the Linux mvx driver, if/mvx_mmu.h and if/mvx_mmu.c:
 *   (C) COPYRIGHT 2021-2021 Arm Technology (China) Co., Ltd.
 *   SPDX-License-Identifier: GPL-2.0-only
 * (SpacemiT linux-6.6, drivers/media/platform/spacemit/vpu_k1x; see
 * THIRD_PARTY.md for the commit and the licence-notice remarks.)
 *
 * The Linlon (Mali-V500 family) VPU MMU: two levels, 32-bit VA, 4 KiB
 * pages, 1024 32-bit entries per table. PTE = attr << 30 | (bus >> 12) << 2
 * | access. The Linux code keeps the bus address in each PTE and turns it
 * back into a kernel pointer with phys_to_virt(); Haiku has no such
 * mapping, so this port keeps the kernel pointer of every L2 table and of
 * every page next to its bus address.
 *
 * This file and linlon_mmu.cpp use only <stdint.h>/<string.h>/<stdlib.h>,
 * so tools/linlon_host_test.cpp can build them on the host and check the
 * page tables against the vendor rules with the real firmware files.
 */
#ifndef LINLON_MMU_H
#define LINLON_MMU_H


#include <stddef.h>
#include <stdint.h>


#define LINLON_PAGE_SHIFT		12
#define LINLON_PAGE_SIZE		(1u << LINLON_PAGE_SHIFT)
#define LINLON_PAGE_MASK		(LINLON_PAGE_SIZE - 1)
#define LINLON_PTE_PER_TABLE	1024
#define LINLON_PA_BITS			40

// error codes of the MMU/firmware-image layer (mapped to status_t by the
// driver)
enum {
	LINLON_OK		= 0,
	LINLON_ENOMEM	= -1,
	LINLON_EAGAIN	= -2,	// VA already mapped (callers move on)
	LINLON_EFAULT	= -3,
	LINLON_EINVAL	= -4,
};

enum linlon_mmu_attr {
	LINLON_ATTR_PRIVATE		= 0,
	LINLON_ATTR_REFFRAME	= 1,
	LINLON_ATTR_SHARED_RO	= 2,
	LINLON_ATTR_SHARED_RW	= 3,
};

enum linlon_mmu_access {
	LINLON_ACCESS_NO			= 0,
	LINLON_ACCESS_READ_ONLY		= 1,
	LINLON_ACCESS_EXECUTABLE	= 2,
	LINLON_ACCESS_READ_WRITE	= 3,
};

typedef uint32_t linlon_pte;
typedef uint32_t linlon_va;


//! One 4 KiB page the VPU can reach: its bus address (what goes into a
//! PTE; on the K1 the CPU address minus 2 GiB above 4 GiB) and its
//! kernel pointer (NULL for external pages the driver never touches).
struct linlon_page {
	uint64_t	bus;
	void*		kva;
};

//! Page supplier. alloc() returns a zeroed page; the kernel version hands
//! out pages of non-cacheable (Svpbmt NC) areas, so neither the tables nor
//! the firmware memory need cache maintenance on the non-coherent K1.
struct linlon_page_ops {
	int		(*alloc)(void* cookie, linlon_page* page);
	void	(*free)(void* cookie, const linlon_page* page);
	void*	cookie;
};

struct linlon_mmu {
	const linlon_page_ops*	ops;
	linlon_page				l1;
	linlon_pte*				l1_table;
	linlon_pte*				l2_table[LINLON_PTE_PER_TABLE];
	uint64_t				l2_bus[LINLON_PTE_PER_TABLE];
	uint32_t				l2_count;
};

//! mvx_mmu_pages: `count` pages, VA space reserved for `capacity` pages
//! (the rest maps the no-access dummy page 0x1000, as in Linux).
struct linlon_pages {
	const linlon_page_ops*	ops;		// NULL: external pages, not freed
	linlon_mmu*				mmu;		// set while mapped
	linlon_va				va;
	linlon_mmu_attr			attr;
	linlon_mmu_access		access;
	size_t					count;
	size_t					capacity;
	linlon_page				page[];
};


#ifdef __cplusplus
extern "C" {
#endif

linlon_pte	linlon_mmu_set_pte(linlon_mmu_attr attr, uint64_t bus,
				linlon_mmu_access access);

int			linlon_mmu_init(linlon_mmu* mmu, const linlon_page_ops* ops);
//! Frees the L1 and every L2 table (not the mapped pages).
void		linlon_mmu_destroy(linlon_mmu* mmu);
//! L0 PTE for the LSID MMU_CTRL register (mvx_session.c fw_bin_ready()).
linlon_pte	linlon_mmu_l0_pte(const linlon_mmu* mmu);

int			linlon_mmu_map_pa(linlon_mmu* mmu, linlon_va va, uint64_t bus,
				size_t size, linlon_mmu_attr attr, linlon_mmu_access access);
void		linlon_mmu_unmap_va(linlon_mmu* mmu, linlon_va va, size_t size);
//! PTE at `va`, or 0 if there is no L2 table / no mapping.
linlon_pte	linlon_mmu_lookup(const linlon_mmu* mmu, linlon_va va);

linlon_pages* linlon_pages_alloc(const linlon_page_ops* ops, size_t count,
				size_t capacity);
//! Wraps pages owned elsewhere (frame and bitstream buffers).
linlon_pages* linlon_pages_wrap(const uint64_t* bus, size_t count);
int			linlon_pages_resize(linlon_pages* pages, size_t count);
void		linlon_pages_free(linlon_pages* pages);
int			linlon_pages_map(linlon_mmu* mmu, linlon_va va,
				linlon_pages* pages, linlon_mmu_attr attr,
				linlon_mmu_access access);
void		linlon_pages_unmap(linlon_pages* pages);
//! Copies into the pages from byte `offset` (kernel memory only).
int			linlon_pages_write(linlon_pages* pages, size_t offset,
				const void* data, size_t size);

#ifdef __cplusplus
}
#endif


#endif	// LINLON_MMU_H
