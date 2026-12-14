/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, The Beacon Project.
 *
 * saturn_overlay developer interface: raw Saturn HDMI DPU register access
 * for bring-up (VIDEO_OVERLAY_DRIVER_PRIVATE on /dev/misc/video_overlay or
 * /dev/misc/video_overlay_capture). Reads are always allowed. Writes only
 * when ~/config/settings/kernel/drivers/saturn_overlay has
 * "debug_writes true"; they go straight to the (shadow) registers, so set
 * CFG_READY (0x56c = 1) yourself to commit. Offsets are from 0xc0440000.
 * Unlike /dev/misc/mem (writes hang on RISC-V), this maps the block
 * read/write in the kernel.
 */
#ifndef _SATURN_OVERLAY_DEBUG_H
#define _SATURN_OVERLAY_DEBUG_H


#include <SupportDefs.h>


#define SATURN_OVERLAY_REGS_MAGIC	0x53524547	// 'SREG'
#define SATURN_OVERLAY_REGS_MAX		64

enum {
	SATURN_OVERLAY_REGS_READ	= 0,
	SATURN_OVERLAY_REGS_WRITE	= 1,
};

struct saturn_overlay_regs {
	uint32	magic;					// SATURN_OVERLAY_REGS_MAGIC
	uint32	op;						// SATURN_OVERLAY_REGS_*
	uint32	offset;					// multiple of 4, below 0x2a000
	uint32	count;					// 1..SATURN_OVERLAY_REGS_MAX words
	uint32	values[SATURN_OVERLAY_REGS_MAX];
};


#endif	// _SATURN_OVERLAY_DEBUG_H
