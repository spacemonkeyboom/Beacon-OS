/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Copyright 2026, The Beacon Project.
 * Ported from the Linux mvx driver:
 *   if/mvx_session.c   (fw_initial_setup(), queue_buffer(), handle_fw_message(),
 *                       mvx_session_irq(), streamoff, switch in/out, idle)
 *   if/mvx_firmware_v2.c (put_message_v2(), get_message_v2(), get_buffer(),
 *                       put_buffer_frame(), put_buffer_bitstream(),
 *                       handle_rpc_v2(), rpc_mem_alloc/resize/free(),
 *                       map_protocol_v2())
 *   if/mvx_firmware.c  (mvx_fw_factory())
 *   dev/mvx_scheduler.c (switch in, send irq, flush mmu, terminate)
 *   (C) COPYRIGHT 2021-2021 Arm Technology (China) Co., Ltd.
 *   SPDX-License-Identifier: GPL-2.0-only
 * See THIRD_PARTY.md.
 *
 * What differs from Linux: no V4L2 (the streaming ioctls of
 * linlon_ioctl.h drive the session directly), one session on LSID 0 at a
 * time (no multi-session scheduler), no DVFS/DDR QoS, no secure firmware,
 * no AFBC/encoder paths, no debugfs/logging framework. All firmware
 * memory (tables, text, BSS, queues, RPC) is non-cacheable; frame buffers
 * are cached with explicit maintenance (or NC with LINLON_OPEN_NC_FRAMES).
 * Waits are bounded and a hung LSID is terminated, or the cores reset, at
 * close.
 */


#include "linlon_session.h"

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <sys/stat.h>

#include <KernelExport.h>
#include <kernel.h>
#include <syscalls.h>
#include <util/AutoLock.h>

#include "mve_protocol_def.h"


#define INFO(x...)		dprintf("linlon_k1: " x)
#define TRACE(s, x...)	do { if ((s)->trace) dprintf("linlon_k1: " x); } \
							while (0)

#define FIRMWARE_DIR		"/boot/system/data/firmware/linlon-v52_v76-80-2"
#define FIRMWARE_MAX_SIZE	(2 * 1024 * 1024)

// host_handle values; the firmware hands them back untouched
#define HANDLE_EOS			0xe05ull
#define HANDLE_INPUT		0x10000ull
#define HANDLE_FRAME		0x20000ull
#define HANDLE_INDEX_MASK	0xffffull

#define FW_START_TIMEOUT	2000000
#define FW_FLUSH_TIMEOUT	2000000
#define FW_CLOSE_TIMEOUT	1000000

enum {
	COMM_MSG_HOST = 0,
	COMM_MSG_MVE,
	COMM_BUF_IN_HOST,
	COMM_BUF_IN_MVE,
	COMM_BUF_OUT_HOST,
	COMM_BUF_OUT_MVE,
	COMM_RPC,
	COMM_COUNT
};


static status_t
to_status(int error)
{
	switch (error) {
		case LINLON_OK:		return B_OK;
		case LINLON_ENOMEM:	return B_NO_MEMORY;
		case LINLON_EAGAIN:	return B_BUSY;
		case LINLON_EFAULT:	return B_BAD_ADDRESS;
		default:			return B_BAD_VALUE;
	}
}


static void
fail(linlon_session* s, status_t error, const char* why)
{
	if (s->error == B_OK) {
		s->error = error;
		INFO("stream failed: %s (%s)\n", why, strerror(error));
	}
	s->cond.NotifyAll();
}


template<typename Condition>
static status_t
wait_until(linlon_session* s, Condition condition, bigtime_t timeout)
{
	bigtime_t deadline = system_time() + timeout;
	while (!condition()) {
		if (s->error != B_OK)
			return s->error;
		bigtime_t now = system_time();
		if (now >= deadline)
			return B_TIMED_OUT;
		s->cond.Wait(&s->lock, B_RELATIVE_TIMEOUT, deadline - now);
	}
	return B_OK;
}


//	#pragma mark - scheduler (mvx_scheduler.c, one session)


static void
send_irq(linlon_session* s)
{
	if (s->lsid_mapped)
		linlon_lsid_write(s->hw, s->lsid, LSID_IRQHOST, 1);
	else
		s->pcb.irqhost = 1;
}


static status_t
switch_in(linlon_session* s)
{
	s->idle_count = 0;
	if (s->switched_in)
		return B_OK;
	if (!s->lsid_mapped)
		return B_NO_INIT;
	status_t status = linlon_lsid_jobqueue_add(s->hw, s->lsid, s->hw->ncores);
	if (status != B_OK) {
		fail(s, status, "job queue full");
		return status;
	}
	s->switched_in = true;
	s->stats.switch_ins++;
	return B_OK;
}


static void
flush_mmu(linlon_session* s)
{
	if (s->lsid_mapped)
		linlon_lsid_write(s->hw, s->lsid, LSID_FLUSH_ALL, 0);
}


//	#pragma mark - messages to the firmware (put_message_v2())


static status_t
fw_send(linlon_session* s, uint32 code, const void* data, size_t size,
	bool countPending)
{
	if (s->error != B_OK)
		return s->error;
	int ret = linlon_fw_write_message(s->msg_host, s->msg_mve, code, data,
		size);
	if (ret != LINLON_OK) {
		fail(s, to_status(ret), "message queue full");
		return s->error;
	}
	if (countPending)
		s->msg_pending++;
	TRACE(s, "-> %" B_PRIu32 " (%zu bytes)%s\n", code, size,
		countPending ? " pending" : "");
	send_irq(s);
	return switch_in(s);
}


static status_t
fw_option(linlon_session* s, uint32 index, uint32 arg)
{
	// struct mve_request_set_option with the 32-bit `arg` member only
	uint32 option[2] = { index, arg };
	return fw_send(s, MVE_REQUEST_CODE_SET_OPTION, option, sizeof(option),
		true);
}


static status_t
fw_job(linlon_session* s)
{
	mve_request_job job;
	job.cores = (uint16_t)s->hw->ncores;
	job.frames = 1;
	job.flags = 0;
	return fw_send(s, MVE_REQUEST_CODE_JOB, &job, sizeof(job), false);
}


static status_t
fw_flush(linlon_session* s, bool output)
{
	status_t status = fw_send(s, output ? MVE_REQUEST_CODE_OUTPUT_FLUSH
		: MVE_REQUEST_CODE_INPUT_FLUSH, NULL, 0, true);
	if (status == B_OK) {
		if (output)
			s->out_flushing = true;
		else
			s->in_flushing = true;
	}
	return status;
}


static status_t
fw_state(linlon_session* s, bool running)
{
	return fw_send(s, running ? MVE_REQUEST_CODE_GO : MVE_REQUEST_CODE_STOP,
		NULL, 0, true);
}


static status_t
queue_input(linlon_session* s, uint32 index, uint32 flags, uint64 tag)
{
	linlon_input& input = s->inputs[index];
	mve_buffer_bitstream b;
	memset(&b, 0, sizeof(b));
	b.host_handle = HANDLE_INPUT | index;
	b.user_data_tag = tag;
	b.bitstream_flags = flags;
	b.bitstream_alloc_bytes = s->slot_size;
	b.bitstream_offset = 0;
	b.bitstream_filled_len = input.filled;
	b.bitstream_buf_addr = input.buffer.pages->va;
	int ret = linlon_fw_write_message(s->buf_in_host, s->buf_in_mve,
		MVE_BUFFER_CODE_BITSTREAM, &b, sizeof(b));
	if (ret != LINLON_OK) {
		fail(s, to_status(ret), "input buffer queue full");
		return s->error;
	}
	input.at_fw = true;
	TRACE(s, "-> input %" B_PRIu32 ": %" B_PRIu32 " bytes, flags %#" B_PRIx32
		", tag %" B_PRIu64 "\n", index, input.filled, flags, tag);
	send_irq(s);
	return switch_in(s);
}


static status_t
queue_eos(linlon_session* s)
{
	// put_message_v2() MVX_FW_CODE_EOS, decoder side
	mve_buffer_bitstream b;
	memset(&b, 0, sizeof(b));
	b.host_handle = HANDLE_EOS;
	b.bitstream_buf_addr = MVE_MEM_REGION_PROTECTED_ADDR_BEGIN;
	b.bitstream_flags = MVE_BUFFER_BITSTREAM_FLAG_EOS;
	int ret = linlon_fw_write_message(s->buf_in_host, s->buf_in_mve,
		MVE_BUFFER_CODE_BITSTREAM, &b, sizeof(b));
	if (ret != LINLON_OK) {
		fail(s, to_status(ret), "input buffer queue full");
		return s->error;
	}
	send_irq(s);
	return switch_in(s);
}


static status_t
queue_frame(linlon_session* s, uint32 index)
{
	linlon_frame& frame = s->frames[index];
	// no cache write-back here: the CPU only reads frame buffers (they
	// were flushed when allocated); copy_frame() drops stale lines before
	// it reads

	mve_buffer_frame f;
	memset(&f, 0, sizeof(f));
	f.host_handle = HANDLE_FRAME | index;
	f.format = MVE_FORMAT_YUV420_NV12;
	linlon_va va = frame.buffer.pages->va;
	f.data.planar.plane_top[0] = va;
	f.data.planar.plane_top[1] = va + s->stride * s->alloc_height;
	f.data.planar.stride[0] = (int32_t)s->stride;
	f.data.planar.stride[1] = (int32_t)s->stride;
	f.data.planar.max_frame_width = (uint16_t)s->alloc_width;
	f.data.planar.max_frame_height = (uint16_t)s->alloc_height;
	int ret = linlon_fw_write_message(s->buf_out_host, s->buf_out_mve,
		MVE_BUFFER_CODE_FRAME, &f, sizeof(f));
	if (ret != LINLON_OK) {
		fail(s, to_status(ret), "output buffer queue full");
		return s->error;
	}
	frame.at_fw = true;
	frame.ready = false;
	send_irq(s);
	return switch_in(s);
}


static bool
can_requeue(linlon_session* s)
{
	return s->error == B_OK && s->frame_count > 0 && !s->seeking
		&& !s->out_flushing && !s->seq_changed && !s->eos_reached;
}


static void
requeue_idle_frames(linlon_session* s)
{
	for (uint32 i = 0; i < s->frame_count && can_requeue(s); i++) {
		if (!s->frames[i].at_fw && !s->frames[i].ready)
			queue_frame(s, i);
	}
}


//	#pragma mark - memory


//!	mvx_buffer.c map_plane(): from the region start, 1 MiB steps past
//!	ranges that are taken.
static status_t
map_in_region(linlon_session* s, linlon_fw_region region, linlon_pages* pages)
{
	linlon_va begin, end;
	linlon_fw_get_region(region, &begin, &end);
	for (uint64 va = begin; va + pages->capacity * LINLON_PAGE_SIZE <= end;
			va += 1024 * 1024) {
		int ret = linlon_pages_map(&s->mmu, (linlon_va)va, pages,
			LINLON_ATTR_SHARED_RW, LINLON_ACCESS_READ_WRITE);
		if (ret == LINLON_OK)
			return B_OK;
		if (ret != LINLON_EAGAIN)
			return to_status(ret);
	}
	return B_NO_MEMORY;
}


static status_t
allocate_frames(linlon_session* s)
{
	uint32 width = s->alloc_width;
	uint32 height = s->alloc_height;
	if (width == 0 || height == 0)
		return B_BAD_VALUE;
	s->stride = (width + 15) & ~15u;
	s->frame_size = s->stride * height + s->stride * ((height + 1) / 2);
	uint32 count = s->buffers_min + s->params.queue_frames + 1;
	if (count > LINLON_MAX_FRAMES)
		count = LINLON_MAX_FRAMES;
	bool cached = (s->params.flags & LINLON_OPEN_NC_FRAMES) == 0;
	for (uint32 i = 0; i < count; i++) {
		linlon_frame& frame = s->frames[i];
		status_t status = linlon_dma_buffer_alloc(&frame.buffer,
			"linlon_k1 frame", s->frame_size, cached);
		if (status == B_OK)
			status = map_in_region(s, LINLON_REGION_FRAMEBUF, frame.buffer.pages);
		if (status != B_OK) {
			linlon_dma_buffer_free(&frame.buffer);
			fail(s, status, "cannot allocate frame buffers");
			return status;
		}
		s->frame_count = i + 1;
	}
	INFO("%" B_PRIu32 " frame buffers %" B_PRIu32 "x%" B_PRIu32 " (stride %"
		B_PRIu32 ", %" B_PRIu32 " bytes, %s; firmware wants %" B_PRIu32 ")\n",
		count, width, height, s->stride, s->frame_size,
		s->frames[0].buffer.cached ? "cached" : "non-cacheable",
		s->buffers_min);
	return B_OK;
}


//!	After a sequence header and its output flush: set up (or hand back)
//!	the frame buffers.
static void
maybe_setup_frames(linlon_session* s)
{
	if (s->error != B_OK || s->seeking || s->out_flushing || !s->have_seq
		|| !s->have_alloc || s->seq_changed) {
		return;
	}
	if (s->frame_count == 0) {
		if (allocate_frames(s) != B_OK)
			return;
		s->phase = LINLON_PHASE_READY;
	}
	requeue_idle_frames(s);
}


//	#pragma mark - firmware memory requests (handle_rpc_v2())


static linlon_rpc_mem*
find_rpc(linlon_session* s, uint32 va)
{
	for (uint32 i = 0; i < s->rpc_count; i++) {
		if (s->rpc_mem[i].va == va)
			return &s->rpc_mem[i];
	}
	return NULL;
}


static uint32
rpc_mem_alloc(linlon_session* s, uint32 size, uint32 maxSize, uint8 region,
	uint8 log2Alignment)
{
	linlon_fw_region fwRegion;
	uint32* used;
	if (region == MVE_MEM_REGION_PROTECTED) {
		fwRegion = LINLON_REGION_PROTECTED;
		used = &s->protected_used_pages;
	} else if (region == MVE_MEM_REGION_OUTBUF) {
		fwRegion = LINLON_REGION_FRAMEBUF;
		used = &s->framebuf_used_pages;
	} else {
		INFO("rpc alloc: unknown region %u\n", region);
		return 0;
	}
	if (s->rpc_count >= LINLON_MAX_RPC) {
		INFO("rpc alloc: too many allocations\n");
		return 0;
	}
	linlon_va begin, end;
	linlon_fw_get_region(fwRegion, &begin, &end);

	size_t npages = (size + LINLON_PAGE_SIZE - 1) / LINLON_PAGE_SIZE;
	size_t maxPages = ((size_t)maxSize + LINLON_PAGE_SIZE - 1)
		/ LINLON_PAGE_SIZE;
	linlon_pages* pages = linlon_pages_alloc(&s->pool.ops, npages, maxPages);
	if (pages == NULL) {
		INFO("rpc alloc: out of memory (%" B_PRIu32 " bytes)\n", size);
		return 0;
	}

	uint32 shift = log2Alignment <= LINLON_PAGE_SHIFT ? LINLON_PAGE_SHIFT
		: log2Alignment;
	if (shift > 28)
		shift = 28;
	uint64 alignment = 1ull << shift;
	uint64 va = begin + ((uint64)*used << LINLON_PAGE_SHIFT);
	int ret = LINLON_EINVAL;
	while (va < end) {
		va = (va + alignment - 1) & ~(alignment - 1);
		if (va + pages->capacity * LINLON_PAGE_SIZE > end)
			break;
		ret = linlon_pages_map(&s->mmu, (linlon_va)va, pages,
			LINLON_ATTR_SHARED_RW, LINLON_ACCESS_READ_WRITE);
		if (ret == LINLON_OK) {
			uint64 next = va + pages->capacity * LINLON_PAGE_SIZE;
			*used = (uint32)((next - begin) >> LINLON_PAGE_SHIFT);
			break;
		}
		va += alignment;
	}
	if (ret != LINLON_OK) {
		INFO("rpc alloc: no VA for %zu pages in region %u\n",
			pages->capacity, region);
		linlon_pages_free(pages);
		return 0;
	}
	s->rpc_mem[s->rpc_count].va = (linlon_va)va;
	s->rpc_mem[s->rpc_count].pages = pages;
	s->rpc_count++;
	TRACE(s, "rpc alloc %" B_PRIu32 " (max %" B_PRIu32 ") region %u -> %#"
		B_PRIx64 "\n", size, maxSize, region, va);
	return (uint32)va;
}


static uint32
rpc_mem_resize(linlon_session* s, uint32 va, uint32 newSize)
{
	linlon_rpc_mem* mem = find_rpc(s, va);
	uint32 result = 0;
	if (mem != NULL) {
		size_t npages = ((size_t)newSize + LINLON_PAGE_SIZE - 1)
			/ LINLON_PAGE_SIZE;
		int ret = linlon_pages_resize(mem->pages, npages);
		if (ret == LINLON_OK)
			result = mem->va;
		else
			INFO("rpc resize %#" B_PRIx32 " to %" B_PRIu32 " failed\n", va,
				newSize);
	} else
		INFO("rpc resize: unknown address %#" B_PRIx32 "\n", va);
	flush_mmu(s);
	return result;
}


static void
rpc_mem_free(linlon_session* s, uint32 va)
{
	linlon_rpc_mem* mem = find_rpc(s, va);
	if (mem == NULL) {
		INFO("rpc free: unknown address %#" B_PRIx32 "\n", va);
	} else {
		uint32 capacity = (uint32)mem->pages->capacity;
		if (va >= MVE_MEM_REGION_PROTECTED_ADDR_BEGIN
			&& va < MVE_MEM_REGION_PROTECTED_ADDR_END) {
			s->protected_used_pages = s->protected_used_pages > capacity
				? s->protected_used_pages - capacity : 0;
		} else if (va >= MVE_MEM_REGION_FRAMEBUF_ADDR_BEGIN) {
			s->framebuf_used_pages = s->framebuf_used_pages > capacity
				? s->framebuf_used_pages - capacity : 0;
		}
		linlon_pages_free(mem->pages);
		*mem = s->rpc_mem[--s->rpc_count];
	}
	flush_mmu(s);
}


static void
handle_rpc(linlon_session* s)
{
	volatile mve_rpc_communication_area* rpc = s->rpc;
	if (rpc->state != MVE_RPC_STATE_PARAM)
		return;
	__asm__ __volatile__("fence r, r" ::: "memory");
	s->stats.rpc_calls++;
	volatile union mve_rpc_params* p = &rpc->params;
	switch (rpc->call_id) {
		case MVE_RPC_FUNCTION_DEBUG_PRINTF:
		{
			if (s->trace) {
				char text[128];
				size_t i;
				for (i = 0; i < sizeof(text) - 1; i++) {
					text[i] = p->debug_print.string[i];
					if (text[i] == '\0')
						break;
				}
				text[i] = '\0';
				while (i > 0 && (text[i - 1] == '\n' || text[i - 1] == '\r'))
					text[--i] = '\0';
				INFO("fw: %s\n", text);
			}
			rpc->size = 0;
			break;
		}
		case MVE_RPC_FUNCTION_MEM_ALLOC:
		{
			uint32 va = rpc_mem_alloc(s, p->mem_alloc.size,
				p->mem_alloc.max_size, p->mem_alloc.region,
				p->mem_alloc.log2_alignment);
			rpc->size = sizeof(uint32);
			p->data[0] = va;
			break;
		}
		case MVE_RPC_FUNCTION_MEM_RESIZE:
		{
			uint32 va = rpc_mem_resize(s, p->mem_resize.ve_pointer,
				p->mem_resize.new_size);
			rpc->size = sizeof(uint32);
			p->data[0] = va;
			break;
		}
		case MVE_RPC_FUNCTION_MEM_FREE:
			rpc_mem_free(s, p->mem_free.ve_pointer);
			rpc->size = 0;
			break;
		default:
			INFO("rpc: unknown call %" B_PRIu32 "\n", (uint32)rpc->call_id);
			break;
	}
	// the whole answer before the state change
	__asm__ __volatile__("fence w, w" ::: "memory");
	rpc->state = MVE_RPC_STATE_RETURN;
	send_irq(s);
}


//	#pragma mark - messages from the firmware


static void
take_frame(linlon_session* s, const mve_buffer_frame& f)
{
	if (f.host_handle == HANDLE_EOS)
		return;
	uint32 index = (uint32)(f.host_handle & HANDLE_INDEX_MASK);
	if ((f.host_handle & ~HANDLE_INDEX_MASK) != HANDLE_FRAME
		|| index >= s->frame_count) {
		INFO("output: unknown handle %#" B_PRIx64 "\n",
			(uint64)f.host_handle);
		return;
	}
	linlon_frame& frame = s->frames[index];
	frame.at_fw = false;
	uint32 flags = f.frame_flags;
	bool present = (flags & (MVE_BUFFER_FRAME_FLAG_TOP_PRESENT
		| MVE_BUFFER_FRAME_FLAG_BOT_PRESENT)) != 0;
	TRACE(s, "<- frame %" B_PRIu32 ": %ux%u flags %#" B_PRIx32 " tag %"
		B_PRIu64 "\n", index, f.visible_frame_width, f.visible_frame_height,
		flags, (uint64)f.user_data_tag);

	if ((flags & MVE_BUFFER_FRAME_FLAG_EOS) != 0)
		s->eos_reached = true;
	if ((flags & MVE_BUFFER_FRAME_FLAG_REJECTED) != 0) {
		INFO("frame buffer %" B_PRIu32 " rejected by the firmware\n", index);
		s->seq_changed = true;
	}

	if (present && f.visible_frame_width != 0 && f.visible_frame_height != 0
		&& (flags & (MVE_BUFFER_FRAME_FLAG_DECODE_ONLY
			| MVE_BUFFER_FRAME_FLAG_REJECTED)) == 0
		&& !s->seeking && s->ready_count < LINLON_MAX_FRAMES) {
		frame.ready = true;
		frame.width = f.visible_frame_width;
		frame.height = f.visible_frame_height;
		if (frame.width > s->alloc_width)
			frame.width = s->alloc_width;
		if (frame.height > s->alloc_height)
			frame.height = s->alloc_height;
		frame.flags = flags;
		frame.tag = f.user_data_tag;
		frame.sequence = s->next_sequence++;
		s->ready_fifo[(s->ready_head + s->ready_count) % LINLON_MAX_FRAMES]
			= index;
		s->ready_count++;
		s->stats.frames_decoded++;
		if ((flags & MVE_BUFFER_FRAME_FLAG_CORRUPT) != 0)
			s->stats.frame_errors++;
		s->display_width = frame.width;
		s->display_height = frame.height;
		if (s->stats.first_frame_usecs == 0)
			s->stats.first_frame_usecs = system_time() - s->open_time;
		return;
	}
	if (can_requeue(s))
		queue_frame(s, index);
}


static void
take_input(linlon_session* s, const mve_buffer_bitstream& b)
{
	if (b.host_handle == HANDLE_EOS)
		return;
	uint32 index = (uint32)(b.host_handle & HANDLE_INDEX_MASK);
	if ((b.host_handle & ~HANDLE_INDEX_MASK) != HANDLE_INPUT
		|| index >= LINLON_INPUT_SLOTS) {
		INFO("input: unknown handle %#" B_PRIx64 "\n", (uint64)b.host_handle);
		return;
	}
	s->inputs[index].at_fw = false;
	s->stats.bytes_consumed += s->inputs[index].filled;
	TRACE(s, "<- input %" B_PRIu32 "\n", index);
}


static void
take_buffer(linlon_session* s, bool output)
{
	union {
		mve_buffer_frame		frame;
		mve_buffer_bitstream	bitstream;
		uint8					raw[512];
	} u;
	uint32 code;
	size_t size = sizeof(u);
	int ret = output
		? linlon_fw_read_message(s->buf_out_host, s->buf_out_mve, &code, &u,
			&size)
		: linlon_fw_read_message(s->buf_in_host, s->buf_in_mve, &code, &u,
			&size);
	if (ret < 0) {
		fail(s, B_BAD_DATA, "buffer queue broken");
		return;
	}
	if (ret == 0)
		return;
	if (code == MVE_BUFFER_CODE_FRAME && size >= sizeof(mve_buffer_frame))
		take_frame(s, u.frame);
	else if (code == MVE_BUFFER_CODE_BITSTREAM
		&& size >= sizeof(mve_buffer_bitstream))
		take_input(s, u.bitstream);
	// MVE_BUFFER_CODE_PARAM / _GENERAL: not used by the decoder path here
}


static void
copy_text(char* dst, size_t dstSize, const char* src, size_t srcSize)
{
	size_t n = srcSize < dstSize - 1 ? srcSize : dstSize - 1;
	size_t i;
	for (i = 0; i < n && src[i] != '\0'; i++)
		dst[i] = src[i];
	dst[i] = '\0';
}


static void
handle_message(linlon_session* s, uint32 code, const void* data, size_t size)
{
	s->stats.messages++;
	TRACE(s, "<- %" B_PRIu32 " (%zu bytes)\n", code, size);
	switch (code) {
		case MVE_RESPONSE_CODE_SWITCHED_IN:
			break;
		case MVE_RESPONSE_CODE_SWITCHED_OUT:
			s->switched_in = false;
			if ((s->fw_running && s->idle_count < 2) || s->msg_pending > 0)
				switch_in(s);
			break;
		case MVE_RESPONSE_CODE_SET_OPTION_CONFIRM:
			s->msg_pending--;
			break;
		case MVE_RESPONSE_CODE_SET_OPTION_FAIL:
		{
			const mve_response_set_option_fail* m
				= (const mve_response_set_option_fail*)data;
			s->msg_pending--;
			if (size >= sizeof(uint32)) {
				INFO("option %" B_PRIu32 " refused: %.*s\n", m->index,
					(int)sizeof(m->message), m->message);
			}
			break;
		}
		case MVE_RESPONSE_CODE_JOB_DEQUEUED:
			fw_job(s);
			break;
		case MVE_RESPONSE_CODE_INPUT:
			take_buffer(s, false);
			break;
		case MVE_RESPONSE_CODE_OUTPUT:
			take_buffer(s, true);
			break;
		case MVE_RESPONSE_CODE_INPUT_FLUSHED:
			s->msg_pending--;
			s->in_flushing = false;
			break;
		case MVE_RESPONSE_CODE_OUTPUT_FLUSHED:
			s->msg_pending--;
			s->out_flushing = false;
			maybe_setup_frames(s);
			break;
		case MVE_RESPONSE_CODE_PONG:
			break;
		case MVE_RESPONSE_CODE_ERROR:
		{
			const mve_response_error* m = (const mve_response_error*)data;
			if (size >= sizeof(uint32)) {
				s->fw_error_code = m->error_code;
				copy_text(s->fw_message, sizeof(s->fw_message), m->message,
					size - sizeof(uint32));
			}
			INFO("firmware error %" B_PRIu32 ": %s\n", s->fw_error_code,
				s->fw_message);
			fail(s, B_ERROR, "firmware error");
			break;
		}
		case MVE_RESPONSE_CODE_STATE_CHANGE:
		{
			const mve_response_state_change* m
				= (const mve_response_state_change*)data;
			s->msg_pending--;
			s->fw_running = size >= sizeof(*m)
				&& m->new_state == MVE_STATE_RUNNING;
			break;
		}
		case MVE_RESPONSE_CODE_DUMP:
		case MVE_RESPONSE_CODE_DEBUG:
			s->msg_pending--;
			break;
		case MVE_RESPONSE_CODE_IDLE:
		{
			s->stats.idles++;
			s->idle_count++;
			if (s->idle_count == 2) {
				// fw_switch_out() keeps the idle count across switch_in()
				uint32 idleCount = s->idle_count;
				fw_send(s, MVE_REQUEST_CODE_SWITCH, NULL, 0, false);
				s->idle_count = idleCount;
			}
			// protocol 3.1 and later want an acknowledgement
			const linlon_fw_header* h = s->bin.header;
			if ((h->protocol_major == 3 && h->protocol_minor >= 1)
				|| (h->protocol_major == 2 && h->protocol_minor >= 4)) {
				if (linlon_fw_write_message(s->msg_host, s->msg_mve,
						MVE_REQUEST_CODE_IDLE_ACK, NULL, 0) == LINLON_OK) {
					send_irq(s);
				} else
					fail(s, B_BUSY, "message queue full (idle ack)");
			}
			break;
		}
		case MVE_RESPONSE_CODE_FRAME_ALLOC_PARAM:
		{
			const mve_response_frame_alloc_parameters* m
				= (const mve_response_frame_alloc_parameters*)data;
			uint32 width = m->planar_alloc_frame_width;
			uint32 height = m->planar_alloc_frame_height;
			INFO("alloc param %" B_PRIu32 "x%" B_PRIu32 "\n", width, height);
			if (width > s->params.max_width || height > s->params.max_height) {
				fail(s, B_NOT_SUPPORTED, "stream larger than max size");
				break;
			}
			if (s->frame_count > 0) {
				if (width > s->alloc_width || height > s->alloc_height)
					s->seq_changed = true;
			} else {
				s->alloc_width = width;
				s->alloc_height = height;
			}
			s->have_alloc = true;
			break;
		}
		case MVE_RESPONSE_CODE_SEQUENCE_PARAMETERS:
		{
			const mve_response_sequence_parameters* m
				= (const mve_response_sequence_parameters*)data;
			s->buffers_min = m->num_buffers_planar;
			s->bitdepth = m->bitdepth_luma;
			s->chroma_format = m->chroma_format;
			s->interlaced = m->interlace;
			INFO("sequence: %u planar buffers, %u-bit, chroma %u, %s\n",
				m->num_buffers_planar, m->bitdepth_luma, m->chroma_format,
				m->interlace ? "interlaced" : "progressive");
			if (m->bitdepth_luma > 8 || m->bitdepth_chroma > 8
				|| m->chroma_format != MVE_CHROMA_FORMAT_420
				|| m->interlace) {
				// NV12 8-bit frames only, like the wave511 path
				fail(s, B_NOT_SUPPORTED, "not 8-bit progressive 4:2:0");
				break;
			}
			if (s->frame_count > 0
				&& s->buffers_min + 1 > s->frame_count) {
				s->seq_changed = true;
			}
			s->have_seq = true;
			if (s->frame_count == 0)
				s->phase = LINLON_PHASE_SEQ;
			// handle_fw_message(): flush the output port, then (re)queue
			fw_flush(s, true);
			break;
		}
		case MVE_RESPONSE_CODE_EVENT:
		{
			const mve_response_event* m = (const mve_response_event*)data;
			if (size < sizeof(uint32))
				break;
			if (m->event_code == MVE_EVENT_ERROR_STREAM_CORRUPT) {
				s->stats.frame_errors++;
				copy_text(s->fw_message, sizeof(s->fw_message),
					m->event_data.message, size - sizeof(uint32));
				TRACE(s, "stream corrupt: %s\n", s->fw_message);
			} else if (m->event_code == MVE_EVENT_ERROR_STREAM_NOT_SUPPORTED) {
				copy_text(s->fw_message, sizeof(s->fw_message),
					m->event_data.message, size - sizeof(uint32));
				INFO("stream not supported: %s\n", s->fw_message);
				fail(s, B_NOT_SUPPORTED, "stream not supported");
			}
			break;
		}
		default:
			// REF_FRAME_UNUSED, BUFFER_CODE_PARAM and others: no action
			break;
	}
}


//!	mvx_session_irq(): RPC first, then every message.
static void
process(linlon_session* s)
{
	if (s->rpc == NULL)
		return;
	handle_rpc(s);
	for (int guard = 0; guard < 4096 && s->error == B_OK; guard++) {
		uint64 buffer[64];
		uint32 code;
		size_t size = sizeof(buffer);
		int ret = linlon_fw_read_message(s->msg_host, s->msg_mve, &code,
			buffer, &size);
		if (ret < 0) {
			fail(s, B_BAD_DATA, "message queue broken");
			break;
		}
		if (ret == 0)
			break;
		handle_message(s, code, buffer, size);
	}
}


static status_t
worker_thread(void* data)
{
	linlon_session* s = (linlon_session*)data;
	linlon_hw* hw = s->hw;
	while (!s->quit) {
		bigtime_t timeout = hw->irq_installed ? 20000 : 2000;
		status_t status = acquire_sem_etc(hw->irq_sem, 1, B_RELATIVE_TIMEOUT,
			timeout);
		if (s->quit)
			break;
		if (hw->irq_storm && hw->irq_installed) {
			remove_io_interrupt_handler(LINLON_INTERRUPT, linlon_interrupt, hw);
			hw->irq_installed = false;
			INFO("interrupt storm on PLIC %d: handler removed, polling\n",
				LINLON_INTERRUPT);
		}
		MutexLocker locker(s->lock);
		if (status == B_TIMED_OUT)
			s->stats.polls++;
		process(s);
		s->cond.NotifyAll();
	}
	return B_OK;
}


//	#pragma mark - open / close


static const char*
firmware_name(uint32 codec)
{
	switch (codec) {
		case LINLON_CODEC_H264:		return "h264dec.fwb";
		case LINLON_CODEC_HEVC:		return "hevcdec.fwb";
		case LINLON_CODEC_VP9:		return "vp9dec.fwb";
		case LINLON_CODEC_VP8:		return "vp8dec.fwb";
		case LINLON_CODEC_MPEG2:	return "mpeg2dec.fwb";
		case LINLON_CODEC_MPEG4:	return "mpeg4dec.fwb";
		default:					return NULL;
	}
}


static status_t
load_firmware(linlon_session* s, uint32 codec)
{
	const char* name = firmware_name(codec);
	if (name == NULL)
		return B_NOT_SUPPORTED;
	char path[B_PATH_NAME_LENGTH];
	snprintf(path, sizeof(path), "%s/%s", FIRMWARE_DIR, name);

	struct stat st;
	status_t status = _kern_read_stat(-1, path, true, &st, sizeof(st));
	if (status != B_OK) {
		INFO("no firmware %s: %s\n", path, strerror(status));
		return B_ENTRY_NOT_FOUND;
	}
	if (st.st_size <= 0 || st.st_size > FIRMWARE_MAX_SIZE)
		return B_BAD_DATA;
	int fd = _kern_open(-1, path, O_RDONLY, 0);
	if (fd < 0)
		return fd;
	s->fw_data = malloc(st.st_size);
	if (s->fw_data == NULL) {
		_kern_close(fd);
		return B_NO_MEMORY;
	}
	size_t got = 0;
	while (got < (size_t)st.st_size) {
		ssize_t n = _kern_read(fd, (off_t)got, (uint8*)s->fw_data + got,
			st.st_size - got);
		if (n <= 0)
			break;
		got += n;
	}
	_kern_close(fd);
	if (got != (size_t)st.st_size)
		return B_IO_ERROR;
	int ret = linlon_fw_bin_parse(&s->bin, s->fw_data, got);
	if (ret != LINLON_OK) {
		INFO("%s: bad firmware header (%d)\n", name, ret);
		return B_BAD_DATA;
	}
	const linlon_fw_header* h = s->bin.header;
	INFO("%s: protocol %u.%u, version %.16s, text %" B_PRIu32 " pages, bss %"
		B_PRIu32 "+%" B_PRIu32 " shared\n", name, h->protocol_major,
		h->protocol_minor, (const char*)h->version_string, s->bin.text_cnt,
		s->bin.bss_cnt, s->bin.sbss_cnt);
	return B_OK;
}


static status_t
map_protocol(linlon_session* s)
{
	for (uint32 i = 0; i < COMM_COUNT; i++) {
		if (s->pool.ops.alloc(s->pool.ops.cookie, &s->comm[i]) != LINLON_OK)
			return B_NO_MEMORY;
		s->comm_ready[i] = true;
		linlon_va begin, end;
		linlon_fw_get_region((linlon_fw_region)(LINLON_REGION_MSG_HOST + i),
			&begin, &end);
		int ret = linlon_mmu_map_pa(&s->mmu, begin, s->comm[i].bus,
			LINLON_PAGE_SIZE, LINLON_ATTR_SHARED_RW, LINLON_ACCESS_READ_WRITE);
		if (ret != LINLON_OK)
			return to_status(ret);
	}
	s->msg_host = (volatile mve_comm_area_host*)s->comm[COMM_MSG_HOST].kva;
	s->msg_mve = (volatile mve_comm_area_mve*)s->comm[COMM_MSG_MVE].kva;
	s->buf_in_host = (volatile mve_comm_area_host*)s->comm[COMM_BUF_IN_HOST].kva;
	s->buf_in_mve = (volatile mve_comm_area_mve*)s->comm[COMM_BUF_IN_MVE].kva;
	s->buf_out_host
		= (volatile mve_comm_area_host*)s->comm[COMM_BUF_OUT_HOST].kva;
	s->buf_out_mve = (volatile mve_comm_area_mve*)s->comm[COMM_BUF_OUT_MVE].kva;
	s->rpc = (volatile mve_rpc_communication_area*)s->comm[COMM_RPC].kva;
	return B_OK;
}


static void
stop_worker(linlon_session* s)
{
	if (s->worker < 0)
		return;
	s->quit = true;
	release_sem(s->hw->irq_sem);
	status_t result;
	wait_for_thread(s->worker, &result);
	s->worker = -1;
}


//!	Stops the worker, takes the LSID off the job queue, waits for the cores
//!	to let go and terminates it (or resets the cores when it hangs).
static void
release_hardware(linlon_session* s)
{
	stop_worker(s);
	if (!s->lsid_mapped)
		return;
	linlon_hw* hw = s->hw;
	linlon_lsid_jobqueue_remove(hw, s->lsid);
	// mvx_sched_wait_session_idle(): up to 1 s for the cores to let go
	bigtime_t start = system_time();
	while (!linlon_lsid_idle(hw, s->lsid) && system_time() - start < 1000000)
		snooze(5000);
	if (!linlon_lsid_terminate(hw, s->lsid, 100000)) {
		// the LSID does not stop: reset the cores before its memory goes
		s->terminate_failed = true;
		uint32 corelsid = 0;
		status_t status = linlon_core_reset(hw, 100000, &corelsid, NULL);
		atomic_add(&hw->core_resets, 1);
		INFO("recovery core reset: %s (CORELSID %#" B_PRIx32 ")\n",
			strerror(status), corelsid);
	}
	linlon_pcb pcb;
	linlon_lsid_unmap(hw, s->lsid, &pcb);
	s->lsid_mapped = false;
	s->switched_in = false;
}


//!	Frees everything; the LSID must be released (or never mapped).
static void
destroy(linlon_session* s)
{
	stop_worker(s);
	for (uint32 i = 0; i < s->frame_count; i++)
		linlon_dma_buffer_free(&s->frames[i].buffer);
	s->frame_count = 0;
	for (uint32 i = 0; i < LINLON_INPUT_SLOTS; i++)
		linlon_dma_buffer_free(&s->inputs[i].buffer);
	for (uint32 i = 0; i < s->rpc_count; i++)
		linlon_pages_free(s->rpc_mem[i].pages);
	s->rpc_count = 0;
	for (uint32 i = 0; i < COMM_COUNT; i++) {
		if (s->comm_ready[i])
			s->pool.ops.free(s->pool.ops.cookie, &s->comm[i]);
	}
	if (s->image_ready)
		linlon_fw_image_unmap(&s->image, &s->mmu);
	if (s->mmu_ready)
		linlon_mmu_destroy(&s->mmu);
	linlon_pool_destroy(&s->pool);
	free(s->fw_data);
	mutex_destroy(&s->lock);
	free(s);
}


status_t
linlon_session_open(linlon_session** _session, linlon_hw* hw,
	const linlon_stream_open* params)
{
	if (params->version < 2)
		return B_BAD_VALUE;
	if (firmware_name(params->codec) == NULL)
		return B_NOT_SUPPORTED;
	if (hw->regs == NULL || hw->ncores == 0)
		return B_NO_INIT;

	linlon_session* s = (linlon_session*)calloc(1, sizeof(linlon_session));
	if (s == NULL)
		return B_NO_MEMORY;
	mutex_init(&s->lock, "linlon_k1 stream");
	s->cond.Init(s, "linlon_k1 stream");
	s->hw = hw;
	s->worker = -1;
	s->lsid = 0;
	s->params = *params;
	if (s->params.queue_frames == 0)
		s->params.queue_frames = 2;
	if (s->params.queue_frames > 8)
		s->params.queue_frames = 8;
	if (s->params.ring_kib == 0)
		s->params.ring_kib = 4096;
	if (s->params.ring_kib < 512)
		s->params.ring_kib = 512;
	if (s->params.ring_kib > 32768)
		s->params.ring_kib = 32768;
	if (s->params.max_width == 0)
		s->params.max_width = 4096;
	if (s->params.max_height == 0)
		s->params.max_height = 2304;
	s->trace = (params->flags & LINLON_OPEN_TRACE) != 0 || hw->trace;
	s->open_time = system_time();
	s->irq_count_start = atomic_get(&hw->irq_count);
	s->phase = LINLON_PHASE_OPEN;
	linlon_pool_init(&s->pool);

	status_t status = load_firmware(s, params->codec);
	if (status == B_OK) {
		status = to_status(linlon_mmu_init(&s->mmu, &s->pool.ops));
		s->mmu_ready = status == B_OK;
	}
	if (status == B_OK) {
		status = to_status(linlon_fw_image_map(&s->image, &s->mmu,
			&s->pool.ops, &s->bin, hw->ncores));
		s->image_ready = status == B_OK;
	}
	if (status == B_OK)
		status = map_protocol(s);

	s->slot_size = (s->params.ring_kib * 1024 / LINLON_INPUT_SLOTS
		+ LINLON_PAGE_SIZE - 1) & ~(LINLON_PAGE_SIZE - 1);
	for (uint32 i = 0; status == B_OK && i < LINLON_INPUT_SLOTS; i++) {
		status = linlon_dma_buffer_alloc(&s->inputs[i].buffer,
			"linlon_k1 bitstream", s->slot_size, false);
		if (status == B_OK) {
			status = map_in_region(s, LINLON_REGION_PROTECTED,
				s->inputs[i].buffer.pages);
		}
	}
	if (status != B_OK) {
		INFO("stream setup failed: %s\n", strerror(status));
		destroy(s);
		return status;
	}

	// mvx_sched_session_construct()
	uint32 ncores = hw->ncores;
	s->pcb.ctrl = (((0xffffffffu << ncores) & CTRL_DISALLOW_MASK))
		| ((ncores & CTRL_MAXCORES_MASK) << CTRL_MAXCORES_SHIFT);
	s->pcb.mmu_ctrl = linlon_mmu_l0_pte(&s->mmu);
	s->pcb.irqhost = 0;
	s->pcb.nprot = 1;

	if (linlon_lsid_read(hw, s->lsid, LSID_ALLOC) != ALLOC_FREE) {
		// left over from a stream whose close could not finish
		INFO("lsid %" B_PRIu32 " still allocated: releasing it\n", s->lsid);
		linlon_lsid_jobqueue_remove(hw, s->lsid);
		linlon_lsid_terminate(hw, s->lsid, 100000);
		linlon_pcb old;
		linlon_lsid_unmap(hw, s->lsid, &old);
	}
	status = linlon_lsid_map(hw, s->lsid, &s->pcb);
	if (status != B_OK) {
		INFO("cannot map lsid: %s\n", strerror(status));
		destroy(s);
		return status;
	}
	s->lsid_mapped = true;

	s->worker = spawn_kernel_thread(worker_thread, "linlon_k1 stream",
		B_URGENT_DISPLAY_PRIORITY, s);
	if (s->worker < 0) {
		status = s->worker;
		release_hardware(s);
		destroy(s);
		return status;
	}
	resume_thread(s->worker);

	// fw_initial_setup(): watchdog option, job, decoder options, GO, ping
	mutex_lock(&s->lock);
	status = fw_option(s, MVE_SET_OPT_INDEX_WATCHDOG_TIMEOUT, 0);
	if (status == B_OK)
		status = fw_job(s);
	if (status == B_OK && (params->flags & LINLON_OPEN_NO_REORDER) != 0)
		status = fw_option(s, MVE_SET_OPT_INDEX_FRAME_REORDERING, 0);
	if (status == B_OK)
		status = fw_state(s, true);
	if (status == B_OK)
		status = fw_send(s, MVE_REQUEST_CODE_PING, NULL, 0, false);
	if (status == B_OK) {
		status = wait_until(s, [s]() { return s->msg_pending <= 0
			&& s->fw_running; }, FW_START_TIMEOUT);
	}
	s->stats.open_usecs = system_time() - s->open_time;
	if (status != B_OK) {
		INFO("firmware start failed: %s (pending %" B_PRId32 ", running %d, "
			"irqs %" B_PRId32 ", polls %" B_PRIu32 ", msg in %u/%u out %u/%u, "
			"JOBQUEUE %#" B_PRIx32 ", CORELSID %#" B_PRIx32 ", IRQVE %#"
			B_PRIx32 ")\n", strerror(status), s->msg_pending, s->fw_running,
			atomic_get(&hw->irq_count) - s->irq_count_start, s->stats.polls,
			s->msg_host->in_wpos, s->msg_mve->in_rpos, s->msg_mve->out_wpos,
			s->msg_host->out_rpos, linlon_read(hw, REG_JOBQUEUE),
			linlon_read(hw, REG_CORELSID), linlon_read(hw, REG_IRQVE));
		mutex_unlock(&s->lock);
		release_hardware(s);
		destroy(s);
		return status;
	}
	INFO("firmware running after %" B_PRId64 " us (%" B_PRId32 " irqs, %"
		B_PRIu32 " polls, %" B_PRIu32 " rpc calls)\n", s->stats.open_usecs,
		atomic_get(&hw->irq_count) - s->irq_count_start, s->stats.polls,
		s->stats.rpc_calls);
	mutex_unlock(&s->lock);
	*_session = s;
	return B_OK;
}


void
linlon_session_close(linlon_session* s)
{
	if (s == NULL)
		return;
	mutex_lock(&s->lock);
	if (s->lsid_mapped && s->error == B_OK) {
		// mvx_session_streamoff(): stop, flush both ports, switch out
		s->seeking = true;
		status_t status = B_OK;
		if (s->fw_running)
			status = fw_state(s, false);
		if (status == B_OK)
			status = fw_flush(s, false);
		if (status == B_OK)
			status = fw_flush(s, true);
		if (status == B_OK) {
			status = wait_until(s, [s]() { return s->msg_pending <= 0; },
				FW_CLOSE_TIMEOUT);
		}
		if (status == B_OK && s->switched_in) {
			uint32 idleCount = s->idle_count;
			status = fw_send(s, MVE_REQUEST_CODE_SWITCH, NULL, 0, false);
			s->idle_count = idleCount;
			if (status == B_OK) {
				status = wait_until(s, [s]() { return !s->switched_in; },
					FW_CLOSE_TIMEOUT);
			}
		}
		if (status != B_OK)
			INFO("close: firmware did not stop cleanly: %s\n", strerror(status));
	}
	mutex_unlock(&s->lock);

	release_hardware(s);
	INFO("stream closed: %" B_PRIu32 " frames decoded, %" B_PRIu32
		" fetched, %" B_PRIu32 " errors, %" B_PRIu32 " messages\n",
		s->stats.frames_decoded, s->stats.frames_fetched,
		s->stats.frame_errors, s->stats.messages);
	destroy(s);
}


//	#pragma mark - streaming calls


static uint32
ring_free(linlon_session* s)
{
	uint32 free = 0;
	for (uint32 i = 0; i < LINLON_INPUT_SLOTS; i++) {
		if (!s->inputs[i].at_fw)
			free += s->slot_size;
	}
	return free;
}


static void
store_pts(linlon_session* s, uint64 tag, int64 pts)
{
	uint32 slot = 0;
	uint64 oldest = ~0ull;
	for (uint32 i = 0; i < LINLON_PTS_SLOTS; i++) {
		if (!s->pts[i].used) {
			slot = i;
			oldest = 0;
			break;
		}
		if (s->pts[i].tag < oldest) {
			oldest = s->pts[i].tag;
			slot = i;
		}
	}
	// a full table drops the oldest entry: pictures the firmware never
	// outputs (decode-only, corrupt) must not stall the feed
	s->pts[slot].tag = tag;
	s->pts[slot].pts = pts;
	s->pts[slot].used = true;
}


static bool
take_pts(linlon_session* s, uint64 tag, int64* pts)
{
	if (tag == 0)
		return false;
	for (uint32 i = 0; i < LINLON_PTS_SLOTS; i++) {
		if (s->pts[i].used && s->pts[i].tag == tag) {
			*pts = s->pts[i].pts;
			s->pts[i].used = false;
			return true;
		}
	}
	return false;
}


status_t
linlon_session_feed(linlon_session* s, linlon_stream_feed* feed)
{
	MutexLocker locker(s->lock);
	feed->accepted = 0;
	feed->ring_free = ring_free(s);
	if (s->error != B_OK)
		return s->error;
	if (s->eos_queued)
		return B_OK;

	if (feed->size == 0) {
		if ((feed->flags & LINLON_FEED_EOS) != 0) {
			status_t status = queue_eos(s);
			if (status != B_OK)
				return status;
			s->eos_queued = true;
		}
		return B_OK;
	}
	if (feed->data == NULL || !IS_USER_ADDRESS(feed->data))
		return B_BAD_ADDRESS;

	uint32 index;
	for (index = 0; index < LINLON_INPUT_SLOTS; index++) {
		if (!s->inputs[index].at_fw)
			break;
	}
	if (index == LINLON_INPUT_SLOTS)
		return B_OK;

	linlon_input& input = s->inputs[index];
	uint32 n = feed->size < s->slot_size ? feed->size : s->slot_size;
	if (user_memcpy(input.buffer.kva, feed->data, n) != B_OK)
		return B_BAD_ADDRESS;
	input.filled = n;

	bool all = n == feed->size;
	uint32 flags = 0;
	if (all && (feed->flags & LINLON_FEED_EOS) != 0)
		flags |= MVE_BUFFER_BITSTREAM_FLAG_EOS;
	if (all && (feed->flags & LINLON_FEED_END_OF_FRAME) != 0)
		flags |= MVE_BUFFER_BITSTREAM_FLAG_ENDOFFRAME;
	if (all && (feed->flags & LINLON_FEED_CODEC_CONFIG) != 0) {
		flags |= MVE_BUFFER_BITSTREAM_FLAG_CODECCONFIG
			| MVE_BUFFER_BITSTREAM_FLAG_ENDOFSUBFRAME;
	}
	uint64 tag = ++s->feed_tag;
	if (all && (feed->flags & LINLON_FEED_PTS) != 0)
		store_pts(s, tag, feed->pts);

	status_t status = queue_input(s, index, flags, tag);
	if (status != B_OK)
		return status;
	feed->accepted = n;
	s->stats.bytes_fed += n;
	if ((flags & MVE_BUFFER_BITSTREAM_FLAG_EOS) != 0)
		s->eos_queued = true;
	feed->ring_free = ring_free(s);
	return B_OK;
}


static uint32
current_phase(linlon_session* s)
{
	if (s->error != B_OK)
		return LINLON_PHASE_FAILED;
	if (s->eos_reached || s->seq_changed)
		return LINLON_PHASE_END;
	return s->phase;
}


status_t
linlon_session_decode(linlon_session* s, linlon_stream_decode* decode)
{
	MutexLocker locker(s->lock);
	uint32 before = s->stats.frames_decoded;
	bigtime_t timeout = decode->timeout_us;
	if (timeout > 2000000)
		timeout = 2000000;

	auto done = [s]() {
		if (s->ready_count > 0 || s->eos_reached || s->seq_changed)
			return true;
		// a free slot: the caller should feed before waiting
		if (!s->eos_queued && ring_free(s) > 0)
			return true;
		return false;
	};
	status_t status = B_OK;
	if (timeout > 0)
		status = wait_until(s, done, timeout);
	if (status == B_TIMED_OUT)
		status = B_OK;

	uint32 flags = 0;
	if (s->frame_count > 0)
		flags |= LINLON_SF_SEQ_READY;
	if (!s->eos_queued && ring_free(s) > 0)
		flags |= LINLON_SF_NEED_DATA;
	if (s->ready_count > 0)
		flags |= LINLON_SF_FRAME_READY;
	if (s->ready_count >= s->params.queue_frames)
		flags |= LINLON_SF_QUEUE_FULL;
	for (uint32 i = 0; i < LINLON_INPUT_SLOTS; i++) {
		if (s->inputs[i].at_fw)
			flags |= LINLON_SF_BUSY;
	}
	if (s->eos_reached)
		flags |= LINLON_SF_END;
	if (s->seq_changed)
		flags |= LINLON_SF_SEQ_CHANGED;
	decode->status_flags = flags;
	decode->pictures = s->stats.frames_decoded - before;
	decode->frames_ready = s->ready_count;
	return s->error != B_OK ? s->error : status;
}


//!	Takes the oldest ready frame off the queue and hands its buffer back
//!	to the firmware.
static void
release_frame(linlon_session* s, uint32 index)
{
	s->ready_head = (s->ready_head + 1) % LINLON_MAX_FRAMES;
	s->ready_count--;
	s->frames[index].ready = false;
	if (can_requeue(s))
		queue_frame(s, index);
}


static status_t
copy_rows(uint8* dst, uint32 dstStride, const uint8* src, uint32 srcStride,
	uint32 rowBytes, uint32 rows)
{
	if (dstStride == rowBytes && srcStride == rowBytes)
		return user_memcpy(dst, src, (size_t)rowBytes * rows);
	for (uint32 y = 0; y < rows; y++) {
		if (user_memcpy(dst + (size_t)y * dstStride,
				src + (size_t)y * srcStride, rowBytes) != B_OK) {
			return B_BAD_ADDRESS;
		}
	}
	return B_OK;
}


static status_t
deinterleave_rows(linlon_session* s, uint8* dstU, uint8* dstV,
	uint32 dstStride, const uint8* src, uint32 srcStride, uint32 width,
	uint32 rows)
{
	uint8* u = s->row_scratch;
	uint8* v = s->row_scratch + sizeof(s->row_scratch) / 2;
	if (width > sizeof(s->row_scratch) / 2)
		return B_BAD_VALUE;
	for (uint32 y = 0; y < rows; y++) {
		const uint8* line = src + (size_t)y * srcStride;
		for (uint32 x = 0; x < width; x++) {
			u[x] = line[2 * x];
			v[x] = line[2 * x + 1];
		}
		if (user_memcpy(dstU + (size_t)y * dstStride, u, width) != B_OK
			|| user_memcpy(dstV + (size_t)y * dstStride, v, width) != B_OK) {
			return B_BAD_ADDRESS;
		}
	}
	return B_OK;
}


//!	Copies frame `index` cropped to its visible size into user planes.
static status_t
copy_frame(linlon_session* s, uint32 index, uint32 format, uint8* plane[3],
	const uint32 stride[3], bigtime_t* flushTime, bigtime_t* copyTime)
{
	linlon_frame& frame = s->frames[index];
	uint32 w = frame.width;
	uint32 h = frame.height;
	uint32 cw = (w + 1) / 2;
	uint32 ch = (h + 1) / 2;

	bigtime_t start = system_time();
	linlon_dma_buffer_from_device(&frame.buffer, s->frame_size);
	bigtime_t flushed = system_time();

	const uint8* y = frame.buffer.kva;
	const uint8* uv = y + (size_t)s->stride * s->alloc_height;
	status_t status = copy_rows(plane[0], stride[0], y, s->stride, w, h);
	if (status == B_OK) {
		if (format == LINLON_FMT_NV12) {
			status = copy_rows(plane[1], stride[1], uv, s->stride, 2 * cw, ch);
		} else {
			status = deinterleave_rows(s, plane[1], plane[2], stride[1], uv,
				s->stride, cw, ch);
		}
	}
	bigtime_t end = system_time();
	*flushTime = flushed - start;
	*copyTime = end - flushed;
	s->stats.flush_usecs += *flushTime;
	s->stats.copy_usecs += end - start;
	return status;
}


status_t
linlon_session_get_frame(linlon_session* s, linlon_stream_frame* out)
{
	MutexLocker locker(s->lock);
	if (out->format != LINLON_FMT_I420 && out->format != LINLON_FMT_NV12)
		return B_BAD_VALUE;
	if (s->ready_count == 0)
		return s->error != B_OK ? s->error : B_WOULD_BLOCK;

	uint32 index = s->ready_fifo[s->ready_head];
	linlon_frame& frame = s->frames[index];
	uint32 w = frame.width;
	uint32 h = frame.height;
	uint32 cw = (w + 1) / 2;
	uint32 ch = (h + 1) / 2;
	uint32 bytes = w * h + 2 * cw * ch;

	out->width = w;
	out->height = h;
	out->bytes = bytes;
	out->sequence = frame.sequence;
	out->fb_index = index;
	out->frame_flags = frame.flags;
	out->out_flags = (frame.flags & MVE_BUFFER_FRAME_FLAG_CORRUPT) != 0
		? LINLON_FRAME_ERROR : 0;
	out->pts = 0;

	if (out->buffer == NULL) {
		int64 pts;
		take_pts(s, frame.tag, &pts);
		s->stats.frames_dropped++;
		release_frame(s, index);
		return B_OK;
	}
	if (out->size < bytes)
		return B_BUFFER_OVERFLOW;
	if (!IS_USER_ADDRESS(out->buffer))
		return B_BAD_ADDRESS;

	uint8* base = (uint8*)out->buffer;
	uint8* plane[3];
	uint32 stride[3];
	plane[0] = base;
	stride[0] = w;
	plane[1] = base + (size_t)w * h;
	if (out->format == LINLON_FMT_NV12) {
		stride[1] = 2 * cw;
		plane[2] = NULL;
		stride[2] = 0;
	} else {
		stride[1] = cw;
		plane[2] = plane[1] + (size_t)cw * ch;
		stride[2] = cw;
	}
	bigtime_t flushTime, copyTime;
	status_t status = copy_frame(s, index, out->format, plane, stride,
		&flushTime, &copyTime);
	if (status != B_OK)
		return status;

	int64 pts;
	if (take_pts(s, frame.tag, &pts)) {
		out->pts = pts;
		out->out_flags |= LINLON_FRAME_HAS_PTS;
	}
	s->stats.frames_fetched++;
	release_frame(s, index);
	return B_OK;
}


status_t
linlon_session_get_frame_planes(linlon_session* s,
	linlon_stream_frame_planes* out)
{
	MutexLocker locker(s->lock);
	if (out->format != LINLON_FMT_I420 && out->format != LINLON_FMT_NV12)
		return B_BAD_VALUE;
	if (out->flags != 0)
		return B_BAD_VALUE;
	if (s->ready_count == 0)
		return s->error != B_OK ? s->error : B_WOULD_BLOCK;

	uint32 index = s->ready_fifo[s->ready_head];
	linlon_frame& frame = s->frames[index];
	uint32 w = frame.width;
	uint32 h = frame.height;
	uint32 cw = (w + 1) / 2;
	out->width = w;
	out->height = h;
	out->sequence = frame.sequence;
	out->fb_index = index;
	out->frame_flags = frame.flags;
	out->out_flags = (frame.flags & MVE_BUFFER_FRAME_FLAG_CORRUPT) != 0
		? LINLON_FRAME_ERROR : 0;
	out->pts = 0;
	out->flush_us = out->copy_us = 0;

	if (out->plane[0] == NULL) {
		int64 pts;
		take_pts(s, frame.tag, &pts);
		s->stats.frames_dropped++;
		release_frame(s, index);
		return B_OK;
	}
	if (w > out->max_width || h > out->max_height || out->stride[0] < w)
		return B_BUFFER_OVERFLOW;
	if (out->format == LINLON_FMT_NV12 ? out->stride[1] < 2 * cw
			: (out->stride[1] < cw || out->stride[2] < cw)) {
		return B_BUFFER_OVERFLOW;
	}
	if (out->format == LINLON_FMT_I420 && out->stride[2] != out->stride[1])
		return B_BAD_VALUE;
	for (int i = 0; i < (out->format == LINLON_FMT_NV12 ? 2 : 3); i++) {
		if (out->plane[i] == NULL || !IS_USER_ADDRESS(out->plane[i]))
			return B_BAD_ADDRESS;
	}

	uint8* plane[3] = { (uint8*)out->plane[0], (uint8*)out->plane[1],
		(uint8*)out->plane[2] };
	bigtime_t flushTime, copyTime;
	status_t status = copy_frame(s, index, out->format, plane, out->stride,
		&flushTime, &copyTime);
	if (status != B_OK)
		return status;
	out->flush_us = (uint32)flushTime;
	out->copy_us = (uint32)copyTime;

	int64 pts;
	if (take_pts(s, frame.tag, &pts)) {
		out->pts = pts;
		out->out_flags |= LINLON_FRAME_HAS_PTS;
	}
	s->stats.frames_fetched++;
	release_frame(s, index);
	return B_OK;
}


status_t
linlon_session_flush(linlon_session* s)
{
	MutexLocker locker(s->lock);
	if (s->error != B_OK)
		return s->error;

	s->seeking = true;
	status_t status = B_OK;
	if (s->fw_running)
		status = fw_state(s, false);
	if (status == B_OK)
		status = fw_flush(s, false);
	if (status == B_OK)
		status = fw_flush(s, true);
	if (status == B_OK) {
		status = wait_until(s, [s]() {
			if (s->msg_pending > 0 || s->in_flushing || s->out_flushing)
				return false;
			for (uint32 i = 0; i < LINLON_INPUT_SLOTS; i++) {
				if (s->inputs[i].at_fw)
					return false;
			}
			for (uint32 i = 0; i < s->frame_count; i++) {
				if (s->frames[i].at_fw)
					return false;
			}
			return true;
		}, FW_FLUSH_TIMEOUT);
	}
	if (status != B_OK) {
		fail(s, status, "flush did not complete");
		return status;
	}

	s->stats.frames_dropped += s->ready_count;
	for (uint32 i = 0; i < s->frame_count; i++)
		s->frames[i].ready = false;
	s->ready_head = s->ready_count = 0;
	s->next_sequence = 0;
	s->eos_queued = s->eos_reached = false;
	memset(s->pts, 0, sizeof(s->pts));
	s->seeking = false;

	maybe_setup_frames(s);
	status = fw_state(s, true);
	if (status == B_OK) {
		status = wait_until(s, [s]() { return s->msg_pending <= 0
			&& s->fw_running; }, FW_FLUSH_TIMEOUT);
	}
	if (status != B_OK)
		fail(s, status, "restart after flush failed");
	return status;
}


void
linlon_session_info(linlon_session* s, linlon_stream_info* info)
{
	MutexLocker locker(s->lock);
	*info = s->stats;
	info->version = LINLON_IOCTL_VERSION;
	info->phase = current_phase(s);
	info->last_error = s->error;
	info->fw_error_code = s->fw_error_code;
	memcpy(info->fw_message, s->fw_message, sizeof(info->fw_message));
	info->codec = s->params.codec;
	info->protocol = s->bin.header != NULL
		? (uint32)s->bin.header->protocol_major << 8
			| s->bin.header->protocol_minor : 0;
	info->alloc_width = s->alloc_width;
	info->alloc_height = s->alloc_height;
	info->display_width = s->display_width;
	info->display_height = s->display_height;
	info->stride = s->stride;
	info->buffers_min = s->buffers_min;
	info->fb_count = s->frame_count;
	info->bitdepth = s->bitdepth;
	info->interlaced = s->interlaced;
	info->ring_size = s->slot_size * LINLON_INPUT_SLOTS;
	info->ring_free = ring_free(s);
	info->slots_at_fw = 0;
	for (uint32 i = 0; i < LINLON_INPUT_SLOTS; i++) {
		if (s->inputs[i].at_fw)
			info->slots_at_fw++;
	}
	info->frames_at_fw = 0;
	for (uint32 i = 0; i < s->frame_count; i++) {
		if (s->frames[i].at_fw)
			info->frames_at_fw++;
	}
	info->queued = s->ready_count;
	info->rpc_pages = 0;
	for (uint32 i = 0; i < s->rpc_count; i++)
		info->rpc_pages += (uint32)s->rpc_mem[i].pages->count;
	info->pool_pages = s->pool.pages_used;
	info->irqs = (uint32)(atomic_get(&s->hw->irq_count) - s->irq_count_start);
}
