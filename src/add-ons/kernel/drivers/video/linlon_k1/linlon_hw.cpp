/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Copyright 2026, The Beacon Project.
 * Ported from the Linux mvx driver: dev/mvx_lsid.c (mvx_lsid_map(),
 * mvx_lsid_unmap(), mvx_lsid_jobqueue_add(), mvx_lsid_jobqueue_remove(),
 * mvx_lsid_idle(), mvx_lsid_terminate()), dev/mvx_dev.c (irq_top(),
 * reset_hw()):
 *   (C) COPYRIGHT 2021-2021 Arm Technology (China) Co., Ltd.
 *   SPDX-License-Identifier: GPL-2.0-only
 * See THIRD_PARTY.md. Changes: bounded waits instead of endless polls,
 * an interrupt-storm guard, no DT "busattr" property (the defaults
 * 0, 0, 0x33, 0x33 of the Linux driver, which the K1 DT does not set).
 */


#include "linlon_hw.h"

#include <KernelExport.h>


#define INFO(x...)	dprintf("linlon_k1: " x)

// more than this many interrupts in 100 ms means the line is stuck: the
// worker then removes the handler and polls
#define IRQ_STORM_LIMIT		20000


static inline uint32
jobqueue_lsid(uint32 reg, uint32 nr)
{
	return (reg >> (JOBQUEUE_JOB_BITS * nr)) & JOBQUEUE_LSID_MASK;
}


static inline uint32
jobqueue_job(uint32 reg, uint32 nr)
{
	return (reg >> (JOBQUEUE_JOB_BITS * nr)) & JOBQUEUE_JOB_MASK;
}


static inline uint32
set_jobqueue_job(uint32 reg, uint32 nr, uint32 job)
{
	reg &= ~(JOBQUEUE_JOB_MASK << (nr * JOBQUEUE_JOB_BITS));
	return reg | (job << (JOBQUEUE_JOB_BITS * nr));
}


static inline uint32
set_lsid_ncores(uint32 reg, uint32 nr, uint32 lsid, uint32 ncores)
{
	reg &= ~(JOBQUEUE_JOB_MASK << (nr * JOBQUEUE_JOB_BITS));
	return reg | (((lsid & JOBQUEUE_LSID_MASK)
		| ((ncores - 1) << JOBQUEUE_NCORES_SHIFT)) << (nr * JOBQUEUE_JOB_BITS));
}


status_t
linlon_lsid_map(linlon_hw* hw, uint32 lsid, const linlon_pcb* pcb)
{
	if (linlon_lsid_read(hw, lsid, LSID_ALLOC) != ALLOC_FREE) {
		INFO("lsid %" B_PRIu32 " already allocated\n", lsid);
		return B_BUSY;
	}
	linlon_lsid_write(hw, lsid, LSID_ALLOC,
		pcb->nprot == 0 ? 2 : ALLOC_NON_PROTECTED);
	if (!linlon_lsid_terminate(hw, lsid, 100000)) {
		linlon_lsid_write(hw, lsid, LSID_ALLOC, ALLOC_FREE);
		return B_TIMED_OUT;
	}
	linlon_lsid_write(hw, lsid, LSID_CTRL, pcb->ctrl);
	linlon_lsid_write(hw, lsid, LSID_MMU_CTRL, pcb->mmu_ctrl);
	linlon_lsid_write(hw, lsid, LSID_FLUSH_ALL, 0);
	linlon_lsid_write(hw, lsid, LSID_BUSATTR_0, 0);
	linlon_lsid_write(hw, lsid, LSID_BUSATTR_1, 0);
	linlon_lsid_write(hw, lsid, LSID_BUSATTR_2, 0x33);
	linlon_lsid_write(hw, lsid, LSID_BUSATTR_3, 0x33);
	linlon_lsid_write(hw, lsid, LSID_LIRQVE, 0);
	linlon_lsid_write(hw, lsid, LSID_IRQHOST, pcb->irqhost);
	// linlon_write() fences every write, the wmb() of the Linux code
	linlon_lsid_write(hw, lsid, LSID_SCHED, 1);
	return B_OK;
}


void
linlon_lsid_unmap(linlon_hw* hw, uint32 lsid, linlon_pcb* pcb)
{
	if (linlon_lsid_read(hw, lsid, LSID_ALLOC) == ALLOC_FREE)
		return;
	linlon_lsid_write(hw, lsid, LSID_SCHED, 0);
	pcb->ctrl = linlon_lsid_read(hw, lsid, LSID_CTRL);
	pcb->mmu_ctrl = linlon_lsid_read(hw, lsid, LSID_MMU_CTRL);
	pcb->irqhost = linlon_lsid_read(hw, lsid, LSID_IRQHOST);
	pcb->nprot = linlon_lsid_read(hw, lsid, LSID_NPROT);
	linlon_lsid_write(hw, lsid, LSID_ALLOC, ALLOC_FREE);
}


status_t
linlon_lsid_jobqueue_add(linlon_hw* hw, uint32 lsid, uint32 ncores)
{
	linlon_write(hw, REG_ENABLE, 0);
	uint32 jobqueue = linlon_read(hw, REG_JOBQUEUE);
	uint32 i;
	for (i = 0; i < JOBQUEUE_NJOBS; i++) {
		if (jobqueue_lsid(jobqueue, i) == lsid)
			break;
	}
	if (i == JOBQUEUE_NJOBS) {
		for (i = 0; i < JOBQUEUE_NJOBS; i++) {
			if (jobqueue_lsid(jobqueue, i) == JOBQUEUE_JOB_INVALID) {
				jobqueue = set_lsid_ncores(jobqueue, i, lsid, ncores);
				linlon_write(hw, REG_JOBQUEUE, jobqueue);
				break;
			}
		}
	}
	linlon_write(hw, REG_ENABLE, 1);
	return i < JOBQUEUE_NJOBS ? B_OK : B_BUSY;
}


void
linlon_lsid_jobqueue_remove(linlon_hw* hw, uint32 lsid)
{
	uint32 ncores = linlon_read(hw, REG_NCORES);
	linlon_write(hw, REG_ENABLE, 0);
	uint32 jobqueue = linlon_read(hw, REG_JOBQUEUE);
	uint32 j = 0;
	for (uint32 i = 0; i < JOBQUEUE_NJOBS; i++) {
		if (jobqueue_lsid(jobqueue, i) != lsid)
			jobqueue = set_jobqueue_job(jobqueue, j++, jobqueue_job(jobqueue, i));
	}
	for (; j < JOBQUEUE_NJOBS; j++)
		jobqueue = set_lsid_ncores(jobqueue, j, JOBQUEUE_JOB_INVALID, ncores);
	linlon_write(hw, REG_JOBQUEUE, jobqueue);
	linlon_write(hw, REG_ENABLE, 1);
}


bool
linlon_lsid_idle(linlon_hw* hw, uint32 lsid)
{
	uint32 jobqueue = linlon_read(hw, REG_JOBQUEUE);
	uint32 corelsid = linlon_read(hw, REG_CORELSID);
	uint32 ncores = linlon_read(hw, REG_NCORES);
	for (uint32 i = 0; i < JOBQUEUE_NJOBS; i++) {
		if (jobqueue_lsid(jobqueue, i) == lsid)
			return false;
	}
	for (uint32 i = 0; i < ncores && i < 8; i++) {
		if (((corelsid >> (CORELSID_LSID_BITS * i)) & 0xf) == lsid)
			return false;
	}
	return true;
}


bool
linlon_lsid_terminate(linlon_hw* hw, uint32 lsid, bigtime_t timeout)
{
	linlon_lsid_write(hw, lsid, LSID_TERMINATE, 1);
	bigtime_t start = system_time();
	while (linlon_lsid_read(hw, lsid, LSID_TERMINATE) != 0) {
		if (system_time() - start > timeout) {
			INFO("lsid %" B_PRIu32 " terminate timed out\n", lsid);
			return false;
		}
		spin(5);
	}
	return true;
}


status_t
linlon_core_reset(linlon_hw* hw, bigtime_t timeout, uint32* _corelsid,
	uint32* _usecs)
{
	uint32 ncores = linlon_read(hw, REG_NCORES);
	if (ncores == 0 || ncores > 8) {
		INFO("implausible NCORES %#" B_PRIx32 ", no core reset\n", ncores);
		return B_DEVICE_NOT_FOUND;
	}
	uint32 mask = 0;
	for (uint32 i = 0; i < ncores; i++)
		mask = (mask << 4) | 0xf;

	bigtime_t start = system_time();
	linlon_write(hw, REG_RESET, 1);
	uint32 corelsid;
	while ((corelsid = linlon_read(hw, REG_CORELSID)) != mask) {
		if (system_time() - start > timeout) {
			INFO("core reset timeout: CORELSID %#" B_PRIx32 ", want %#"
				B_PRIx32 "\n", corelsid, mask);
			if (_corelsid != NULL)
				*_corelsid = corelsid;
			return B_TIMED_OUT;
		}
		spin(2);
	}
	linlon_write(hw, REG_CLKFORCE, 0);
	if (_corelsid != NULL)
		*_corelsid = corelsid;
	if (_usecs != NULL)
		*_usecs = (uint32)(system_time() - start);
	return B_OK;
}


//!	irq_top(): clear LIRQVE of every LSID that raised the line, wake the
//!	stream worker.
int32
linlon_interrupt(void* data)
{
	linlon_hw* hw = (linlon_hw*)data;
	if (hw->regs == NULL)
		return B_UNHANDLED_INTERRUPT;
	if (hw->irq_storm) {
		// the worker removes this handler soon; until then swallow it
		return B_HANDLED_INTERRUPT;
	}

	uint32 irqve = linlon_read(hw, REG_IRQVE);
	uint32 handled = 0;
	for (uint32 lsid = 0; lsid < hw->nlsid && lsid < LINLON_MAX_LSID; lsid++) {
		if ((irqve >> lsid) & 1) {
			linlon_lsid_write(hw, lsid, LSID_LIRQVE, 0);
			handled |= 1u << lsid;
		}
	}
	if (handled == 0)
		return B_UNHANDLED_INTERRUPT;

	atomic_or(&hw->irq_lsids, handled);
	atomic_add(&hw->irq_count, 1);

	bigtime_t now = system_time();
	if (now - hw->irq_window_start > 100000) {
		hw->irq_window_start = now;
		hw->irq_window_count = 0;
	}
	if (++hw->irq_window_count > IRQ_STORM_LIMIT)
		atomic_set(&hw->irq_storm, 1);

	release_sem_etc(hw->irq_sem, 1, B_DO_NOT_RESCHEDULE);
	return B_INVOKE_SCHEDULER;
}
