/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Copyright 2026, The Beacon Project.
 * Register map and LSID handling ported from the Linux mvx driver
 * (dev/mvx_hwreg.{c,h}, dev/mvx_lsid.c, dev/mvx_dev.c irq_top()):
 *   (C) COPYRIGHT 2021-2021 Arm Technology (China) Co., Ltd.
 *   SPDX-License-Identifier: GPL-2.0-only
 * See THIRD_PARTY.md.
 */
#ifndef LINLON_HW_H
#define LINLON_HW_H


#include <OS.h>


// global registers (mvx_hwreg.c get_offset())
#define REG_HARDWARE_ID		0x00
#define REG_ENABLE			0x04
#define REG_NCORES			0x08
#define REG_NLSID			0x0c
#define REG_CORELSID		0x10
#define REG_JOBQUEUE		0x14
#define REG_IRQVE			0x18
#define REG_CLKFORCE		0x24
#define REG_FUSE			0x34
#define REG_CONFIG			0x38
#define REG_PROTCTRL		0x40
#define REG_RESET			0x50

// per-LSID registers at 0x200 + 0x40 * lsid (mvx_hwreg.c get_lsid_offset())
#define LSID_CTRL			0x00
#define LSID_MMU_CTRL		0x04
#define LSID_NPROT			0x08
#define LSID_ALLOC			0x0c
#define LSID_FLUSH_ALL		0x10
#define LSID_SCHED			0x14
#define LSID_TERMINATE		0x18
#define LSID_LIRQVE			0x1c
#define LSID_IRQHOST		0x20
#define LSID_INTSIG			0x24
#define LSID_STREAMID		0x2c
#define LSID_BUSATTR_0		0x30
#define LSID_BUSATTR_1		0x34
#define LSID_BUSATTR_2		0x38
#define LSID_BUSATTR_3		0x3c

#define LINLON_MAX_LSID		4
#define LINLON_INTERRUPT	74		// PLIC source of the VPU

// mvx_hwreg.h
#define JOBQUEUE_JOB_BITS		8
#define JOBQUEUE_JOB_MASK		0xff
#define JOBQUEUE_JOB_INVALID	0xf
#define JOBQUEUE_NJOBS			4
#define JOBQUEUE_LSID_MASK		0xf
#define JOBQUEUE_NCORES_SHIFT	4
#define CORELSID_LSID_BITS		4
#define CTRL_DISALLOW_MASK		0xff
#define CTRL_MAXCORES_SHIFT		8
#define CTRL_MAXCORES_MASK		0xf
#define ALLOC_FREE				0
#define ALLOC_NON_PROTECTED		1


//! The device: registers, interrupt state, one stream at a time.
struct linlon_hw {
	volatile uint8*	regs;
	uint32			ncores;
	uint32			nlsid;
	sem_id			irq_sem;		// released by the interrupt handler
	int32			irq_count;
	int32			irq_lsids;		// LSIDs seen by the handler (OR)
	bool			irq_installed;
	int32			irq_storm;		// set by the handler: too many IRQs
	bigtime_t		irq_window_start;
	int32			irq_window_count;
	int32			core_resets;
	bool			trace;			// "verbose true" in the settings
};


static inline uint32
linlon_read(linlon_hw* hw, uint32 offset)
{
	uint32 value = *(volatile uint32*)(hw->regs + offset);
	__asm__ __volatile__("fence i, ir" ::: "memory");
	return value;
}


static inline void
linlon_write(linlon_hw* hw, uint32 offset, uint32 value)
{
	// memory (descriptors, page tables in NC RAM) before the device write
	__asm__ __volatile__("fence rw, o" ::: "memory");
	*(volatile uint32*)(hw->regs + offset) = value;
}


static inline uint32
linlon_lsid_read(linlon_hw* hw, uint32 lsid, uint32 reg)
{
	return linlon_read(hw, 0x200 + 0x40 * lsid + reg);
}


static inline void
linlon_lsid_write(linlon_hw* hw, uint32 lsid, uint32 reg, uint32 value)
{
	linlon_write(hw, 0x200 + 0x40 * lsid + reg, value);
}


//! mvx_lsid_pcb: what is programmed into an LSID when it is mapped.
struct linlon_pcb {
	uint32	ctrl;
	uint32	mmu_ctrl;
	uint32	irqhost;
	uint32	nprot;
};

status_t	linlon_lsid_map(linlon_hw* hw, uint32 lsid, const linlon_pcb* pcb);
void		linlon_lsid_unmap(linlon_hw* hw, uint32 lsid, linlon_pcb* pcb);
status_t	linlon_lsid_jobqueue_add(linlon_hw* hw, uint32 lsid,
				uint32 ncores);
void		linlon_lsid_jobqueue_remove(linlon_hw* hw, uint32 lsid);
bool		linlon_lsid_idle(linlon_hw* hw, uint32 lsid);
//! TERMINATE with a bound (Linux polls forever); false on timeout.
bool		linlon_lsid_terminate(linlon_hw* hw, uint32 lsid,
				bigtime_t timeout);
//! RESET = 1, wait for every core to report 0xf, CLKFORCE = 0.
status_t	linlon_core_reset(linlon_hw* hw, bigtime_t timeout,
				uint32* corelsid, uint32* usecs);

int32		linlon_interrupt(void* data);


#endif	// LINLON_HW_H
