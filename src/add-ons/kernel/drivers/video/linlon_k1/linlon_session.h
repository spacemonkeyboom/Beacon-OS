/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Copyright 2026, The Beacon Project.
 * Decode session ported from the Linux mvx driver (if/mvx_session.c,
 * if/mvx_firmware_v2.c, dev/mvx_scheduler.c):
 *   (C) COPYRIGHT 2021-2021 Arm Technology (China) Co., Ltd.
 *   SPDX-License-Identifier: GPL-2.0-only
 * See THIRD_PARTY.md.
 */
#ifndef LINLON_SESSION_H
#define LINLON_SESSION_H


#include <condition_variable.h>
#include <lock.h>

#include "linlon_fw.h"
#include "linlon_hw.h"
#include "linlon_ioctl.h"
#include "linlon_pool.h"


#define LINLON_INPUT_SLOTS		8
#define LINLON_MAX_FRAMES		32
#define LINLON_MAX_RPC			256
#define LINLON_PTS_SLOTS		64


struct linlon_frame {
	linlon_dma_buffer	buffer;
	bool				at_fw;
	bool				ready;
	uint32				width;		// visible size from the firmware
	uint32				height;
	uint32				flags;		// MVE_BUFFER_FRAME_FLAG_*
	uint64				tag;
	uint32				sequence;
};

struct linlon_input {
	linlon_dma_buffer	buffer;
	bool				at_fw;
	uint32				filled;
};

struct linlon_rpc_mem {
	linlon_va		va;
	linlon_pages*	pages;
};

struct linlon_pts {
	uint64	tag;
	int64	pts;
	bool	used;
};


struct linlon_session {
	mutex				lock;
	ConditionVariable	cond;		// notified after every message batch
	linlon_hw*			hw;
	thread_id			worker;
	volatile bool		quit;
	bool				trace;

	// firmware and memory
	void*				fw_data;
	linlon_fw_bin		bin;
	linlon_pool			pool;
	linlon_mmu			mmu;
	bool				mmu_ready;
	linlon_fw_image		image;
	bool				image_ready;
	linlon_page			comm[7];	// msg host/mve, buf in host/mve,
									// buf out host/mve, rpc
	bool				comm_ready[7];
	volatile struct mve_comm_area_host*	msg_host;
	volatile struct mve_comm_area_mve*	msg_mve;
	volatile struct mve_comm_area_host*	buf_in_host;
	volatile struct mve_comm_area_mve*	buf_in_mve;
	volatile struct mve_comm_area_host*	buf_out_host;
	volatile struct mve_comm_area_mve*	buf_out_mve;
	volatile struct mve_rpc_communication_area*	rpc;
	linlon_rpc_mem		rpc_mem[LINLON_MAX_RPC];
	uint32				rpc_count;
	uint32				protected_used_pages;
	uint32				framebuf_used_pages;

	// scheduler (single session on LSID 0)
	uint32				lsid;
	bool				lsid_mapped;
	linlon_pcb			pcb;
	bool				switched_in;
	uint32				idle_count;
	bool				terminate_failed;

	// firmware protocol state
	int32				msg_pending;
	bool				fw_running;		// last STATE_CHANGE said running
	status_t			error;
	uint32				fw_error_code;
	char				fw_message[128];

	// stream
	linlon_stream_open	params;
	uint32				phase;
	linlon_input		inputs[LINLON_INPUT_SLOTS];
	uint32				slot_size;
	linlon_frame		frames[LINLON_MAX_FRAMES];
	uint32				frame_count;
	uint32				frame_size;		// bytes per frame buffer
	uint32				alloc_width;
	uint32				alloc_height;
	uint32				stride;
	uint32				buffers_min;
	uint32				bitdepth;
	uint32				chroma_format;
	uint32				interlaced;
	bool				have_alloc;
	bool				have_seq;
	bool				out_flushing;
	bool				in_flushing;
	bool				seq_changed;
	bool				eos_queued;
	bool				eos_reached;
	bool				seeking;		// FLUSH running: keep returns
	uint32				ready_fifo[LINLON_MAX_FRAMES];
	uint32				ready_head;
	uint32				ready_count;
	uint32				next_sequence;
	uint64				feed_tag;
	linlon_pts			pts[LINLON_PTS_SLOTS];
	uint32				display_width;
	uint32				display_height;

	uint8				row_scratch[4096];	// I420 chroma split

	// statistics
	linlon_stream_info	stats;
	int32				irq_count_start;
	bigtime_t			open_time;
};


status_t	linlon_session_open(linlon_session** _session, linlon_hw* hw,
				const linlon_stream_open* params);
void		linlon_session_close(linlon_session* session);

// all of these take session->lock themselves
status_t	linlon_session_feed(linlon_session* session,
				linlon_stream_feed* feed);
status_t	linlon_session_decode(linlon_session* session,
				linlon_stream_decode* decode);
status_t	linlon_session_get_frame(linlon_session* session,
				linlon_stream_frame* frame);
status_t	linlon_session_get_frame_planes(linlon_session* session,
				linlon_stream_frame_planes* planes);
status_t	linlon_session_flush(linlon_session* session);
void		linlon_session_info(linlon_session* session,
				linlon_stream_info* info);


#endif	// LINLON_SESSION_H
