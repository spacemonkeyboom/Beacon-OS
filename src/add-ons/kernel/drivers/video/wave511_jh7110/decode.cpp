/*
 * SPDX-License-Identifier: MIT AND BSD-3-Clause
 *
 * Copyright 2026, The Beacon Project.
 *
 * Register offsets, command values, buffer sizes and the order of the
 * decoder commands below follow the Chips&Media wave5 driver as shipped
 * in the StarFive Linux tree (branch JH7110_VisionFive2_6.12.y_devel,
 * drivers/media/platform/chips-media/wave5), which is dual licensed
 * GPL-2.0 OR BSD-3-Clause. Beacon takes it under BSD-3-Clause:
 *
 *   Copyright (C) 2021-2023 CHIPS&MEDIA INC
 *
 *   Redistribution and use in source and binary forms, with or without
 *   modification, are permitted provided that the following conditions
 *   are met:
 *   1. Redistributions of source code must retain the above copyright
 *      notice, this list of conditions and the following disclaimer.
 *   2. Redistributions in binary form must reproduce the above copyright
 *      notice, this list of conditions and the following disclaimer in
 *      the documentation and/or other materials provided with the
 *      distribution.
 *   3. Neither the name of the copyright holder nor the names of its
 *      contributors may be used to endorse or promote products derived
 *      from this software without specific prior written permission.
 *
 *   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 *   "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 *   LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
 *   FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
 *   COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 *   INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 *   BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 *   LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 *   CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 *   LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY
 *   WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 *   POSSIBILITY OF SUCH DAMAGE.
 *
 * The code itself is new Beacon code (polling, no IRQ, Haiku areas,
 * SiFive Flush64). No firmware bytes. No GPIO.
 *
 * Two interfaces share the helpers below. WAVE511_DECODE_TEST (one-shot):
 * one ioctl decodes one whole Annex-B stream: CREATE_INSTANCE, INIT_SEQ,
 * SET_FB (linear display buffers, then compressed reference buffers),
 * DEC_PIC until the stream ends, DESTROY_INSTANCE. It runs in the
 * calling thread. Every wait is bounded. If the instance cannot be
 * destroyed, the DMA areas are kept, because the VPU may still write
 * into them.
 *
 * The streaming interface (WAVE511_STREAM_*, version 6, end of this file)
 * keeps one instance per open descriptor and splits the same command flow
 * into feed / decode / get-frame steps; see docs/beacon/WAVE511-DECODE.md.
 * Version 7 adds GET_FRAME_PLANES (copy straight into caller planes) and
 * a faster copy-out (stream_copy_out).
 */


#include "decode.h"

#include "firmware.h"
#include "syscrg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <KernelExport.h>
#include <kernel.h>
#include <lock.h>
#include <OS.h>

#include <arch/user_memory.h>
#include <beacon_dma_pool.h>
#include <util/AutoLock.h>


#define INFO(x...)	dprintf("wave511_jh7110: " x)
#define ERROR(x...)	dprintf("wave511_jh7110: ERROR: " x)


// #pragma mark - constants (wave5-regdefine.h, wave5-vpuconfig.h)


static const phys_addr_t kDecoderPhys = 0x130a0000;
static const size_t kDecoderSize = 0x10000;
static const phys_addr_t kCcachePhys = 0x02010000;
static const uint32 kFlush64Offset = 0x200;
static const uint32 kCacheLine = 64;
static const phys_addr_t kFourGiB = 0x100000000ULL;

static const uint32 kWave511Code = 0x5110;

// Host interface
static const uint32 W5_VCPU_CUR_PC = 0x0004;
static const uint32 W5_VPU_VINT_REASON_USR = 0x0030;
static const uint32 W5_VPU_VINT_REASON_CLR = 0x0034;
static const uint32 W5_VPU_HOST_INT_REQ = 0x0038;
static const uint32 W5_VPU_VINT_CLEAR = 0x003c;
static const uint32 W5_VPU_VPU_INT_STS = 0x0044;
static const uint32 W5_VPU_VINT_ENABLE = 0x0048;
static const uint32 W5_VPU_VINT_REASON = 0x004c;
static const uint32 W5_VPU_BUSY_STATUS = 0x0070;
static const uint32 W5_PRODUCT_NUMBER = 0x1044;

// Command block
static const uint32 W5_COMMAND = 0x0100;
static const uint32 W5_COMMAND_OPTION = 0x0104;
static const uint32 W5_QUERY_OPTION = 0x0104;
static const uint32 W5_SFB_OPTION = 0x0104;
static const uint32 W5_RET_SUCCESS = 0x0108;
static const uint32 W5_RET_FAIL_REASON = 0x010c;
static const uint32 W5_CMD_INSTANCE_INFO = 0x0110;
static const uint32 W5_RET_QUEUE_STATUS = 0x01e0;
static const uint32 W5_RET_QUEUE_CMD_DONE_INST = 0x01e8;
static const uint32 W5_RET_SEQ_DONE_INSTANCE_INFO = 0x01fc;

// CREATE_INSTANCE
static const uint32 W5_ADDR_WORK_BASE = 0x0114;
static const uint32 W5_WORK_SIZE = 0x0118;
static const uint32 W5_CMD_DEC_BS_START_ADDR = 0x011c;
static const uint32 W5_CMD_DEC_BS_SIZE = 0x0120;
static const uint32 W5_CMD_BS_PARAM = 0x0124;
static const uint32 W5_CMD_ADDR_SEC_AXI = 0x0130;
static const uint32 W5_CMD_SEC_AXI_SIZE = 0x0134;
static const uint32 W5_CMD_EXT_ADDR = 0x0138;
static const uint32 W5_CMD_NUM_CQ_DEPTH_M1 = 0x013c;
static const uint32 W5_CMD_DEC_VCORE_INFO = 0x0194;

// INIT_SEQ / DEC_PIC
static const uint32 W5_BS_RD_PTR = 0x0118;
static const uint32 W5_BS_WR_PTR = 0x011c;
static const uint32 W5_BS_OPTION = 0x0120;
static const uint32 W5_CMD_SEQ_CHANGE_ENABLE_FLAG = 0x0128;
static const uint32 W5_CMD_DEC_USER_MASK = 0x012c;
static const uint32 W5_CMD_DEC_TEMPORAL_ID_PLUS1 = 0x0130;
static const uint32 W5_CMD_DEC_FORCE_FB_LATENCY_PLUS1 = 0x0134;
static const uint32 W5_USE_SEC_AXI = 0x0150;

// SET_FB
static const uint32 W5_COMMON_PIC_INFO = 0x0118;
static const uint32 W5_PIC_SIZE = 0x011c;
static const uint32 W5_SET_FB_NUM = 0x0120;
static const uint32 W5_ADDR_LUMA_BASE0 = 0x0134;
static const uint32 W5_ADDR_CB_BASE0 = 0x0138;
static const uint32 W5_ADDR_CR_BASE0 = 0x013c;
static const uint32 W5_ADDR_FBC_Y_OFFSET0 = 0x013c;
static const uint32 W5_ADDR_FBC_C_OFFSET0 = 0x0140;
static const uint32 W5_ADDR_MV_COL0 = 0x01b4;
static const uint32 W5_CMD_SET_FB_ADDR_TASK_BUF = 0x01d4;
static const uint32 W5_CMD_SET_FB_TASK_BUF_SIZE = 0x01d8;

// QUERY GET_VPU_INFO
static const uint32 W5_RET_FW_VERSION = 0x0118;
static const uint32 W5_RET_PRODUCT_NAME = 0x011c;

// QUERY GET_RESULT and friends
static const uint32 W5_CMD_DEC_ADDR_REPORT_BASE = 0x0114;
static const uint32 W5_CMD_DEC_REPORT_SIZE = 0x0118;
static const uint32 W5_CMD_DEC_REPORT_PARAM = 0x011c;
static const uint32 W5_RET_DEC_SEQ_PARAM = 0x0120;
static const uint32 W5_RET_DEC_NUM_REQUIRED_FB = 0x0138;
static const uint32 W5_RET_DEC_PIC_SIZE = 0x014c;
static const uint32 W5_RET_DEC_CROP_TOP_BOTTOM = 0x0150;
static const uint32 W5_RET_DEC_CROP_LEFT_RIGHT = 0x0154;
static const uint32 W5_RET_DEC_PIC_TYPE = 0x0160;
static const uint32 W5_RET_DEC_DECODED_INDEX = 0x0170;
static const uint32 W5_RET_DEC_DISPLAY_INDEX = 0x0174;
static const uint32 W5_RET_DEC_DISP_IDC = 0x017c;
static const uint32 W5_RET_VLC_BUF_SIZE = 0x01b0;
static const uint32 W5_RET_PARAM_BUF_SIZE = 0x01b4;
static const uint32 W5_RET_DEC_WARN_INFO = 0x01d4;
static const uint32 W5_RET_DEC_ERR_INFO = 0x01d8;
static const uint32 W5_RET_DEC_DECODING_SUCCESS = 0x01dc;
static const uint32 W5_CMD_DEC_SET_DISP_IDC = 0x0118;
static const uint32 W5_CMD_DEC_CLR_DISP_IDC = 0x011c;
static const uint32 W5_RET_QUERY_DEC_BS_RD_PTR = 0x011c;

// Commands
static const uint32 W5_CREATE_INSTANCE = 0x0008;
static const uint32 W5_DESTROY_INSTANCE = 0x0020;
static const uint32 W5_INIT_SEQ = 0x0040;
static const uint32 W5_SET_FB = 0x0080;
static const uint32 W5_DEC_ENC_PIC = 0x0100;
static const uint32 W5_QUERY = 0x4000;
// wave5 W5_UPDATE_BS: tells the firmware the write pointer moved.
static const uint32 W5_UPDATE_BS = 0x8000;

// Query options
static const uint32 GET_VPU_INFO = 0;
static const uint32 GET_RESULT = 2;
static const uint32 UPDATE_DISP_FLAG = 3;
static const uint32 GET_BS_RD_PTR = 5;
static const uint32 GET_DEBUG_INFO = 0x61;

// Version 3 diagnostics (offsets from wave5-regdefine.h, BSD-3-Clause).
static const uint32 W5_RET_DEC_NOTIFICATION = 0x0144;
static const uint32 W5_RET_DEC_PIC_POC = 0x0164;
static const uint32 W5_RET_DEC_REALLOC_INDEX = 0x0178;
static const uint32 W5_RET_QUERY_DEBUG_PRI_REASON = 0x0114;
static const uint32 W5_GDI_BUS_CTRL = 0x88f0;
static const uint32 W5_GDI_BUS_STATUS = 0x88f4;
static const uint32 kMaxExtraFb = 8;
static const uint32 kMinTaskPct = 50;
static const uint32 kMaxTaskPct = 400;
static const uint32 kMaxVlcNum = 4;

// Interrupt reasons
static const uint32 INT_WAVE5_INIT_SEQ = 6;
static const uint32 INT_WAVE5_DEC_PIC = 8;
static const uint32 INT_WAVE5_BSBUF_EMPTY = 15;

static const uint32 BSOPTION_ENABLE_EXPLICIT_END = 1u << 0;
static const uint32 BSOPTION_HIGHLIGHT_STREAM_END = 1u << 1;
static const uint32 BITSTREAM_ENDIANNESS_BIG_ENDIAN = 0xf;
static const uint32 REPORT_PARAM_ENDIANNESS_BIG_ENDIAN = 0xf;
static const uint32 INIT_SEQ_NORMAL = 1;
static const uint32 DEC_PIC_NORMAL = 0;

static const uint32 SEQ_CHANGE_ENABLE_ALL_AVC = (1u << 16) | (1u << 18)
	| (1u << 19) | (1u << 21) | (1u << 23) | (1u << 29);

// Beacon 0.7: HEVC adds the profile-change bit (5) to the same set.
static const uint32 SEQ_CHANGE_ENABLE_ALL_HEVC = SEQ_CHANGE_ENABLE_ALL_AVC
	| (1u << 5);

// Instance 0, codec mode W_AVC_DEC or (Beacon 0.7) W_HEVC_DEC.
static const uint32 kInstanceId = 0;
static const uint32 W_HEVC_DEC = 0x00;
static const uint32 W_AVC_DEC = 0x02;

static const size_t WAVE521DEC_WORKBUF_SIZE = 1784 * 1024;
// Task-buffer layout. chagall.bin (949120 bytes) is the firmware of the
// StarFive vendor SDK (soft_3rdpart wave511, vpuconfig.h: VLC_BUF_NUM 3,
// COMMAND_QUEUE_DEPTH 4, task buffer vlc*3 + param*4, CQ_DEPTH_M1 3). The
// Linux wave5 driver uses 2 and 2 with a different firmware
// (wave511_dec_fw.bin). With 2 and 2 this firmware wrote the task buffer
// linearly and stopped once fewer than about one VLC buffer of space was
// left (2026-12-03, ~150 frames of 1080p). Facts from the BSD-3-Clause
// Chips&Media SDK; see THIRD_PARTY.md.
static const uint32 kDefaultCqDepth = 4;
static const uint32 kMaxCqDepth = 4;
static const uint32 VLC_BUF_NUM = 3;
static const size_t BUFFER_MARGIN = 4096;
// StarFive wave5-vpu.h: VDI_SRAM_BASE_ADDR, VDI_WAVE511_SRAM_SIZE. Given to
// the firmware at instance open. USE_SEC_AXI stays 0, as in that driver,
// because its match data has no sram_size.
static const uint32 kSecAxiBase = 0x00000000;
static const uint32 kSecAxiSize = 0x2d000;

// The clip stays in user memory and is fed through a ring of kRingBytes.
// 1080p clips stopped after ~2 MiB when the whole clip sat in one linear
// buffer (2026-12-03); the ring keeps every stream address within 1 MiB
// of the ring start and is the feed the media-kit plug-in needs anyway.
static const size_t kMaxStream = 64 * 1024 * 1024;
static const size_t kRingBytes = 1024 * 1024;
// Diagnostic limits (version 2 options).
static const uint32 kMinRingKib = 64;
static const uint32 kMaxRingKib = 16 * 1024;
static const uint32 kMinWorkKib = 1024;
static const uint32 kMaxWorkKib = 4096;
// Twice the JH7110 L2 (2 MiB, "starfive,jh7110-ccache" cache-size), so a
// read through it pushes every other line out.
static const size_t kEvictBytes = 4 * 1024 * 1024;
static const size_t kSelfTestBytes = 1024 * 1024;
// Copy at most this much per user_memcpy.
static const size_t kFeedChunk = 256 * 1024;
// BSBUF_EMPTY refills allowed inside one DEC_PIC.
static const int kMaxRefillsPerPicture = 64;
static const uint32 kMaxFbs = 16;
static const uint32 kMaxPicDim = 1920;
static const uint8 kFillByte = 0x5a;

// Bounds. Linux allows 10 s for busy and 60 s for a picture; a 320x180
// clip needs far less, and this runs from a user thread.
static const int kBusyWaitUs = 500 * 1000;
static const int kIrqWaitUs = 2 * 1000 * 1000;
static const uint32 kMaxDecodeCalls = 400;


static int32 sDecodeBusy = 0;


// #pragma mark - io helpers


static inline uint32
align_up(uint32 value, uint32 align)
{
	return (value + align - 1) & ~(align - 1);
}


static inline void
io_fence()
{
	__asm__ __volatile__("fence iorw, iorw" ::: "memory");
}


static inline uint32
rd(volatile uint32* regs, uint32 offset)
{
	io_fence();
	return regs[offset / 4];
}


static inline void
wr(volatile uint32* regs, uint32 offset, uint32 value)
{
	regs[offset / 4] = value;
	io_fence();
}


static bool
memory_port_address(phys_addr_t address, size_t size)
{
	return size != 0 && address < kFourGiB && address <= kFourGiB - size;
}


struct flusher {
	area_id				area;
	volatile uint64*	flush64;
};


// Same stores as DwmacDevice::_FlushPhys: one Flush64 store per line,
// which writes the line back and drops it. Used before the VPU reads a
// buffer and before the CPU reads one the VPU wrote.
static void
flush_phys(const flusher& f, phys_addr_t address, size_t size)
{
	io_fence();
	phys_addr_t line = address & ~(phys_addr_t)(kCacheLine - 1);
	phys_addr_t end = address + size;
	for (; line < end; line += kCacheLine) {
		*f.flush64 = line;
		io_fence();
	}
}


// Version 7 test switch (WAVE511_OPEN_FLUSH_ONE_FENCE): the same stores
// with one fence before and one after. Stores to one address stay in
// order, so the last fence waits for every one of them to be accepted;
// whether "accepted" means "line dropped" is what --ref-yuv runs check.
static void
flush_phys_one_fence(const flusher& f, phys_addr_t address, size_t size)
{
	io_fence();
	phys_addr_t line = address & ~(phys_addr_t)(kCacheLine - 1);
	phys_addr_t end = address + size;
	for (; line < end; line += kCacheLine)
		*f.flush64 = line;
	io_fence();
}


// #pragma mark - copy-out (version 7)


// Lines loaded ahead of the copy. The U74 is in order and has no L2
// prefetcher a driver can rely on; a load whose result is never used lets
// the next line's DRAM read overlap the current line's copy.
static const size_t kCopyAhead = 256;


// Kernel `src` to user `dst`, both 8-byte aligned. 64 bytes per round:
// eight loads, then eight stores, plus one look-ahead load inside the
// source row (never past `src + n`). Runs inside user_access().
static inline void
copy_aligned_64(uint8* dst, const uint8* src, size_t n)
{
	uint64* d = (uint64*)dst;
	const uint64* s = (const uint64*)src;
	while (n >= 64) {
		if (n >= 64 + kCopyAhead) {
			__asm__ __volatile__("ld zero, %0"
				:: "m"(*(const uint64*)((const uint8*)s + kCopyAhead)));
		}
		uint64 a0 = s[0], a1 = s[1], a2 = s[2], a3 = s[3];
		uint64 a4 = s[4], a5 = s[5], a6 = s[6], a7 = s[7];
		d[0] = a0; d[1] = a1; d[2] = a2; d[3] = a3;
		d[4] = a4; d[5] = a5; d[6] = a6; d[7] = a7;
		d += 8;
		s += 8;
		n -= 64;
	}
	while (n >= 8) {
		*d++ = *s++;
		n -= 8;
	}
	uint8* db = (uint8*)d;
	const uint8* sb = (const uint8*)s;
	while (n-- > 0)
		*db++ = *sb++;
}


static inline void
copy_line(uint8* dst, const uint8* src, size_t n)
{
	if ((((addr_t)dst ^ (addr_t)src) & 7) != 0) {
		memcpy(dst, src, n);	// cannot align both: generic memcpy
		return;
	}
	while (n > 0 && ((addr_t)src & 7) != 0) {
		*dst++ = *src++;
		n--;
	}
	copy_aligned_64(dst, src, n);
}


// `rows` rows of `rowBytes` from kernel memory to user memory. Rows that
// are contiguous on both sides go as one run. Returns false on a fault.
static bool
copy_rows_to_user(uint8* dst, size_t dstStride, const uint8* src,
	size_t srcStride, size_t rowBytes, uint32 rows, bool plain)
{
	if (rows == 0 || rowBytes == 0)
		return true;
	if (dstStride == rowBytes && srcStride == rowBytes) {
		rowBytes *= rows;
		rows = 1;
	}
	if (plain) {
		for (uint32 row = 0; row < rows; row++) {
			if (user_memcpy(dst + row * dstStride, src + row * srcStride,
					rowBytes) != B_OK)
				return false;
		}
		return true;
	}
	return user_access([=] {
		for (uint32 row = 0; row < rows; row++)
			copy_line(dst + row * dstStride, src + row * srcStride, rowBytes);
	});
}


// NV12: interleave Cb and Cr rows into user memory.
static bool
interleave_rows_to_user(uint8* dst, size_t dstStride, const uint8* cb,
	const uint8* cr, size_t srcStride, size_t pairs, uint32 rows)
{
	return user_access([=] {
		for (uint32 row = 0; row < rows; row++) {
			uint8* d = dst + row * dstStride;
			const uint8* u = cb + row * srcStride;
			const uint8* v = cr + row * srcStride;
			for (size_t x = 0; x < pairs; x++) {
				d[2 * x] = u[x];
				d[2 * x + 1] = v[x];
			}
		}
	});
}


// #pragma mark - DMA areas


struct dma_area {
	area_id		id;			// >= 0: valid (kPooledArea for a pool block)
	uint8*		virt;
	phys_addr_t	phys;
	size_t		size;
	size_t		used;
	bool		pooled;		// block of the boot-reserved Beacon DMA pool
};


// Beacon DMA pool (2026-12-05): a contiguous region below 4 GiB the kernel
// reserves at boot (src/system/kernel/vm/beacon_dma_pool.cpp,
// docs/beacon/DMA-POOL.md). Every DMA buffer comes from it first, so a
// stream no longer depends on finding a fresh 23 MiB run in memory that
// hours of browsing have fragmented. No pool (other SoC, disabled, or it
// is full): create_area(B_32_BIT_CONTIGUOUS) as before.
static const area_id kPooledArea = 0x7fffffff;	// not a real area id
static mutex sPoolLock = MUTEX_INITIALIZER("wave511 dma pool");
static beacon_dma_pool_module_info* sPool = NULL;
static bool sPoolTried = false;


static beacon_dma_pool_module_info*
dma_pool()
{
	MutexLocker _(sPoolLock);
	if (!sPoolTried) {
		sPoolTried = true;
		if (get_module(BEACON_DMA_POOL_MODULE_NAME, (module_info**)&sPool)
				!= B_OK) {
			sPool = NULL;
			INFO("dma: no Beacon DMA pool; using contiguous areas\n");
		}
	}
	return sPool;
}


static void
dma_pool_release()
{
	MutexLocker _(sPoolLock);
	if (sPool != NULL)
		put_module(BEACON_DMA_POOL_MODULE_NAME);
	sPool = NULL;
	sPoolTried = false;
}


// Every DMA area this driver holds, for the syslog (2026-12-04: a board
// that had run many streams refused new ones with B_NO_MEMORY; these lines
// tell a leak, where the driver still holds areas, from physical memory too
// fragmented for one contiguous run below 4 GiB).
static int64 sDmaBytes;
static int32 sDmaAreas;


static void
dma_log_failure(const char* name, size_t size, status_t status)
{
	system_info info;
	uint64 freeKiB = 0;
	if (get_system_info(&info) == B_OK)
		freeKiB = (uint64)(info.max_pages - info.used_pages) * B_PAGE_SIZE
			/ 1024;
	ERROR("dma: %s: %" B_PRIuSIZE " KiB contiguous below 4 GiB failed: %s "
		"(driver holds %" B_PRId64 " KiB in %" B_PRId32 " areas; free "
		"memory %" B_PRIu64 " KiB, maybe fragmented)\n", name, size / 1024,
		strerror(status), atomic_get64(&sDmaBytes) / 1024,
		atomic_get(&sDmaAreas), freeKiB);
	beacon_dma_pool_module_info* pool = dma_pool();
	if (pool != NULL) {
		beacon_dma_pool_stats stats;
		pool->get_stats(&stats);
		ERROR("dma: pool %" B_PRIuSIZE " KiB, used %" B_PRIuSIZE " KiB in %"
			B_PRIu32 " blocks, largest free %" B_PRIuSIZE " KiB\n",
			stats.total / 1024, stats.used / 1024, stats.blocks,
			stats.largest_free / 1024);
	}
}


static status_t
dma_create(dma_area& a, const char* name, size_t size)
{
	size = (size + B_PAGE_SIZE - 1) & ~(size_t)(B_PAGE_SIZE - 1);
	a.pooled = false;

	beacon_dma_pool_module_info* pool = dma_pool();
	if (pool != NULL) {
		beacon_dma_block block;
		if (pool->alloc(size, 0, name, &block) == B_OK) {
			if (memory_port_address(block.phys, block.size)) {
				a.id = kPooledArea;
				a.virt = (uint8*)block.virt;
				a.phys = block.phys;
				a.size = block.size;
				a.used = 0;
				a.pooled = true;
				atomic_add64(&sDmaBytes, (int64)a.size);
				atomic_add(&sDmaAreas, 1);
				return B_OK;
			}
			pool->free(&block);
		}
		INFO("dma: %s: %" B_PRIuSIZE " KiB not in the DMA pool, trying a "
			"contiguous area\n", name, size / 1024);
	}

	void* virt = NULL;
	// One run below 4 GiB. Not B_UNCACHED_MEMORY: the riscv64 memory-type
	// hook does not change the page, so coherence is by Flush64 only.
	a.id = create_area(name, &virt, B_ANY_KERNEL_ADDRESS, size,
		B_32_BIT_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
	if (a.id < 0) {
		dma_log_failure(name, size, a.id);
		return a.id;
	}

	physical_entry entry;
	status_t status = get_memory_map(virt, size, &entry, 1);
	if (status != B_OK || entry.size < size
		|| !memory_port_address(entry.address, size)) {
		delete_area(a.id);
		a.id = -1;
		return status != B_OK ? status : B_BAD_ADDRESS;
	}
	// Programmed as returned. The display alias 0x400000000 is not added.
	a.virt = (uint8*)virt;
	a.phys = entry.address;
	a.size = size;
	a.used = 0;
	atomic_add64(&sDmaBytes, (int64)size);
	atomic_add(&sDmaAreas, 1);
	return B_OK;
}


// Bump allocation, 4 KiB aligned. Returns the offset, or (size_t)-1.
static size_t
dma_take(dma_area& a, size_t size)
{
	size_t offset = (a.used + 4095) & ~(size_t)4095;
	if (offset > a.size || size > a.size - offset)
		return (size_t)-1;
	a.used = offset + size;
	return offset;
}


static void
dma_delete(dma_area& a)
{
	if (a.id >= 0) {
		if (a.pooled) {
			beacon_dma_block block = { a.phys, a.virt, a.size };
			// sPool cannot go away while a block is held: it is only
			// released at driver unload, after every block was freed.
			if (sPool != NULL)
				sPool->free(&block);
		} else
			delete_area(a.id);
		atomic_add64(&sDmaBytes, -(int64)a.size);
		atomic_add(&sDmaAreas, -1);
	}
	a.id = -1;
	a.size = 0;
	a.pooled = false;
}


// Stream DMA kept between streams (2026-12-04). Seen on the Orange Pi RV:
// Netfarer played 720p in hardware, was killed with kill -9, and every
// later stream failed with B_NO_MEMORY until a power cycle. The killed
// stream WAS torn down (its areas were gone from `listarea 1`, the next
// STREAM_OPEN and CREATE_INSTANCE worked), but the next INIT_SEQ needed a
// fresh physically contiguous run below 4 GiB (vm_page_allocate_page_run
// failed for 14450 pages = 56 MiB even after stealing cached pages):
// while the browser ran, the kernel grew wired slab areas and the
// browser's own pages landed inside the run the first stream had used.
// So areas a stream frees are parked here and handed to the next stream:
// once one stream got its memory, the following ones reuse the same pages.
// Only called with sStreamLock held. Freed in wave511_stream_shutdown().
static const uint32 kDmaCacheSlots = 2 + 16;	// ring+work, task, frames
static const size_t kDmaCacheMaxBytes = 160 * 1024 * 1024;
static dma_area sDmaCache[kDmaCacheSlots];		// size 0 = empty slot
static size_t sDmaCacheBytes;


static void
dma_cache_flush(void)
{
	for (uint32 i = 0; i < kDmaCacheSlots; i++) {
		if (sDmaCache[i].size != 0)
			dma_delete(sDmaCache[i]);
		sDmaCache[i].size = 0;
	}
	sDmaCacheBytes = 0;
}


// A cached area of at least `size` (the smallest that fits), else a new
// one. If a new one cannot be had, the parked areas (too small) are freed
// so their pages can join a longer run, and it is tried once more.
static status_t
dma_get(dma_area& a, const char* name, size_t size)
{
	size = (size + B_PAGE_SIZE - 1) & ~(size_t)(B_PAGE_SIZE - 1);
	int32 best = -1;
	for (uint32 i = 0; i < kDmaCacheSlots; i++) {
		if (sDmaCache[i].size >= size && (best < 0
				|| sDmaCache[i].size < sDmaCache[best].size))
			best = (int32)i;
	}
	if (best >= 0) {
		a = sDmaCache[best];
		a.used = 0;
		sDmaCacheBytes -= a.size;
		sDmaCache[best].id = -1;
		sDmaCache[best].size = 0;
		return B_OK;
	}
	status_t status = dma_create(a, name, size);
	if (status != B_OK && sDmaCacheBytes != 0) {
		INFO("dma: freeing %" B_PRIuSIZE " KiB of parked stream areas and "
			"retrying %s\n", sDmaCacheBytes / 1024, name);
		dma_cache_flush();
		status = dma_create(a, name, size);
	}
	return status;
}


// Parks an area the VPU no longer uses (never call it for areas a wedged
// instance may still own), or frees it when the cache is full.
static void
dma_put(dma_area& a)
{
	if (a.id < 0)
		return;
	// A pool block goes straight back to the pool: the pool is the
	// reservation, and parking it would only hide it from the other
	// pool users (the DC8200 overlay).
	if (a.pooled) {
		dma_delete(a);
		return;
	}
	if (sDmaCacheBytes + a.size <= kDmaCacheMaxBytes) {
		for (uint32 i = 0; i < kDmaCacheSlots; i++) {
			if (sDmaCache[i].size == 0) {
				sDmaCache[i] = a;
				sDmaCacheBytes += a.size;
				a.id = -1;
				a.size = 0;
				return;
			}
		}
	}
	dma_delete(a);
}


// #pragma mark - commands


struct dma_area;


struct session {
	volatile uint32*	regs;
	flusher				flush;
	uint32				failReason;
	uint32				reasons;	// every interrupt reason seen
	uint32				flags;		// WAVE511_TF_*
	uint32				bsOptionSet;
	dma_area*			evict;		// kEvictBytes, for WAVE511_TF_EVICT_L2
	uint32				timeouts;	// DEC_PIC timeouts seen (version 3)
	bool				hevc;		// Beacon 0.7: W_HEVC_DEC instance
										// (zero-initialised = H.264)
};


static inline uint32
codec_mode(const session& s)
{
	return s.hevc ? W_HEVC_DEC : W_AVC_DEC;
}


static inline uint32
seq_change_mask(const session& s)
{
	return s.hevc ? SEQ_CHANGE_ENABLE_ALL_HEVC : SEQ_CHANGE_ENABLE_ALL_AVC;
}


static status_t
wait_busy(session& s)
{
	for (int waited = 0; waited < kBusyWaitUs; waited += 100) {
		if (rd(s.regs, W5_VPU_BUSY_STATUS) == 0)
			return B_OK;
		snooze(100);
	}
	ERROR("busy did not clear in %d ms (pc %#" B_PRIx32 ")\n",
		kBusyWaitUs / 1000, rd(s.regs, W5_VCPU_CUR_PC));
	return B_TIMED_OUT;
}


static void
issue(session& s, bool instance, uint32 command)
{
	if (instance) {
		wr(s.regs, W5_CMD_INSTANCE_INFO, (codec_mode(s) << 16)
			| (kInstanceId & 0xffff));
		wr(s.regs, W5_VPU_BUSY_STATUS, 1);
	}
	wr(s.regs, W5_COMMAND, command);
	wr(s.regs, W5_VPU_HOST_INT_REQ, 1);
}


static status_t
check_success(session& s, const char* what)
{
	if (rd(s.regs, W5_RET_SUCCESS) != 0)
		return B_OK;
	s.failReason = rd(s.regs, W5_RET_FAIL_REASON);
	ERROR("%s: firmware refused, fail reason %#" B_PRIx32 "\n", what,
		s.failReason);
	return B_ERROR;
}


static status_t
send_command(session& s, uint32 command, bool check, const char* what)
{
	issue(s, true, command);
	status_t status = wait_busy(s);
	if (status != B_OK) {
		ERROR("%s: timed out\n", what);
		return status;
	}
	return check ? check_success(s, what) : B_OK;
}


static status_t
send_query(session& s, bool instance, uint32 option, const char* what)
{
	wr(s.regs, W5_QUERY_OPTION, option);
	wr(s.regs, W5_VPU_BUSY_STATUS, 1);
	issue(s, instance, W5_QUERY);
	status_t status = wait_busy(s);
	if (status != B_OK) {
		ERROR("%s: query timed out\n", what);
		return status;
	}
	return check_success(s, what);
}


// Polls in place of the PLIC 13 handler (none is installed, see
// WAVE511-DECODE.md "Interrupts"). Mirrors the wave5 IRQ thread: read and
// clear the reason, then the per-instance done bit. Returns B_OK once `bit`
// was seen, B_DEV_NOT_READY on BSBUF_EMPTY and B_WOULD_BLOCK when neither
// came within `waitUs` (0 = look once).
static status_t
poll_interrupt(session& s, uint32 bit, bigtime_t waitUs)
{
	bigtime_t deadline = system_time() + waitUs;
	for (;;) {
		if (rd(s.regs, W5_VPU_VPU_INT_STS) != 0) {
			uint32 reason = rd(s.regs, W5_VPU_VINT_REASON);
			wr(s.regs, W5_VPU_VINT_REASON_CLR, reason);
			wr(s.regs, W5_VPU_VINT_CLEAR, 1);
			uint32 seqDone = rd(s.regs, W5_RET_SEQ_DONE_INSTANCE_INFO);
			uint32 cmdDone = rd(s.regs, W5_RET_QUEUE_CMD_DONE_INST);
			uint32 mask = 1u << kInstanceId;
			if ((reason & (1u << INT_WAVE5_INIT_SEQ)) != 0
				&& (seqDone & mask) != 0) {
				wr(s.regs, W5_RET_SEQ_DONE_INSTANCE_INFO, seqDone & ~mask);
			}
			if ((reason & (1u << INT_WAVE5_DEC_PIC)) != 0
				&& (cmdDone & mask) != 0) {
				wr(s.regs, W5_RET_QUEUE_CMD_DONE_INST, cmdDone & ~mask);
			}
			uint32 user = rd(s.regs, W5_VPU_VINT_REASON_USR);
			wr(s.regs, W5_VPU_VINT_REASON_USR, user & ~reason);

			s.reasons |= reason;
			if ((reason & (1u << bit)) != 0)
				return B_OK;
			if ((reason & (1u << INT_WAVE5_BSBUF_EMPTY)) != 0)
				return B_DEV_NOT_READY;
			continue;
		}
		if (system_time() >= deadline)
			return B_WOULD_BLOCK;
		snooze(200);
	}
}


// Blocking form for the one-shot test: up to kIrqWaitUs.
static status_t
wait_interrupt(session& s, uint32 bit, const char* what)
{
	status_t status = poll_interrupt(s, bit, kIrqWaitUs);
	if (status == B_DEV_NOT_READY) {
		INFO("%s: bitstream empty (reasons seen %#" B_PRIx32 ")\n", what,
			s.reasons);
	} else if (status == B_WOULD_BLOCK) {
		ERROR("%s: no interrupt bit %" B_PRIu32 " in %d ms (pc %#" B_PRIx32
			", seen %#" B_PRIx32 ")\n", what, bit, kIrqWaitUs / 1000,
			rd(s.regs, W5_VCPU_CUR_PC), s.reasons);
		status = B_TIMED_OUT;
	}
	return status;
}


static void
clear_stale_interrupts(session& s)
{
	if (rd(s.regs, W5_VPU_VPU_INT_STS) == 0)
		return;
	uint32 reason = rd(s.regs, W5_VPU_VINT_REASON);
	INFO("clearing stale interrupt reason %#" B_PRIx32 "\n", reason);
	wr(s.regs, W5_VPU_VINT_REASON_CLR, reason);
	wr(s.regs, W5_VPU_VINT_CLEAR, 1);
	wr(s.regs, W5_VPU_VINT_REASON_USR, 0);
}


static void
set_report_regs(session& s)
{
	wr(s.regs, W5_CMD_DEC_ADDR_REPORT_BASE, 0);
	wr(s.regs, W5_CMD_DEC_REPORT_SIZE, 0);
	wr(s.regs, W5_CMD_DEC_REPORT_PARAM, REPORT_PARAM_ENDIANNESS_BIG_ENDIAN);
}


static uint32
popcount32(uint32 v)
{
	uint32 n = 0;
	for (; v != 0; v &= v - 1)
		n++;
	return n;
}


// UPDATE_DISP_FLAG with explicit clear/set masks (wave5_dec_clr_disp_flag
// and wave5_dec_set_disp_flag do the same with one bit). `mask` gets
// W5_RET_DEC_DISP_IDC and `queue` W5_RET_QUEUE_STATUS after the query.
static status_t
update_disp(session& s, uint32 clr, uint32 set, uint32* mask, uint32* queue)
{
	wr(s.regs, W5_CMD_DEC_CLR_DISP_IDC, clr);
	wr(s.regs, W5_CMD_DEC_SET_DISP_IDC, set);
	status_t status = send_query(s, true, UPDATE_DISP_FLAG,
		"UPDATE_DISP_FLAG");
	if (mask != NULL)
		*mask = rd(s.regs, W5_RET_DEC_DISP_IDC);
	if (queue != NULL)
		*queue = rd(s.regs, W5_RET_QUEUE_STATUS);
	return status;
}


static uint32
query_rd_ptr(session& s, uint32 fallback)
{
	if (send_query(s, true, GET_BS_RD_PTR, "GET_BS_RD_PTR") != B_OK)
		return fallback;
	return rd(s.regs, W5_RET_QUERY_DEC_BS_RD_PTR);
}


// #pragma mark - bitstream ring


// Ring of `size` bytes at physical `start` (offset `off` in `area`). rd is
// where the VPU will read next, wr where the host writes next. rd == wr is
// empty, so the host never fills the last byte. eos is set once the whole
// user stream has been written.
struct bs_ring {
	dma_area*		area;
	size_t			off;
	uint32			start;
	uint32			size;
	uint32			rd;
	uint32			wr;
	const uint8*	user;		// user-space address
	uint32			userSize;
	uint32			userPos;
	bool			eos;
	uint32			refills;	// fill calls that copied something
	uint32			consumed;	// total bytes rd has advanced
	bool			streaming;	// fed by WAVE511_STREAM_FEED, not `user`
};


static void
ring_init(bs_ring& r, dma_area* area, size_t off, uint32 size,
	const void* user, uint32 userSize)
{
	r.area = area;
	r.off = off;
	r.start = (uint32)(area->phys + off);
	r.size = size;
	r.rd = r.start;
	r.wr = r.start;
	r.user = (const uint8*)user;
	r.userSize = userSize;
	r.userPos = 0;
	r.eos = false;
	r.refills = 0;
	r.consumed = 0;
	r.streaming = false;
}


static uint32
ring_free(const bs_ring& r)
{
	uint32 used = r.wr >= r.rd ? r.wr - r.rd : r.size - (r.rd - r.wr);
	return r.size - used - 1;
}


// Takes a read pointer from the firmware. Out-of-range values are ignored.
static void
ring_set_rd(bs_ring& r, uint32 rd)
{
	if (rd == r.start + r.size)
		rd = r.start;
	if (rd >= r.start && rd < r.start + r.size) {
		r.consumed += rd >= r.rd ? rd - r.rd : r.size - (r.rd - rd);
		r.rd = rd;
	}
}


// Copies as much of the user stream as fits, wrapping at the ring end, and
// flushes each written range for the VPU. Sets eos at the real end.
static status_t
ring_fill(session& s, bs_ring& r)
{
	if (r.streaming)
		return B_OK;	// stream_feed() writes the ring and sets eos
	bool copied = false;
	while (r.userPos < r.userSize) {
		uint32 avail = ring_free(r);
		if (avail == 0)
			break;
		uint32 toEnd = r.start + r.size - r.wr;
		uint32 chunk = r.userSize - r.userPos;
		if (chunk > avail)
			chunk = avail;
		if (chunk > toEnd)
			chunk = toEnd;
		if (chunk > kFeedChunk)
			chunk = kFeedChunk;
		size_t at = r.off + (r.wr - r.start);
		status_t status = user_memcpy(r.area->virt + at, r.user + r.userPos,
			chunk);
		if (status != B_OK)
			return status;
		flush_phys(s.flush, r.area->phys + at, chunk);
		r.userPos += chunk;
		r.wr += chunk;
		if (r.wr == r.start + r.size)
			r.wr = r.start;
		copied = true;
	}
	if (copied)
		r.refills++;
	r.eos = r.userPos == r.userSize;
	return B_OK;
}


static uint32
ring_bs_option(const session& s, const bs_ring& r)
{
	uint32 option = (r.eos ? BSOPTION_HIGHLIGHT_STREAM_END : 0)
		| s.bsOptionSet;
	if ((s.flags & WAVE511_TF_NO_EXPLICIT_END) == 0)
		option |= BSOPTION_ENABLE_EXPLICIT_END;
	return option;
}


// Pointers and options for INIT_SEQ and DEC_PIC. writeRd false leaves the
// firmware's read pointer alone (WAVE511_TF_NO_RD_REWRITE).
static void
ring_program(session& s, const bs_ring& r, bool writeRd = true)
{
	if (writeRd)
		wr(s.regs, W5_BS_RD_PTR, r.rd);
	wr(s.regs, W5_BS_WR_PTR, r.wr);
	wr(s.regs, W5_BS_OPTION, ring_bs_option(s, r));
}


// After BSBUF_EMPTY: refill and tell the firmware (wave5
// wave5_vpu_dec_set_bitstream_flag). Returns B_DEV_NOT_READY when there
// is nothing new to give and the end was already flagged.
static status_t
ring_refill_running(session& s, bs_ring& r)
{
	r.rd = query_rd_ptr(s, r.rd);
	ring_set_rd(r, r.rd);
	uint32 before = r.userPos;
	bool eosBefore = r.eos;
	status_t status = ring_fill(s, r);
	if (status != B_OK)
		return status;
	if (r.userPos == before && eosBefore)
		return B_DEV_NOT_READY;
	wr(s.regs, W5_BS_OPTION, ring_bs_option(s, r));
	wr(s.regs, W5_BS_WR_PTR, r.wr);
	return send_command(s, W5_UPDATE_BS, true, "UPDATE_BS");
}


// Waits for `bit`, refilling the ring on BSBUF_EMPTY.
static status_t
wait_interrupt_fed(session& s, bs_ring& r, uint32 bit, const char* what)
{
	for (int refill = 0; refill <= kMaxRefillsPerPicture; refill++) {
		status_t status = wait_interrupt(s, bit, what);
		if (status != B_DEV_NOT_READY)
			return status;
		status = ring_refill_running(s, r);
		if (status != B_OK) {
			ERROR("%s: bitstream empty and no more data (%s)\n", what,
				strerror(status));
			return status == B_DEV_NOT_READY ? B_BAD_DATA : status;
		}
	}
	ERROR("%s: more than %d refills\n", what, kMaxRefillsPerPicture);
	return B_TIMED_OUT;
}


// #pragma mark - diagnostics (version 2)


// Reads one word per cache line of `a`. Returns a sum so the loads stay.
static uint64
touch_lines(const dma_area& a, size_t size)
{
	uint64 sum = 0;
	const volatile uint64* p = (const volatile uint64*)a.virt;
	for (size_t off = 0; off < size; off += kCacheLine)
		sum += p[off / sizeof(uint64)];
	return sum;
}


// WAVE511_TF_EVICT_L2: streams kEvictBytes of clean memory through the L2
// so every other line, dirty ring data included, is written back.
static void
evict_l2(session& s)
{
	if (s.evict == NULL || s.evict->id < 0)
		return;
	io_fence();
	(void)touch_lines(*s.evict, s.evict->size);
	io_fence();
}


// Hex of `count` ring bytes starting `before` bytes ahead of physical `at`,
// as the CPU sees them after a Flush64 of that range.
static void
dump_ring_bytes(session& s, const bs_ring& r, uint32 at, uint32 before,
	uint32 count, char* out, size_t outSize)
{
	out[0] = '\0';
	size_t used = 0;
	uint32 pos = (at - r.start + r.size - (before % r.size)) % r.size;
	for (uint32 i = 0; i < count && used + 3 < outSize; i++) {
		uint32 off = (pos + i) % r.size;
		flush_phys(s.flush, r.area->phys + r.off + off, 1);
		used += snprintf(out + used, outSize - used, "%02x",
			r.area->virt[r.off + off]);
	}
}


// Hex of `count` user-stream bytes from `pos - before`.
static void
dump_user_bytes(const bs_ring& r, uint32 pos, uint32 before, uint32 count,
	char* out, size_t outSize)
{
	out[0] = '\0';
	uint32 from = pos >= before ? pos - before : 0;
	uint8 bytes[64];
	if (count > sizeof(bytes))
		count = sizeof(bytes);
	if (from >= r.userSize)
		return;
	if (count > r.userSize - from)
		count = r.userSize - from;
	if (user_memcpy(bytes, r.user + from, count) != B_OK)
		return;
	size_t used = 0;
	for (uint32 i = 0; i < count && used + 3 < outSize; i++)
		used += snprintf(out + used, outSize - used, "%02x", bytes[i]);
}


// Everything we can read after an interrupt timeout. Registers first, then
// one bounded query (it may itself time out if the firmware is stuck).
static void
dump_timeout(session& s, bs_ring& r, const char* what,
	wave511_decode_test* req)
{
	uint32 pc = rd(s.regs, W5_VCPU_CUR_PC);
	uint32 pc2 = rd(s.regs, W5_VCPU_CUR_PC);
	uint32 sts = rd(s.regs, W5_VPU_VPU_INT_STS);
	uint32 reason = rd(s.regs, W5_VPU_VINT_REASON);
	uint32 reasonUsr = rd(s.regs, W5_VPU_VINT_REASON_USR);
	uint32 busy = rd(s.regs, W5_VPU_BUSY_STATUS);
	uint32 success = rd(s.regs, W5_RET_SUCCESS);
	uint32 fail = rd(s.regs, W5_RET_FAIL_REASON);
	uint32 queue = rd(s.regs, W5_RET_QUEUE_STATUS);
	uint32 cmdDone = rd(s.regs, W5_RET_QUEUE_CMD_DONE_INST);
	uint32 seqDone = rd(s.regs, W5_RET_SEQ_DONE_INSTANCE_INFO);
	uint32 regRd = rd(s.regs, W5_BS_RD_PTR);
	uint32 regWr = rd(s.regs, W5_BS_WR_PTR);
	uint32 regOpt = rd(s.regs, W5_BS_OPTION);
	uint32 errInfo = rd(s.regs, W5_RET_DEC_ERR_INFO);
	uint32 warnInfo = rd(s.regs, W5_RET_DEC_WARN_INFO);
	ERROR("%s timeout dump: pc %#" B_PRIx32 " then %#" B_PRIx32
		" int_sts %#" B_PRIx32 " reason %#" B_PRIx32 " reason_usr %#"
		B_PRIx32 " busy %" B_PRIu32 " ret_success %" B_PRIu32
		" fail_reason %#" B_PRIx32 "\n", what, pc, pc2, sts, reason,
		reasonUsr, busy, success, fail);
	ERROR("%s timeout dump: queue %#" B_PRIx32 " cmd_done %#" B_PRIx32
		" seq_done %#" B_PRIx32 " err %#" B_PRIx32 " warn %#" B_PRIx32
		" reg rd %#" B_PRIx32 " wr %#" B_PRIx32 " opt %#" B_PRIx32
		" (reg window shared with other commands)\n", what, queue, cmdDone,
		seqDone, errInfo, warnInfo, regRd, regWr, regOpt);
	ERROR("%s timeout dump: host ring %#" B_PRIx32 "+%#" B_PRIx32
		" rd %#" B_PRIx32 " wr %#" B_PRIx32 " free %" B_PRIu32
		" consumed %" B_PRIu32 " (%#" B_PRIx32 ") fed %" B_PRIu32 " of %"
		B_PRIu32 " eos %d seen %#" B_PRIx32 "\n", what, r.start, r.size,
		r.rd, r.wr, ring_free(r), r.consumed, r.consumed, r.userPos,
		r.userSize, r.eos ? 1 : 0, s.reasons);
	req->timeout_pc = pc;
	req->timeout_reason = reason;

	char ringHex[80], userHex[80];
	dump_ring_bytes(s, r, r.rd, 16, 32, ringHex, sizeof(ringHex));
	dump_user_bytes(r, r.consumed, 16, 32, userHex, sizeof(userHex));
	ERROR("%s timeout dump: host rd-16 ring %s\n", what, ringHex);
	ERROR("%s timeout dump: host rd-16 clip %s%s\n", what, userHex,
		strcmp(ringHex, userHex) == 0 ? " (same)" : " (DIFFERENT)");

	if (busy == 0) {
		uint32 vpuRd = query_rd_ptr(s, 0);
		if (vpuRd >= r.start && vpuRd < r.start + r.size) {
			uint32 ahead = vpuRd >= r.rd ? vpuRd - r.rd
				: r.size - (r.rd - vpuRd);
			uint32 pos = r.consumed + ahead;
			dump_ring_bytes(s, r, vpuRd, 16, 32, ringHex, sizeof(ringHex));
			dump_user_bytes(r, pos, 16, 32, userHex, sizeof(userHex));
			ERROR("%s timeout dump: vpu rd %#" B_PRIx32 " = clip byte %"
				B_PRIu32 " (%#" B_PRIx32 ")\n", what, vpuRd, pos, pos);
			ERROR("%s timeout dump: vpu rd-16 ring %s\n", what, ringHex);
			ERROR("%s timeout dump: vpu rd-16 clip %s%s\n", what, userHex,
				strcmp(ringHex, userHex) == 0 ? " (same)" : " (DIFFERENT)");
		} else {
			ERROR("%s timeout dump: GET_BS_RD_PTR gave %#" B_PRIx32
				" (outside the ring)\n", what, vpuRd);
		}
	} else
		ERROR("%s timeout dump: busy, GET_BS_RD_PTR not sent\n", what);
}


// A DEC_PIC that was queued (W5_RET_QUEUE_STATUS instance count 1) but
// never started: the 2026-12-03 board runs showed the VPU idle, the read
// pointer exactly at the next access unit and the ring full of correct
// data. The firmware only dispatches a picture when it has a free frame
// buffer and room for its report, so this logs the display flags, the
// queue counts and the firmware's debug reason, then tries, in order:
// drain held reports, clear the display flags still set, clear every
// display flag. Each step waits for the interrupt again (bounded). Returns
// B_OK when the picture then completed.
static status_t
rescue_dec_pic(session& s, bs_ring& r, wave511_decode_test* req,
	uint32 fbCount, uint32 allMask)
{
	bool first = s.timeouts++ == 0;
	uint32 mask = 0, queue = 0;
	status_t status = update_disp(s, 0, 0, &mask, &queue);
	uint32 debugReason = 0xffffffffu;
	if (send_query(s, true, GET_DEBUG_INFO, "GET_DEBUG_INFO") == B_OK)
		debugReason = rd(s.regs, W5_RET_QUERY_DEBUG_PRI_REASON);
	uint32 gdiCtrl = rd(s.regs, W5_GDI_BUS_CTRL);
	uint32 gdiStatus = rd(s.regs, W5_GDI_BUS_STATUS);
	ERROR("rescue: display flags %#" B_PRIx32 " of %#" B_PRIx32
		" (query %s), queue %#" B_PRIx32 " (instance %" B_PRIu32
		", reports %" B_PRIu32 "), debug reason %#" B_PRIx32
		", gdi ctrl %#" B_PRIx32 " status %#" B_PRIx32 "\n", mask, allMask,
		strerror(status), queue, (queue >> 16) & 0xff, queue & 0xffff,
		debugReason, gdiCtrl, gdiStatus);
	if (first) {
		req->timeout_disp_idc = mask;
		req->timeout_queue = queue;
		req->timeout_debug = debugReason;
	}
	if ((s.flags & WAVE511_TF_NO_RESCUE) != 0)
		return B_TIMED_OUT;

	// 1. Reports the firmware still holds.
	uint32 reports = queue & 0xffff;
	if (reports > 0 && reports <= 4) {
		for (uint32 i = 0; i < reports; i++) {
			set_report_regs(s);
			if (send_query(s, true, GET_RESULT, "rescue GET_RESULT") != B_OK)
				break;
			int32 decoded = (int32)rd(s.regs, W5_RET_DEC_DECODED_INDEX);
			int32 display = (int32)rd(s.regs, W5_RET_DEC_DISPLAY_INDEX);
			ERROR("rescue: held report %" B_PRIu32 ": decoded %" B_PRId32
				" display %" B_PRId32 "\n", i, decoded, display);
			if (display >= 0 && (uint32)display < fbCount)
				update_disp(s, 1u << display, 0, NULL, NULL);
		}
		if (wait_interrupt_fed(s, r, INT_WAVE5_DEC_PIC, "rescue report")
				== B_OK) {
			ERROR("rescue: picture started after draining reports\n");
			req->rescue_kinds |= WAVE511_RESCUE_REPORT;
			return B_OK;
		}
	}

	// 2. Display flags still set.
	if ((mask & allMask) != 0) {
		update_disp(s, mask & allMask, 0, &mask, NULL);
		if (wait_interrupt_fed(s, r, INT_WAVE5_DEC_PIC, "rescue disp")
				== B_OK) {
			ERROR("rescue: picture started after clearing display flags"
				" (now %#" B_PRIx32 ")\n", mask);
			req->rescue_kinds |= WAVE511_RESCUE_DISP;
			return B_OK;
		}
	}

	// 3. Every display flag, whatever the firmware reported.
	update_disp(s, allMask, 0, &mask, NULL);
	if (wait_interrupt_fed(s, r, INT_WAVE5_DEC_PIC, "rescue all disp")
			== B_OK) {
		ERROR("rescue: picture started after clearing every display flag"
			" (now %#" B_PRIx32 ")\n", mask);
		req->rescue_kinds |= WAVE511_RESCUE_ALL_DISP;
		return B_OK;
	}
	ERROR("rescue: no step started the picture (display flags now %#"
		B_PRIx32 ")\n", mask);
	return B_TIMED_OUT;
}


static uint32
elapsed_read_us(const dma_area& a, size_t size, uint64* sum)
{
	bigtime_t best = B_INFINITE_TIMEOUT;
	*sum = 0;
	// One pass only: a second pass would find the lines cached again.
	bigtime_t t0 = system_time();
	io_fence();
	*sum += touch_lines(a, size);
	io_fence();
	bigtime_t t1 = system_time();
	if (t1 - t0 < best)
		best = t1 - t0;
	return (uint32)best;
}


// WAVE511_TF_SELFTEST. CPU only; no device reads this memory. It answers
// one question: does a Flush64 store take a line out of the L2? A read of
// 1 MiB is timed (a) with the lines cached, (b) right after Flush64 of
// every line, (c) after 4 MiB of other memory went through the L2. If (b)
// is close to (c) and well above (a), Flush64 evicts. If (b) is close to
// (a), Flush64 left the lines in the cache and DMA coherence by Flush64
// is not working. The pattern check shows the flush kept the data (the
// write-back half). It does not prove the VPU sees the data.
static status_t
cache_selftest(session& s, wave511_decode_test* req)
{
	dma_area t = { -1, NULL, 0, 0, 0 };
	dma_area e = { -1, NULL, 0, 0, 0 };
	status_t status = dma_create(t, "wave511 selftest", kSelfTestBytes);
	if (status == B_OK)
		status = dma_create(e, "wave511 selftest evict", kEvictBytes);
	if (status != B_OK) {
		dma_delete(t);
		dma_delete(e);
		return status;
	}
	memset(e.virt, 0, e.size);
	uint64* words = (uint64*)t.virt;
	size_t count = t.size / sizeof(uint64);
	for (size_t i = 0; i < count; i++)
		words[i] = 0x5110000000000000ULL ^ (i * 0x9e3779b97f4a7c15ULL);

	uint64 sum = 0;
	(void)elapsed_read_us(t, t.size, &sum);			// make sure it is cached
	uint32 warm = elapsed_read_us(t, t.size, &sum);
	flush_phys(s.flush, t.phys, t.size);
	uint32 flushed = elapsed_read_us(t, t.size, &sum);
	(void)elapsed_read_us(t, t.size, &sum);			// cached again
	(void)touch_lines(e, e.size);
	uint32 evicted = elapsed_read_us(t, t.size, &sum);

	bool ok = true;
	flush_phys(s.flush, t.phys, t.size);
	for (size_t i = 0; i < count; i++) {
		if (words[i] != (0x5110000000000000ULL ^ (i * 0x9e3779b97f4a7c15ULL))) {
			ok = false;
			break;
		}
	}
	req->st_warm_us = warm;
	req->st_flushed_us = flushed;
	req->st_evicted_us = evicted;
	req->st_data_ok = ok ? 1 : 0;
	INFO("cache selftest (1 MiB read): cached %" B_PRIu32 " us, after"
		" Flush64 %" B_PRIu32 " us, after 4 MiB eviction %" B_PRIu32
		" us, data %s (sum %#" B_PRIx64 ")\n", warm, flushed, evicted,
		ok ? "kept" : "CHANGED", sum);
	dma_delete(t);
	dma_delete(e);
	return B_OK;
}


// #pragma mark - frame buffers


struct frame {
	uint32	y;
	uint32	cb;
	uint32	cr;		// linear only
	uint32	fbcY;	// compressed only
	uint32	fbcC;
	uint32	mv;
};


// One SET_FB pass, eight buffers per command, as wave5 does.

// Highest non-zero byte + 1 in [off, off + size) of a DMA area, as the CPU
// sees it after Flush64 drops the lines (the buffer was zeroed and flushed
// before the VPU got it). 0 means the VPU never wrote there. Version 4
// diagnosis of the task-buffer budget.
static size_t
dma_high_water(const session& s, const dma_area& a, size_t off, size_t size)
{
	if (a.id < 0 || a.virt == NULL || off >= a.size || size == 0)
		return 0;
	if (size > a.size - off)
		size = a.size - off;
	flush_phys(s.flush, a.phys + off, size);
	const uint8* base = a.virt + off;
	size_t end = size & ~(size_t)7;
	while (end >= 4096) {
		const uint64* page = (const uint64*)(base + end - 4096);
		bool any = false;
		for (size_t i = 0; i < 4096 / 8; i++) {
			if (page[i] != 0) {
				any = true;
				break;
			}
		}
		if (any)
			break;
		end -= 4096;
	}
	while (end > 0 && base[end - 1] == 0)
		end--;
	return end;
}


struct task_layout {
	size_t	off;
	size_t	size;
	size_t	vlc;
	size_t	param;
	uint32	vlcNum;
	uint32	cqDepth;
};


static void
log_task_water(const session& s, const dma_area& b, const task_layout& t,
	const dma_area& a, size_t workOff, size_t workSize, const char* when,
	wave511_decode_test* req)
{
	size_t total = dma_high_water(s, b, t.off, t.size);
	size_t work = dma_high_water(s, a, workOff, workSize);
	req->task_hw = (uint32)total;
	req->work_hw = (uint32)work;
	INFO("%s: task buffer %" B_PRIuSIZE " bytes, written up to %" B_PRIuSIZE
		"; work %" B_PRIuSIZE " bytes, written up to %" B_PRIuSIZE "\n", when,
		t.size, total, workSize, work);
	// Per region, in the order wave5 sizes them: VLC buffers, then one
	// param buffer per command-queue slot. The firmware's real layout is
	// not documented; the split shows where the writes stop.
	size_t pos = 0;
	for (uint32 i = 0; i < t.vlcNum + t.cqDepth
			&& pos < t.size; i++) {
		size_t len = i < t.vlcNum ? t.vlc : t.param;
		if (len == 0)
			break;
		if (len > t.size - pos)
			len = t.size - pos;
		size_t hw = dma_high_water(s, b, t.off + pos, len);
		INFO("%s:   %s %" B_PRIu32 " at +%#" B_PRIxSIZE " size %#" B_PRIxSIZE
			" written up to +%#" B_PRIxSIZE "\n", when,
			i < t.vlcNum ? "vlc" : "param",
			i < t.vlcNum ? i : i - t.vlcNum, pos, len, hw);
		pos += len;
	}
	if (pos < t.size) {
		size_t hw = dma_high_water(s, b, t.off + pos, t.size - pos);
		INFO("%s:   tail at +%#" B_PRIxSIZE " size %#" B_PRIxSIZE
			" written up to +%#" B_PRIxSIZE "\n", when, pos, t.size - pos, hw);
	}
}

static status_t
register_frames(session& s, const frame* frames, uint32 count, bool linear,
	uint32 picSize, uint32 stride)
{
	// bwb, pixel order 1, right-justified, 8-bit, 4:2:0, no NV21, planar
	// Cb/Cr for the linear (display) buffers.
	uint32 info = ((linear ? 1u : 0u) << 28) | (1u << 23) | stride;
	wr(s.regs, W5_PIC_SIZE, picSize);
	wr(s.regs, W5_COMMON_PIC_INFO, info);

	uint32 chunks = (count + 7) / 8;
	uint32 remain = count;
	for (uint32 j = 0; j < chunks; j++) {
		wr(s.regs, W5_SFB_OPTION,
			((j == chunks - 1) ? 1u << 4 : 0) | ((j == 0) ? 1u << 3 : 0));
		uint32 start = j * 8;
		uint32 n = remain >= 8 ? 8 : remain;
		wr(s.regs, W5_SET_FB_NUM, (start << 8) | (start + n - 1));
		for (uint32 i = 0; i < n; i++) {
			const frame& f = frames[start + i];
			wr(s.regs, W5_ADDR_LUMA_BASE0 + (i << 4), f.y);
			wr(s.regs, W5_ADDR_CB_BASE0 + (i << 4), f.cb);
			if (linear) {
				wr(s.regs, W5_ADDR_CR_BASE0 + (i << 4), f.cr);
				wr(s.regs, W5_ADDR_FBC_C_OFFSET0 + (i << 4), 0);
				wr(s.regs, W5_ADDR_MV_COL0 + (i << 2), 0);
			} else {
				wr(s.regs, W5_ADDR_FBC_Y_OFFSET0 + (i << 4), f.fbcY);
				wr(s.regs, W5_ADDR_FBC_C_OFFSET0 + (i << 4), f.fbcC);
				wr(s.regs, W5_ADDR_MV_COL0 + (i << 2), f.mv);
			}
		}
		remain -= n;
		status_t status = send_command(s, W5_SET_FB, false, "SET_FB");
		if (status != B_OK)
			return status;
	}
	return check_success(s, linear ? "SET_FB linear" : "SET_FB compressed");
}


static uint32
fnv1a(const uint8* base, uint32 stride, uint32 width, uint32 height,
	bool* untouched)
{
	uint32 hash = 0x811c9dc5u;
	bool same = true;
	for (uint32 y = 0; y < height; y++) {
		const uint8* row = base + (size_t)y * stride;
		for (uint32 x = 0; x < width; x++) {
			hash = (hash ^ row[x]) * 0x01000193u;
			if (row[x] != kFillByte)
				same = false;
		}
	}
	*untouched = same;
	return hash;
}


// #pragma mark - public


status_t
wave511_get_info(wave511_info* info)
{
	memset(info, 0, sizeof(*info));
	info->version = WAVE511_IOCTL_VERSION;
	info->min_version = WAVE511_IOCTL_MIN_VERSION;
	info->features = WAVE511_FEATURE_FRAME_PLANES
		| WAVE511_FEATURE_SEEK_KEEPS_RING | WAVE511_FEATURE_PTS_BACKPRESSURE
		| WAVE511_FEATURE_RECOVER;
	info->firmware_running = wave511_firmware_running() ? 1 : 0;
	if (!info->firmware_running)
		return B_OK;

	void* mapped = NULL;
	area_id area = map_physical_memory("wave511 info", kDecoderPhys,
		kDecoderSize, B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA, &mapped);
	if (area < 0)
		return area;
	volatile uint32* regs = (volatile uint32*)mapped;
	info->product_code = rd(regs, W5_PRODUCT_NUMBER);
	info->vcpu_pc = rd(regs, W5_VCPU_CUR_PC);
	delete_area(area);
	return B_OK;
}


status_t
wave511_run_decode_test(wave511_decode_test* req)
{
	req->stage = WAVE511_STAGE_CHECK;
	req->status = B_OK;
	req->fail_reason = 0;
	req->frames_decoded = 0;
	req->frames_displayed = 0;
	req->first_y_fnv1a = 0;
	req->first_y_untouched = 0;
	req->decode_usecs = 0;
	req->consumed_bytes = 0;
	req->fills = 0;
	req->timeout_pc = 0;
	req->timeout_reason = 0;
	req->st_warm_us = req->st_flushed_us = req->st_evicted_us = 0;
	req->st_data_ok = 0;
	req->rescues = 0;
	req->rescue_kinds = 0;
	req->disp_leak_max = 0;
	req->report_max = 0;
	req->timeout_disp_idc = 0;
	req->timeout_queue = 0;
	req->timeout_debug = 0;
	req->task_bytes = 0;
	req->vlc_bytes = 0;
	req->param_bytes = 0;
	req->task_hw = 0;
	req->work_hw = 0;

	uint32 cqDepth = req->cq_depth != 0 ? req->cq_depth : kDefaultCqDepth;
	uint32 ringKib = req->ring_kib != 0 ? req->ring_kib : kRingBytes / 1024;
	uint32 workKib = req->work_kib != 0 ? req->work_kib
		: WAVE521DEC_WORKBUF_SIZE / 1024;
	if (ringKib < kMinRingKib || ringKib > kMaxRingKib
		|| workKib < kMinWorkKib || workKib > kMaxWorkKib
		|| req->extra_fb > kMaxExtraFb
		|| (req->task_pct != 0 && (req->task_pct < kMinTaskPct
			|| req->task_pct > kMaxTaskPct))
		|| req->vlc_num > kMaxVlcNum
		|| req->cq_depth > kMaxCqDepth
		|| (req->bs_option_set & (BSOPTION_ENABLE_EXPLICIT_END
			| BSOPTION_HIGHLIGHT_STREAM_END)) != 0) {
		ERROR("decode test: ring %" B_PRIu32 " KiB / work %" B_PRIu32
			" KiB / bs option %#" B_PRIx32 " out of range\n", ringKib,
			workKib, req->bs_option_set);
		return req->status = B_BAD_VALUE;
	}
	const size_t ringBytes = (size_t)ringKib * 1024;
	const size_t workBytes = (size_t)workKib * 1024;

	// The one-shot test struct is unchanged since version 5.
	if (req->version < 5 || req->version > WAVE511_IOCTL_VERSION
		|| req->stream == NULL
		|| req->stream_size == 0 || req->stream_size > kMaxStream
		|| !IS_USER_ADDRESS(req->stream)
		|| req->display_width == 0 || req->display_height == 0
		|| req->display_width > kMaxPicDim
		|| req->display_height > kMaxPicDim
		|| (req->y_out != NULL && (!IS_USER_ADDRESS(req->y_out)
			|| req->y_out_size
				< req->display_width * req->display_height))) {
		return req->status = B_BAD_VALUE;
	}
	if (!wave511_firmware_running()) {
		ERROR("decode test: firmware is not running\n");
		return req->status = B_NOT_ALLOWED;
	}
	if (atomic_test_and_set(&sDecodeBusy, 1, 0) != 0)
		return req->status = B_BUSY;

	session s;
	s.regs = NULL;
	s.flush.area = -1;
	s.flush.flush64 = NULL;
	s.failReason = 0;
	s.reasons = 0;
	s.flags = req->flags;
	s.bsOptionSet = req->bs_option_set;
	s.evict = NULL;
	s.timeouts = 0;
	dma_area evictArea = { -1, NULL, 0, 0, 0 };

	area_id regsArea = -1;
	dma_area a = { -1, NULL, 0, 0, 0 };	// stream + work
	dma_area b = { -1, NULL, 0, 0, 0 };	// task + frames
	task_layout task = { 0, 0, 0, 0, VLC_BUF_NUM, kDefaultCqDepth };
	size_t workOffKeep = 0;
	bool waterLogged = false;
	bool instanceOpen = false;
	bool keepDma = false;
	status_t status;
	bs_ring ring;
	memset(&ring, 0, sizeof(ring));
	uint32 picW = 0, picH = 0, minFb = 0, vlcSize = 0, paramSize = 0;
	frame linear[kMaxFbs];
	frame compressed[kMaxFbs];
	size_t linearOffset[kMaxFbs];
	uint32 fbCount = 0, stride = 0, linearH = 0, allMask = 0;
	size_t taskOff = 0, taskSize = 0;
	bigtime_t decodeStart = 0;

	{
		void* mapped = NULL;
		regsArea = map_physical_memory("wave511 decode regs", kDecoderPhys,
			kDecoderSize, B_ANY_KERNEL_ADDRESS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &mapped);
		if (regsArea < 0) {
			status = regsArea;
			goto out;
		}
		s.regs = (volatile uint32*)mapped;

		mapped = NULL;
		s.flush.area = map_physical_memory("wave511 decode ccache",
			kCcachePhys, B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &mapped);
		if (s.flush.area < 0) {
			status = s.flush.area;
			goto out;
		}
		s.flush.flush64 = (volatile uint64*)((addr_t)mapped + kFlush64Offset);
	}

	if (rd(s.regs, W5_PRODUCT_NUMBER) != kWave511Code
		|| rd(s.regs, W5_VCPU_CUR_PC) == 0) {
		ERROR("decode test: product %#" B_PRIx32 " pc %#" B_PRIx32 "\n",
			rd(s.regs, W5_PRODUCT_NUMBER), rd(s.regs, W5_VCPU_CUR_PC));
		status = B_NOT_ALLOWED;
		goto out;
	}

	if (s.flags != 0 || s.bsOptionSet != 0 || req->ring_kib != 0
		|| req->work_kib != 0) {
		INFO("decode test options: flags %#" B_PRIx32 " ring %" B_PRIu32
			" KiB work %" B_PRIu32 " KiB bs option set %#" B_PRIx32 "\n",
			s.flags, ringKib, workKib, s.bsOptionSet);
	}
	if ((s.flags & WAVE511_TF_SELFTEST) != 0) {
		status = cache_selftest(s, req);
		if (status != B_OK)
			ERROR("cache selftest: %s\n", strerror(status));
	}
	if ((s.flags & WAVE511_TF_EVICT_L2) != 0) {
		status = dma_create(evictArea, "wave511 evict", kEvictBytes);
		if (status != B_OK)
			goto out;
		memset(evictArea.virt, 0, evictArea.size);
		flush_phys(s.flush, evictArea.phys, evictArea.size);
		s.evict = &evictArea;
	}

	clear_stale_interrupts(s);
	wr(s.regs, W5_VPU_VINT_ENABLE, (1u << INT_WAVE5_INIT_SEQ)
		| (1u << INT_WAVE5_DEC_PIC) | (1u << INT_WAVE5_BSBUF_EMPTY));

	// GET_VPU_INFO: proves the firmware answers a query at all.
	req->stage = WAVE511_STAGE_VPU_INFO;
	status = send_query(s, false, GET_VPU_INFO, "GET_VPU_INFO");
	if (status != B_OK)
		goto out;
	req->fw_version = rd(s.regs, W5_RET_FW_VERSION);
	req->product_name = rd(s.regs, W5_RET_PRODUCT_NAME);
	INFO("vpu info: product name %c%c%c%c fw version %#" B_PRIx32 "\n",
		(char)(req->product_name >> 24), (char)(req->product_name >> 16),
		(char)(req->product_name >> 8), (char)req->product_name,
		req->fw_version);

	// Bitstream ring, then the work buffer. The clip is fed from user
	// memory as the VPU's read pointer moves.
	req->stage = WAVE511_STAGE_ALLOC;
	{
		size_t streamBytes = ringBytes;
		status = dma_create(a, "wave511 ring+work",
			streamBytes + workBytes + B_PAGE_SIZE);
		if (status != B_OK)
			goto out;
		size_t streamOff = dma_take(a, streamBytes);
		size_t workOff = dma_take(a, workBytes);
		workOffKeep = workOff;
		memset(a.virt, 0, a.size);
		flush_phys(s.flush, a.phys, a.size);
		ring_init(ring, &a, streamOff, (uint32)streamBytes, req->stream,
			req->stream_size);
		status = ring_fill(s, ring);
		if (status != B_OK)
			goto out;
		uint32 streamStart = ring.start;

		// CREATE_INSTANCE
		req->stage = WAVE511_STAGE_CREATE;
		wr(s.regs, W5_CMD_DEC_VCORE_INFO, 1);
		wr(s.regs, W5_ADDR_WORK_BASE, (uint32)(a.phys + workOff));
		wr(s.regs, W5_WORK_SIZE, (uint32)workBytes);
		wr(s.regs, W5_CMD_ADDR_SEC_AXI, kSecAxiBase);
		wr(s.regs, W5_CMD_SEC_AXI_SIZE,
			(s.flags & WAVE511_TF_SECAXI_ZERO) != 0 ? 0 : kSecAxiSize);
		wr(s.regs, W5_CMD_DEC_BS_START_ADDR, streamStart);
		wr(s.regs, W5_CMD_DEC_BS_SIZE, (uint32)streamBytes);
		wr(s.regs, W5_CMD_BS_PARAM, BITSTREAM_ENDIANNESS_BIG_ENDIAN);
		wr(s.regs, W5_CMD_EXT_ADDR, 0);
		wr(s.regs, W5_CMD_NUM_CQ_DEPTH_M1, cqDepth - 1);
	}
	status = send_command(s, W5_CREATE_INSTANCE, true, "CREATE_INSTANCE");
	if (status != B_OK) {
		// A timeout means the firmware may still own the work buffer.
		keepDma = status == B_TIMED_OUT;
		goto out;
	}
	instanceOpen = true;
	INFO("instance %" B_PRIu32 " open, stream %" B_PRIu32 " bytes, ring %"
		B_PRIu32 " bytes at %#" B_PRIx32 ", first fill %" B_PRIu32
		"%s\n", kInstanceId, req->stream_size, ring.size, ring.start,
		ring.userPos, ring.eos ? " (whole clip, end flagged)" : "");

	// INIT_SEQ. The end is flagged only once the whole clip is in.
	req->stage = WAVE511_STAGE_INIT_SEQ;
	ring_program(s, ring);
	wr(s.regs, W5_COMMAND_OPTION, INIT_SEQ_NORMAL);
	wr(s.regs, W5_CMD_DEC_USER_MASK, 0);
	status = send_command(s, W5_INIT_SEQ, true, "INIT_SEQ");
	if (status != B_OK)
		goto out;
	status = wait_interrupt_fed(s, ring, INT_WAVE5_INIT_SEQ, "INIT_SEQ");
	if (status == B_TIMED_OUT)
		dump_timeout(s, ring, "INIT_SEQ", req);
	if (status != B_OK)
		goto out;

	req->stage = WAVE511_STAGE_SEQ_RESULT;
	set_report_regs(s);
	status = send_query(s, true, GET_RESULT, "INIT_SEQ GET_RESULT");
	if (status != B_OK)
		goto out;
	{
		uint32 ok = rd(s.regs, W5_RET_DEC_DECODING_SUCCESS);
		uint32 size = rd(s.regs, W5_RET_DEC_PIC_SIZE);
		picW = size >> 16;
		picH = size & 0xffff;
		minFb = rd(s.regs, W5_RET_DEC_NUM_REQUIRED_FB);
		vlcSize = rd(s.regs, W5_RET_VLC_BUF_SIZE);
		paramSize = rd(s.regs, W5_RET_PARAM_BUF_SIZE);
		uint32 lr = rd(s.regs, W5_RET_DEC_CROP_LEFT_RIGHT);
		uint32 tb = rd(s.regs, W5_RET_DEC_CROP_TOP_BOTTOM);
		uint32 seqParam = rd(s.regs, W5_RET_DEC_SEQ_PARAM);
		req->pic_width = picW;
		req->pic_height = picH;
		req->min_fb = minFb;
		INFO("seq: success %" B_PRIu32 " %" B_PRIu32 "x%" B_PRIu32
			" min fb %" B_PRIu32 " crop l%" B_PRIu32 " r%" B_PRIu32
			" t%" B_PRIu32 " b%" B_PRIu32 " profile %" B_PRIu32
			" vlc %" B_PRIu32 " param %" B_PRIu32 "\n", ok, picW, picH,
			minFb, lr >> 16, lr & 0xffff, tb >> 16, tb & 0xffff,
			(seqParam >> 24) & 0x7f, vlcSize, paramSize);
		if (ok != 1) {
			s.failReason = rd(s.regs, W5_RET_DEC_ERR_INFO);
			ERROR("INIT_SEQ: error info %#" B_PRIx32 " warn %#" B_PRIx32
				"\n", s.failReason, rd(s.regs, W5_RET_DEC_WARN_INFO));
			status = B_BAD_DATA;
			goto out;
		}
		if (picW == 0 || picH == 0 || picW > kMaxPicDim
			|| picH > kMaxPicDim || minFb == 0
			|| minFb + 1 + req->extra_fb > kMaxFbs) {
			status = B_BAD_DATA;
			goto out;
		}
	}
	ring_set_rd(ring, query_rd_ptr(s, ring.rd));

	// Frame buffers, sized the way wave5_prepare_fb sizes them for an
	// 8-bit stream: compressed reference buffers stride = width rounded
	// to 32, height rounded to 16 then 32; linear YUV420 planar display
	// buffers of the same count.
	req->stage = WAVE511_STAGE_SET_FB;
	{
		fbCount = minFb + 1 + req->extra_fb;
		allMask = fbCount >= 32 ? 0xffffffffu : (1u << fbCount) - 1;
		stride = align_up(picW, 32);
		linearH = align_up(picH, 16);
		uint32 fbH = align_up(linearH, 32);
		size_t cLuma = (size_t)stride * fbH;
		size_t cChroma = (size_t)align_up(stride / 2, 16) * fbH;
		size_t lLuma = (size_t)stride * linearH;
		size_t lChroma = lLuma / 4;
		size_t mvSize = ((((size_t)align_up(picW, 256) / 16)
			* (align_up(picH, 16) / 16)) + 16) * 80;
		mvSize = align_up(align_up((uint32)mvSize, 16), BUFFER_MARGIN)
			+ BUFFER_MARGIN;
		size_t fbcYSize = (size_t)align_up(picH, 64) * align_up(picW, 256)
			/ 32;
		fbcYSize = align_up(align_up((uint32)fbcYSize, 16), BUFFER_MARGIN)
			+ BUFFER_MARGIN;
		size_t fbcCSize = (size_t)align_up(picH, 64)
			* align_up(picW / 2, 256) / 32;
		fbcCSize = align_up(align_up((uint32)fbcCSize, 16), BUFFER_MARGIN)
			+ BUFFER_MARGIN;
		task.vlcNum = req->vlc_num != 0 ? req->vlc_num : VLC_BUF_NUM;
		task.cqDepth = cqDepth;
		taskSize = (size_t)vlcSize * task.vlcNum
			+ (size_t)paramSize * cqDepth;
		if (req->task_pct != 0)
			taskSize = taskSize / 100 * req->task_pct;
		taskSize = (taskSize + 15) & ~(size_t)15;
		if (taskSize == 0)
			taskSize = B_PAGE_SIZE;
		task.size = taskSize;
		task.vlc = vlcSize;
		task.param = paramSize;
		req->task_bytes = (uint32)taskSize;
		req->vlc_bytes = vlcSize;
		req->param_bytes = paramSize;
		INFO("task buffer %" B_PRIuSIZE " bytes: vlc %" B_PRIu32 " x %"
			B_PRIu32 " + param %" B_PRIu32 " x %" B_PRIu32 " at %" B_PRIu32
			"%%\n", taskSize, vlcSize, task.vlcNum, paramSize,
			cqDepth,
			req->task_pct != 0 ? req->task_pct : 100);

		size_t perFrame = align_up((uint32)(cLuma + cChroma), 4096)
			+ align_up((uint32)(lLuma + 2 * lChroma), 4096)
			+ mvSize + fbcYSize + fbcCSize + 4 * 4096;
		status = dma_create(b, "wave511 frames",
			align_up((uint32)taskSize, 4096) + perFrame * fbCount);
		if (status != B_OK)
			goto out;
		taskOff = dma_take(b, taskSize);
		task.off = taskOff;
		for (uint32 i = 0; i < fbCount; i++) {
			size_t c = dma_take(b, cLuma + cChroma);
			size_t l = dma_take(b, lLuma + 2 * lChroma);
			size_t mv = dma_take(b, mvSize);
			size_t fy = dma_take(b, fbcYSize);
			size_t fc = dma_take(b, fbcCSize);
			if (c == (size_t)-1 || l == (size_t)-1 || mv == (size_t)-1
				|| fy == (size_t)-1 || fc == (size_t)-1) {
				status = B_NO_MEMORY;
				goto out;
			}
			compressed[i].y = (uint32)(b.phys + c);
			compressed[i].cb = (uint32)(b.phys + c + cLuma);
			compressed[i].cr = 0;
			compressed[i].fbcY = (uint32)(b.phys + fy);
			compressed[i].fbcC = (uint32)(b.phys + fc);
			compressed[i].mv = (uint32)(b.phys + mv);
			linear[i].y = (uint32)(b.phys + l);
			linear[i].cb = (uint32)(b.phys + l + lLuma);
			linear[i].cr = (uint32)(b.phys + l + lLuma + lChroma);
			linear[i].fbcY = linear[i].fbcC = linear[i].mv = 0;
			linearOffset[i] = l;
		}
		memset(b.virt, 0, b.size);
		// Fill the display luma so an untouched buffer is visible.
		for (uint32 i = 0; i < fbCount; i++)
			memset(b.virt + linearOffset[i], kFillByte, lLuma);
		flush_phys(s.flush, b.phys, b.size);
	}
	{
		uint32 picSize = (picW << 16) | picH;
		status = register_frames(s, linear, fbCount, true, picSize, stride);
		if (status == B_OK) {
			// wave5 writes the task buffer in the compressed pass only.
			wr(s.regs, W5_CMD_SET_FB_ADDR_TASK_BUF,
				(uint32)(b.phys + taskOff));
			wr(s.regs, W5_CMD_SET_FB_TASK_BUF_SIZE, (uint32)taskSize);
			status = register_frames(s, compressed, fbCount, false, picSize,
				stride);
		}
		if (status != B_OK) {
			keepDma = status == B_TIMED_OUT;
			goto out;
		}
	}
	INFO("registered %" B_PRIu32 " linear + %" B_PRIu32 " compressed"
		" buffers, stride %" B_PRIu32 "\n", fbCount, fbCount, stride);

	// DEC_PIC until the firmware reports the end of the sequence.
	req->stage = WAVE511_STAGE_DEC_PIC;
	decodeStart = system_time();
	for (uint32 call = 0; call < kMaxDecodeCalls
			&& req->frames_decoded < req->max_frames; call++) {
		status = ring_fill(s, ring);
		if (status != B_OK)
			goto out;
		if ((s.flags & WAVE511_TF_FLUSH_RING) != 0)
			flush_phys(s.flush, a.phys + ring.off, ring.size);
		if ((s.flags & WAVE511_TF_FLUSH_FRAMES) != 0)
			flush_phys(s.flush, b.phys, b.size);
		if ((s.flags & WAVE511_TF_EVICT_L2) != 0)
			evict_l2(s);
		ring_program(s, ring, (s.flags & WAVE511_TF_NO_RD_REWRITE) == 0);
		wr(s.regs, W5_USE_SEC_AXI, 0);
		wr(s.regs, W5_CMD_DEC_USER_MASK, 0);
		wr(s.regs, W5_COMMAND_OPTION, DEC_PIC_NORMAL);
		wr(s.regs, W5_CMD_DEC_TEMPORAL_ID_PLUS1, 0);
		wr(s.regs, W5_CMD_SEQ_CHANGE_ENABLE_FLAG, seq_change_mask(s));
		wr(s.regs, W5_CMD_DEC_FORCE_FB_LATENCY_PLUS1, 0);
		status = send_command(s, W5_DEC_ENC_PIC, true, "DEC_PIC");
		if (status != B_OK) {
			keepDma = status == B_TIMED_OUT;
			goto out;
		}
		uint32 queueSent = rd(s.regs, W5_RET_QUEUE_STATUS);
		status = wait_interrupt_fed(s, ring, INT_WAVE5_DEC_PIC, "DEC_PIC");
		if (status == B_TIMED_OUT) {
			ERROR("DEC_PIC call %" B_PRIu32 " (decoded so far %" B_PRIu32
				")\n", call, req->frames_decoded);
			dump_timeout(s, ring, "DEC_PIC", req);
			if (!waterLogged) {
				log_task_water(s, b, task, a, workOffKeep, workBytes,
					"timeout", req);
				waterLogged = true;
			}
			status = rescue_dec_pic(s, ring, req, fbCount, allMask);
			if (status == B_OK)
				req->rescues++;
		}
		if (status != B_OK) {
			keepDma = status == B_TIMED_OUT;
			goto out;
		}

		set_report_regs(s);
		status = send_query(s, true, GET_RESULT, "DEC_PIC GET_RESULT");
		if (status != B_OK)
			goto out;
		uint32 queueResult = rd(s.regs, W5_RET_QUEUE_STATUS);
		if ((queueResult & 0xffff) > req->report_max)
			req->report_max = queueResult & 0xffff;
		uint32 notification = rd(s.regs, W5_RET_DEC_NOTIFICATION);
		uint32 warnInfo = rd(s.regs, W5_RET_DEC_WARN_INFO);
		uint32 errInfo = rd(s.regs, W5_RET_DEC_ERR_INFO);
		uint32 realloc = rd(s.regs, W5_RET_DEC_REALLOC_INDEX);
		uint32 poc = rd(s.regs, W5_RET_DEC_PIC_POC);
		int32 decoded = (int32)rd(s.regs, W5_RET_DEC_DECODED_INDEX);
		int32 display = (int32)rd(s.regs, W5_RET_DEC_DISPLAY_INDEX);
		uint32 picType = rd(s.regs, W5_RET_DEC_PIC_TYPE);
		uint32 success = rd(s.regs, W5_RET_DEC_DECODING_SUCCESS);
		if (call < 3 || success != 1) {
			INFO("dec %" B_PRIu32 ": decoded %" B_PRId32 " display %"
				B_PRId32 " type %#" B_PRIx32 " success %" B_PRIu32
				" err %#" B_PRIx32 "\n", call, decoded, display, picType,
				success, rd(s.regs, W5_RET_DEC_ERR_INFO));
		}
		if (decoded >= 0)
			req->frames_decoded++;

		if (display >= 0 && (uint32)display < fbCount) {
			req->frames_displayed++;
			if (req->frames_displayed == 1) {
				size_t lLuma = (size_t)stride * linearH;
				uint8* luma = b.virt + linearOffset[display];
				flush_phys(s.flush, linear[display].y, lLuma);
				uint32 w = req->display_width < picW
					? req->display_width : picW;
				uint32 h = req->display_height < picH
					? req->display_height : picH;
				bool untouched = false;
				req->first_y_fnv1a = fnv1a(luma, stride, w, h, &untouched);
				req->first_y_untouched = untouched ? 1 : 0;
				INFO("first display buffer %" B_PRId32 " luma fnv1a %#"
					B_PRIx32 "%s\n", display, req->first_y_fnv1a,
					untouched ? " (still the fill byte)" : "");
				if (req->y_out != NULL) {
					for (uint32 y = 0; y < h; y++) {
						if (user_memcpy((uint8*)req->y_out + (size_t)y * w,
								luma + (size_t)y * stride, w) != B_OK)
							break;
					}
				}
			}
		}
		// Give the display buffer back to the firmware (every buffer with
		// --heal-disp). The returned mask should then be 0: nothing is held
		// by this test. Anything left set is a leaked buffer.
		uint32 dispMask = 0;
		{
			uint32 clr = 0;
			if (display >= 0 && (uint32)display < fbCount)
				clr = 1u << display;
			if ((s.flags & WAVE511_TF_HEAL_DISP) != 0)
				clr = allMask;
			if (clr != 0 || (s.flags & WAVE511_TF_VERBOSE) != 0)
				update_disp(s, clr, 0, &dispMask, NULL);
			uint32 leak = popcount32(dispMask & allMask);
			if (leak > req->disp_leak_max) {
				req->disp_leak_max = leak;
				INFO("pic %" B_PRIu32 ": display flags %#" B_PRIx32
					" still set after clearing %#" B_PRIx32 "\n", call,
					dispMask, clr);
			}
		}
		if (notification != 0 || errInfo != 0) {
			INFO("pic %" B_PRIu32 ": notification %#" B_PRIx32 " warn %#"
				B_PRIx32 " err %#" B_PRIx32 "\n", call, notification,
				warnInfo, errInfo);
		}

		ring_set_rd(ring, query_rd_ptr(s, ring.rd));
		if ((s.flags & WAVE511_TF_VERBOSE) != 0) {
			INFO("pic %" B_PRIu32 ": decoded %" B_PRId32 " display %" B_PRId32
				" rd %#" B_PRIx32 " wr %#" B_PRIx32 " consumed %" B_PRIu32
				" fed %" B_PRIu32 " eos %d\n", call, decoded, display, ring.rd,
				ring.wr, ring.consumed, ring.userPos, ring.eos ? 1 : 0);
			INFO("pic %" B_PRIu32 ": type %#" B_PRIx32 " poc %" B_PRId32
				" realloc %#" B_PRIx32 " queue sent %#" B_PRIx32 " after result"
				" %#" B_PRIx32 " disp flags %#" B_PRIx32 " warn %#" B_PRIx32
				"\n", call, picType, (int32)poc, realloc, queueSent,
				queueResult, dispMask, warnInfo);
		}

		if ((s.flags & WAVE511_TF_VERBOSE) != 0 && call % 16 == 0) {
			char when[24];
			snprintf(when, sizeof(when), "pic %" B_PRIu32, call);
			log_task_water(s, b, task, a, workOffKeep, workBytes, when, req);
		}

		// Display index -1 is the end of the sequence.
		if (display == -1 && decoded < 0)
			break;
	}
	req->decode_usecs = system_time() - decodeStart;
	INFO("decoded %" B_PRIu32 " frames, displayed %" B_PRIu32 " in %"
		B_PRId64 " us (%" B_PRId64 " frames/s), %" B_PRIu32 " of %" B_PRIu32
		" bytes fed in %" B_PRIu32 " fills\n", req->frames_decoded,
		req->frames_displayed, req->decode_usecs,
		req->decode_usecs > 0
			? (int64)req->frames_decoded * 1000000 / req->decode_usecs : 0,
		ring.userPos, ring.userSize, ring.refills);
	if (!waterLogged) {
		log_task_water(s, b, task, a, workOffKeep, workBytes, "end", req);
		waterLogged = true;
	}
	status = B_OK;

out:
	req->consumed_bytes = ring.consumed;
	req->fills = ring.refills;
	dma_delete(evictArea);
	if (instanceOpen) {
		int32 stage = req->stage;
		req->stage = WAVE511_STAGE_DESTROY;
		status_t destroy = send_command(s, W5_DESTROY_INSTANCE, true,
			"DESTROY_INSTANCE");
		if (destroy != B_OK) {
			// The firmware may still DMA into the areas.
			keepDma = true;
			if (status == B_OK)
				status = destroy;
			else
				req->stage = stage;
		} else if (status != B_OK)
			req->stage = stage;
	}
	if (status == B_OK)
		req->stage = WAVE511_STAGE_DONE;
	req->status = status;
	req->fail_reason = s.failReason;

	if (keepDma) {
		// The VPU may still own them. Until 2026-12-04 the decoder was
		// released anyway (sDecodeBusy cleared below), so every timed-out
		// test leaked these areas (~25-100 MiB contiguous) and the next
		// stream could fail with B_NO_MEMORY. Now the decoder stays busy
		// until reboot, as a wedged stream does.
		ERROR("keeping DMA areas %" B_PRId32 " and %" B_PRId32
			" (VPU may still own them); decoder busy until reboot\n",
			a.id, b.id);
	} else {
		dma_delete(a);
		dma_delete(b);
	}
	if (s.flush.area >= 0)
		delete_area(s.flush.area);
	if (regsArea >= 0)
		delete_area(regsArea);

	if (status != B_OK) {
		ERROR("decode test failed at stage %" B_PRIu32 ": %s (reason %#"
			B_PRIx32 ")\n", req->stage, strerror(status), s.failReason);
	}
	if (!keepDma)
		atomic_set(&sDecodeBusy, 0);
	return status;
}


// #pragma mark - streaming decode (version 6)


// One decoder session, owned by the one open descriptor. All calls run in
// the caller's thread under sStreamLock; every wait is bounded. The VPU is
// polled (poll_interrupt), see WAVE511-DECODE.md "Interrupts".

static const uint32 kStreamDefaultQueue = 2;
static const uint32 kStreamMaxQueue = 8;
static const uint32 kPtsSlots = 64;
// A command in flight that is not waiting for data must finish in this.
static const bigtime_t kStreamPicTimeoutUs = 2 * 1000 * 1000;
static const bigtime_t kStreamMaxCallWaitUs = 2 * 1000 * 1000;
// Ending a command in flight for FLUSH or close.
static const bigtime_t kStreamAbortUs = 500 * 1000;
// After the end was flagged: DEC_PIC results with nothing decoded or
// displayed before the stream counts as ended even without index -1.
static const uint32 kStreamEmptyResultsEnd = 16;
static const int kFlushRetries = 20;
static const int kDestroyRetries = 10;
static const uint32 kMaxStreamLoop = 4096;
static const uint32 W5_FLUSH_INSTANCE = 0x10;
// W5_RET_DEC_DECODED_INDEX: -1 = no picture (no frame buffer / no data),
// -2 = access unit skipped (wave5-vpuapi.h DECODED_IDX_FLAG_SKIP).
static const int32 kDecodedIndexSkip = -2;


struct stream_frame_ref {
	uint32	index;
	uint32	sequence;
	int64	pts;
	uint32	flags;		// WAVE511_FRAME_*
	uint32	picType;
};


struct stream_state {
	bool				active;		// STREAM_OPEN done; holds sDecodeBusy
	bool				wedged;		// instance may live on; VPU kept busy
	uint32				phase;		// WAVE511_PHASE_*
	status_t			lastError;
	session				s;
	area_id				regsArea;
	dma_area			a;			// ring + work buffer
	dma_area			b;			// task buffer
	dma_area			fb[kMaxFbs];	// one area per frame buffer
	bs_ring				ring;
	bool				instanceOpen;
	bool				keepDma;
	bool				starved;	// BSBUF_EMPTY seen, UPDATE_BS owed
	uint32				lastWr;		// write pointer the firmware knows
	bool				lastEos;
	bigtime_t			issued;		// command (or UPDATE_BS) time

	uint32				maxW, maxH, queueMax, ringBytes;

	uint32				picW, picH, cropL, cropR, cropT, cropB;
	uint32				minFb, fbCount, stride, linearH, allMask;
	uint32				profile, fwVersion;
	size_t				lLuma, lChroma;
	frame				linear[kMaxFbs];
	frame				compressed[kMaxFbs];
	size_t				linearOffset[kMaxFbs];
	int64				fbPts[kMaxFbs];
	uint32				fbFlags[kMaxFbs];
	uint32				fbPicType[kMaxFbs];
	uint32				clearMask;	// display flags to clear before the
									// next DEC_PIC (or at FLUSH)

	stream_frame_ref	queue[kMaxFbs];
	uint32				qHead, qCount;
	int64				pts[kPtsSlots];
	uint32				ptsHead, ptsCount;
	uint32				emptyResults;
	uint32				seqNo;		// display order since OPEN/FLUSH
	bool				seqChanged;
	uint8*				rowBuf;		// NV12 interleave, kMaxPicDim + 16

	uint32				decoded, displayed, fetched, dropped, errors;
	uint32				starvations;
	uint64				fed, consumed;
	bigtime_t			decodeUs, copyUs, flushUs;
	uint32				openFlags;	// WAVE511_OPEN_* (version 7)
	uint32				flushes;	// FLUSH done (2026-12-06 counters)
	uint32				ptsFull;	// FEEDs refused: PTS FIFO full
	uint32				skipped;	// DEC_PIC results with index -2
	bigtime_t			lastCall;	// end of the last stream ioctl
	bigtime_t			maxIdle;	// longest gap between stream ioctls
};


static stream_state sStream;
static uint32 sRecoveries;	// VPU resets after a hang since boot
static void stream_log_timing(const stream_state& st, const char* when);
static mutex sStreamLock = MUTEX_INITIALIZER("wave511 stream");
static int32 sStreamClaimed;


static void
stream_init_state(stream_state& st)
{
	uint8* rowBuf = st.rowBuf;
	bool wedged = st.wedged;
	memset(&st, 0, sizeof(st));
	st.rowBuf = rowBuf;
	st.wedged = wedged;
	st.phase = WAVE511_PHASE_IDLE;
	st.regsArea = -1;
	st.s.flush.area = -1;
	st.a.id = -1;
	st.b.id = -1;
	for (uint32 i = 0; i < kMaxFbs; i++)
		st.fb[i].id = -1;
}


// Task buffer and frame buffers. Separate areas since 2026-12-04: one area
// for everything needed a single physically contiguous run of task (~23
// MiB) + all frames (~7 MiB each at 1080p), about 94 MiB at 1080p, which a
// board with fragmented memory could not find below 4 GiB (B_NO_MEMORY at
// "sequence"). Now the largest run is the task buffer. Areas go back to
// the stream DMA cache (dma_put), not to the system.
static void
stream_free_frames(stream_state& st)
{
	dma_put(st.b);
	for (uint32 i = 0; i < kMaxFbs; i++)
		dma_put(st.fb[i]);
}


static uint32
stream_ring_used(const stream_state& st)
{
	return st.ring.size - 1 - ring_free(st.ring);
}


static void
stream_set_rd(stream_state& st, uint32 rdPtr)
{
	uint32 before = st.ring.consumed;
	ring_set_rd(st.ring, rdPtr);
	st.consumed += (uint32)(st.ring.consumed - before);
}


// Empty ring with both pointers at `at` (the ring start for a new
// instance, the firmware's read pointer after FLUSH_INSTANCE).
static void
stream_reset_ring_at(stream_state& st, uint32 at)
{
	st.ring.rd = at;
	st.ring.wr = at;
	st.ring.eos = false;
	st.starved = false;
	st.lastWr = at;
	st.lastEos = false;
	st.ptsHead = st.ptsCount = 0;
	st.emptyResults = 0;
	st.seqNo = 0;
}


static void
stream_reset_ring(stream_state& st)
{
	stream_reset_ring_at(st, st.ring.start);
}


static status_t
stream_fail(stream_state& st, status_t status, const char* what)
{
	if (status == B_TIMED_OUT)
		st.keepDma = true;
	st.lastError = status;
	st.phase = WAVE511_PHASE_FAILED;
	ERROR("stream: %s failed: %s (reason %#" B_PRIx32 ")\n", what,
		strerror(status), st.s.failReason);
	return status;
}


// Ring pointers and options for INIT_SEQ / DEC_PIC.
static void
stream_program(stream_state& st)
{
	ring_program(st.s, st.ring, true);
	st.lastWr = st.ring.wr;
	st.lastEos = st.ring.eos;
}


static bool
stream_has_news(const stream_state& st)
{
	return st.ring.wr != st.lastWr || (st.ring.eos && !st.lastEos);
}


// After BSBUF_EMPTY: tell the firmware about new data and/or the end
// (same steps as ring_refill_running()).
static status_t
stream_announce(stream_state& st)
{
	stream_set_rd(st, query_rd_ptr(st.s, st.ring.rd));
	wr(st.s.regs, W5_BS_OPTION, ring_bs_option(st.s, st.ring));
	wr(st.s.regs, W5_BS_WR_PTR, st.ring.wr);
	status_t status = send_command(st.s, W5_UPDATE_BS, true, "UPDATE_BS");
	if (status != B_OK)
		return status;
	st.lastWr = st.ring.wr;
	st.lastEos = st.ring.eos;
	st.starved = false;
	st.issued = system_time();
	return B_OK;
}


static status_t
stream_create_instance(stream_state& st)
{
	session& s = st.s;
	memset(st.a.virt, 0, st.a.size);
	flush_phys(s.flush, st.a.phys, st.a.size);
	ring_init(st.ring, &st.a, 0, st.ringBytes, NULL, 0);
	st.ring.streaming = true;
	stream_reset_ring(st);

	wr(s.regs, W5_CMD_DEC_VCORE_INFO, 1);
	wr(s.regs, W5_ADDR_WORK_BASE, (uint32)(st.a.phys + st.ringBytes));
	wr(s.regs, W5_WORK_SIZE, (uint32)WAVE521DEC_WORKBUF_SIZE);
	wr(s.regs, W5_CMD_ADDR_SEC_AXI, kSecAxiBase);
	wr(s.regs, W5_CMD_SEC_AXI_SIZE, kSecAxiSize);
	wr(s.regs, W5_CMD_DEC_BS_START_ADDR, st.ring.start);
	wr(s.regs, W5_CMD_DEC_BS_SIZE, st.ringBytes);
	wr(s.regs, W5_CMD_BS_PARAM, BITSTREAM_ENDIANNESS_BIG_ENDIAN);
	wr(s.regs, W5_CMD_EXT_ADDR, 0);
	wr(s.regs, W5_CMD_NUM_CQ_DEPTH_M1, kDefaultCqDepth - 1);
	status_t status = send_command(s, W5_CREATE_INSTANCE, true,
		"CREATE_INSTANCE");
	if (status != B_OK) {
		if (status == B_TIMED_OUT)
			st.keepDma = true;
		return status;
	}
	st.instanceOpen = true;
	st.phase = WAVE511_PHASE_OPEN;
	return B_OK;
}


// Ends an INIT_SEQ or DEC_PIC in flight: flags the stream end so the
// firmware can finish, waits (bounded) and drains the result. The
// instance must then be flushed or destroyed.
static status_t
stream_abort_inflight(stream_state& st)
{
	if (st.phase != WAVE511_PHASE_SEQ && st.phase != WAVE511_PHASE_PIC)
		return B_OK;
	bool seq = st.phase == WAVE511_PHASE_SEQ;
	uint32 bit = seq ? INT_WAVE5_INIT_SEQ : INT_WAVE5_DEC_PIC;
	bool savedEos = st.ring.eos;
	st.ring.eos = true;
	bigtime_t deadline = system_time() + kStreamAbortUs;
	status_t status = B_OK;
	for (uint32 i = 0; i < kMaxStreamLoop; i++) {
		if (st.starved) {
			status = stream_announce(st);
			if (status != B_OK)
				break;
		}
		bigtime_t left = deadline - system_time();
		status = poll_interrupt(st.s, bit, left > 0 ? left : 0);
		if (status == B_OK)
			break;
		if (status == B_DEV_NOT_READY && system_time() < deadline) {
			st.starved = true;
			continue;
		}
		status = B_TIMED_OUT;
		break;
	}
	st.ring.eos = savedEos;
	if (status != B_OK) {
		ERROR("stream: %s in flight did not end (%s)\n",
			seq ? "INIT_SEQ" : "DEC_PIC", strerror(status));
		return status;
	}
	set_report_regs(st.s);
	if (send_query(st.s, true, GET_RESULT, "abort GET_RESULT") == B_OK
		&& !seq) {
		int32 display = (int32)rd(st.s.regs, W5_RET_DEC_DISPLAY_INDEX);
		if (display >= 0 && (uint32)display < st.fbCount)
			st.clearMask |= 1u << display;
	}
	st.starved = false;
	st.phase = seq ? WAVE511_PHASE_OPEN : WAVE511_PHASE_READY;
	return B_OK;
}


static void
stream_destroy_instance(stream_state& st)
{
	if (!st.instanceOpen)
		return;
	if (stream_abort_inflight(st) != B_OK)
		st.keepDma = true;
	status_t status = B_ERROR;
	for (int i = 0; i < kDestroyRetries; i++) {
		status = send_command(st.s, W5_DESTROY_INSTANCE, true,
			"DESTROY_INSTANCE");
		if (status == B_OK || status == B_TIMED_OUT)
			break;
		snooze(10000);
	}
	if (status != B_OK)
		st.keepDma = true;
	else
		st.instanceOpen = false;
}


static void
stream_teardown(stream_state& st)
{
	if (!st.active)
		return;
	stream_log_timing(st, "close");
	stream_destroy_instance(st);
	if (st.keepDma) {
		// 2026-12-06: reset the VPU and start the firmware again instead
		// of keeping it busy until reboot. Once the VPU is stopped it no
		// longer touches the stream's buffers, so they can go back.
		bool stopped = false;
		status_t recovered = wave511_firmware_recover(stopped);
		sRecoveries++;
		if (stopped) {
			INFO("stream: VPU reset after a hang (recovery %" B_PRIu32 "): "
				"%s; the stream's DMA areas are released\n", sRecoveries,
				recovered == B_OK ? "firmware running again"
					: strerror(recovered));
			st.keepDma = false;
		}
	}
	if (st.keepDma) {
		// The firmware may still DMA into the areas and still hold
		// instance 0: keep both and keep the VPU marked busy until the
		// next boot.
		ERROR("stream: keeping DMA areas (%" B_PRId64 " KiB) and the VPU "
			"busy until reboot (instance may still run)\n",
			atomic_get64(&sDmaBytes) / 1024);
		st.wedged = true;
	} else {
		// The instance is destroyed: the VPU no longer touches them.
		dma_put(st.a);
		stream_free_frames(st);
	}
	if (st.s.flush.area >= 0)
		delete_area(st.s.flush.area);
	if (st.regsArea >= 0)
		delete_area(st.regsArea);
	if (!st.wedged)
		atomic_set(&sDecodeBusy, 0);
	stream_init_state(st);
	// Unless wedged, everything held is parked for the next stream.
	INFO("stream: closed; driver DMA %" B_PRId64 " KiB in %" B_PRId32
		" areas, %" B_PRIuSIZE " KiB of it parked for the next stream\n",
		atomic_get64(&sDmaBytes) / 1024, atomic_get(&sDmaAreas),
		sDmaCacheBytes / 1024);
}


static status_t
stream_open(stream_state& st, const wave511_stream_open& req)
{
	const uint32 kOpenFlags = WAVE511_OPEN_FLUSH_ONE_FENCE
		| WAVE511_OPEN_PLAIN_COPY;
	if (req.version < WAVE511_IOCTL_MIN_VERSION
		|| req.version > WAVE511_IOCTL_VERSION
		|| (req.codec != WAVE511_CODEC_H264
			&& req.codec != WAVE511_CODEC_HEVC)
		|| (req.version < 7 ? req.flags != 0
			: (req.flags & ~kOpenFlags) != 0)
		|| req.max_width > kMaxPicDim || req.max_height > kMaxPicDim
		|| req.queue_frames > kStreamMaxQueue
		|| (req.ring_kib != 0 && (req.ring_kib < kMinRingKib
			|| req.ring_kib > kMaxRingKib)))
		return B_BAD_VALUE;
	stream_teardown(st);
	if (st.wedged) {
		// An earlier recovery did not stop the VPU: try once more. The
		// areas of that stream stay allocated (their handles are gone).
		bool stopped = false;
		status_t recovered = wave511_firmware_recover(stopped);
		sRecoveries++;
		INFO("stream: recovery %" B_PRIu32 " of a wedged VPU at open: %s "
			"(stopped %d)\n", sRecoveries, strerror(recovered), stopped);
		if (stopped) {
			st.wedged = false;
			atomic_set(&sDecodeBusy, 0);
		}
	}
	if (st.wedged)
		return B_NOT_ALLOWED;
	if (!wave511_firmware_running()) {
		ERROR("stream: firmware is not running (WAVE511_LOAD_FIRMWARE)\n");
		return B_NOT_ALLOWED;
	}
	if (st.rowBuf == NULL) {
		st.rowBuf = (uint8*)malloc(kMaxPicDim + 16);
		if (st.rowBuf == NULL)
			return B_NO_MEMORY;
	}
	if (atomic_test_and_set(&sDecodeBusy, 1, 0) != 0)
		return B_BUSY;
	stream_init_state(st);
	st.active = true;
	st.s.hevc = req.codec == WAVE511_CODEC_HEVC;
	st.openFlags = req.flags;
	st.maxW = req.max_width != 0 ? req.max_width : kMaxPicDim;
	st.maxH = req.max_height != 0 ? req.max_height : kMaxPicDim;
	st.queueMax = req.queue_frames != 0 ? req.queue_frames
		: kStreamDefaultQueue;
	st.ringBytes = (req.ring_kib != 0 ? req.ring_kib : kRingBytes / 1024)
		* 1024;

	session& s = st.s;
	status_t status;
	void* mapped = NULL;
	st.regsArea = map_physical_memory("wave511 stream regs", kDecoderPhys,
		kDecoderSize, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &mapped);
	if (st.regsArea < 0) {
		status = st.regsArea;
		goto fail;
	}
	s.regs = (volatile uint32*)mapped;
	mapped = NULL;
	s.flush.area = map_physical_memory("wave511 stream ccache", kCcachePhys,
		B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &mapped);
	if (s.flush.area < 0) {
		status = s.flush.area;
		goto fail;
	}
	s.flush.flush64 = (volatile uint64*)((addr_t)mapped + kFlush64Offset);

	if (rd(s.regs, W5_PRODUCT_NUMBER) != kWave511Code
		|| rd(s.regs, W5_VCPU_CUR_PC) == 0) {
		status = B_NOT_ALLOWED;
		goto fail;
	}
	clear_stale_interrupts(s);
	wr(s.regs, W5_VPU_VINT_ENABLE, (1u << INT_WAVE5_INIT_SEQ)
		| (1u << INT_WAVE5_DEC_PIC) | (1u << INT_WAVE5_BSBUF_EMPTY));
	status = send_query(s, false, GET_VPU_INFO, "GET_VPU_INFO");
	if (status != B_OK)
		goto fail;
	st.fwVersion = rd(s.regs, W5_RET_FW_VERSION);

	// may be a parked area from an earlier stream, possibly larger
	status = dma_get(st.a, "wave511 stream ring+work",
		st.ringBytes + WAVE521DEC_WORKBUF_SIZE + B_PAGE_SIZE);
	if (status != B_OK)
		goto fail;
	// ring at offset 0, work buffer right after it (ringBytes is a
	// multiple of 64 KiB, so the work buffer stays page aligned)
	status = stream_create_instance(st);
	if (status != B_OK)
		goto fail;
	INFO("stream: instance open, ring %" B_PRIu32 " KiB, queue %" B_PRIu32
		" frames, max %" B_PRIu32 "x%" B_PRIu32 "; driver DMA %" B_PRId64
		" KiB in %" B_PRId32 " areas, %" B_PRIuSIZE " KiB parked\n",
		st.ringBytes / 1024, st.queueMax, st.maxW, st.maxH,
		atomic_get64(&sDmaBytes) / 1024, atomic_get(&sDmaAreas),
		sDmaCacheBytes / 1024);
	return B_OK;

fail:
	ERROR("stream: open failed: %s\n", strerror(status));
	stream_teardown(st);
	return status;
}


static status_t
stream_feed(stream_state& st, wave511_stream_feed& req)
{
	req.accepted = 0;
	req.ring_free = 0;
	if (!st.active || st.phase == WAVE511_PHASE_FAILED)
		return st.active ? st.lastError : B_NOT_ALLOWED;
	if (st.phase == WAVE511_PHASE_END || st.ring.eos)
		return B_NOT_ALLOWED;	// FLUSH or STREAM_OPEN first
	if ((req.flags & ~(uint32)(WAVE511_FEED_EOS | WAVE511_FEED_PTS)) != 0
		|| (req.size != 0 && (req.data == NULL
			|| !IS_USER_ADDRESS(req.data))))
		return B_BAD_VALUE;

	bs_ring& r = st.ring;
	// PTS FIFO full: take nothing (back-pressure, 2026-12-06). It used to
	// drop the oldest entry, which shifted every later picture's PTS: a
	// 1 MiB ring holds ~80 720p access units, more than kPtsSlots.
	if ((req.flags & WAVE511_FEED_PTS) != 0 && st.ptsCount >= kPtsSlots) {
		st.ptsFull++;
		req.ring_free = ring_free(r);
		return B_OK;
	}
	const uint8* src = (const uint8*)req.data;
	uint32 done = 0;
	while (done < req.size) {
		uint32 avail = ring_free(r);
		if (avail == 0)
			break;
		uint32 toEnd = r.start + r.size - r.wr;
		uint32 chunk = req.size - done;
		if (chunk > avail)
			chunk = avail;
		if (chunk > toEnd)
			chunk = toEnd;
		size_t at = r.off + (r.wr - r.start);
		if (user_memcpy(r.area->virt + at, src + done, chunk) != B_OK)
			return B_BAD_ADDRESS;
		flush_phys(st.s.flush, r.area->phys + at, chunk);
		done += chunk;
		r.wr += chunk;
		if (r.wr == r.start + r.size)
			r.wr = r.start;
	}
	req.accepted = done;
	st.fed += done;
	if (done == req.size) {
		if ((req.flags & WAVE511_FEED_PTS) != 0) {
			if (st.ptsCount == kPtsSlots) {
				st.ptsHead = (st.ptsHead + 1) % kPtsSlots;
				st.ptsCount--;
			}
			st.pts[(st.ptsHead + st.ptsCount) % kPtsSlots] = req.pts;
			st.ptsCount++;
		}
		if ((req.flags & WAVE511_FEED_EOS) != 0)
			r.eos = true;
	}
	req.ring_free = ring_free(r);
	return B_OK;
}


// GET_RESULT after INIT_SEQ, then frame buffers and SET_FB (as in
// wave511_run_decode_test()).
static status_t
stream_seq_result(stream_state& st)
{
	session& s = st.s;
	set_report_regs(s);
	status_t status = send_query(s, true, GET_RESULT, "INIT_SEQ GET_RESULT");
	if (status != B_OK)
		return status;
	uint32 ok = rd(s.regs, W5_RET_DEC_DECODING_SUCCESS);
	uint32 size = rd(s.regs, W5_RET_DEC_PIC_SIZE);
	st.picW = size >> 16;
	st.picH = size & 0xffff;
	st.minFb = rd(s.regs, W5_RET_DEC_NUM_REQUIRED_FB);
	uint32 vlcSize = rd(s.regs, W5_RET_VLC_BUF_SIZE);
	uint32 paramSize = rd(s.regs, W5_RET_PARAM_BUF_SIZE);
	uint32 lr = rd(s.regs, W5_RET_DEC_CROP_LEFT_RIGHT);
	uint32 tb = rd(s.regs, W5_RET_DEC_CROP_TOP_BOTTOM);
	st.cropL = lr >> 16;
	st.cropR = lr & 0xffff;
	st.cropT = tb >> 16;
	st.cropB = tb & 0xffff;
	st.profile = (rd(s.regs, W5_RET_DEC_SEQ_PARAM) >> 24) & 0x7f;
	stream_set_rd(st, query_rd_ptr(s, st.ring.rd));
	if (ok != 1) {
		s.failReason = rd(s.regs, W5_RET_DEC_ERR_INFO);
		return B_BAD_DATA;
	}
	if (st.picW == 0 || st.picH == 0 || st.picW > st.maxW
		|| st.picH > st.maxH || st.minFb == 0 || st.minFb + 2 > kMaxFbs
		|| st.cropL + st.cropR + 2 > st.picW
		|| st.cropT + st.cropB + 2 > st.picH) {
		ERROR("stream: %" B_PRIu32 "x%" B_PRIu32 " min fb %" B_PRIu32
			" not supported (max %" B_PRIu32 "x%" B_PRIu32 ")\n", st.picW,
			st.picH, st.minFb, st.maxW, st.maxH);
		return B_BAD_DATA;
	}
	if (st.minFb + 1 + st.queueMax > kMaxFbs)
		st.queueMax = kMaxFbs - st.minFb - 1;
	st.fbCount = st.minFb + 1 + st.queueMax;
	st.allMask = (1u << st.fbCount) - 1;

	st.stride = align_up(st.picW, 32);
	st.linearH = align_up(st.picH, 16);
	uint32 fbH = align_up(st.linearH, 32);
	size_t cLuma = (size_t)st.stride * fbH;
	size_t cChroma = (size_t)align_up(st.stride / 2, 16) * fbH;
	st.lLuma = (size_t)st.stride * st.linearH;
	st.lChroma = st.lLuma / 4;
	size_t mvSize = ((((size_t)align_up(st.picW, 256) / 16)
		* (align_up(st.picH, 16) / 16)) + 16) * 80;
	mvSize = align_up(align_up((uint32)mvSize, 16), BUFFER_MARGIN)
		+ BUFFER_MARGIN;
	size_t fbcYSize = (size_t)align_up(st.picH, 64)
		* align_up(st.picW, 256) / 32;
	fbcYSize = align_up(align_up((uint32)fbcYSize, 16), BUFFER_MARGIN)
		+ BUFFER_MARGIN;
	size_t fbcCSize = (size_t)align_up(st.picH, 64)
		* align_up(st.picW / 2, 256) / 32;
	fbcCSize = align_up(align_up((uint32)fbcCSize, 16), BUFFER_MARGIN)
		+ BUFFER_MARGIN;
	// Vendor-SDK task layout (VLC_BUF_NUM 3, COMMAND_QUEUE_DEPTH 4).
	size_t taskSize = (size_t)vlcSize * VLC_BUF_NUM
		+ (size_t)paramSize * kDefaultCqDepth;
	taskSize = (taskSize + 15) & ~(size_t)15;
	if (taskSize == 0)
		taskSize = B_PAGE_SIZE;
	size_t perFrame = align_up((uint32)(cLuma + cChroma), 4096)
		+ align_up((uint32)(st.lLuma + 2 * st.lChroma), 4096)
		+ mvSize + fbcYSize + fbcCSize + 4 * 4096;
	// a sequence change re-runs this: never overwrite live areas
	stream_free_frames(st);
	// largest run first; parked areas from an earlier stream are reused
	status = dma_get(st.b, "wave511 stream task", taskSize);
	if (status != B_OK)
		return status;
	memset(st.b.virt, 0, st.b.size);
	flush_phys(s.flush, st.b.phys, st.b.size);
	for (uint32 i = 0; i < st.fbCount; i++) {
		dma_area& a = st.fb[i];
		status = dma_get(a, "wave511 stream frame", perFrame);
		if (status != B_OK)
			return status;
		size_t c = dma_take(a, cLuma + cChroma);
		size_t l = dma_take(a, st.lLuma + 2 * st.lChroma);
		size_t mv = dma_take(a, mvSize);
		size_t fy = dma_take(a, fbcYSize);
		size_t fc = dma_take(a, fbcCSize);
		if (c == (size_t)-1 || l == (size_t)-1 || mv == (size_t)-1
			|| fy == (size_t)-1 || fc == (size_t)-1)
			return B_NO_MEMORY;
		st.compressed[i].y = (uint32)(a.phys + c);
		st.compressed[i].cb = (uint32)(a.phys + c + cLuma);
		st.compressed[i].cr = 0;
		st.compressed[i].fbcY = (uint32)(a.phys + fy);
		st.compressed[i].fbcC = (uint32)(a.phys + fc);
		st.compressed[i].mv = (uint32)(a.phys + mv);
		// Linear display buffer: planar 4:2:0 (COMMON_PIC_INFO
		// cbcr_interleave 0, nv21 0): Y, then Cb, then Cr, each chroma
		// plane stride / 2 wide and linearH / 2 high.
		st.linear[i].y = (uint32)(a.phys + l);
		st.linear[i].cb = (uint32)(a.phys + l + st.lLuma);
		st.linear[i].cr = (uint32)(a.phys + l + st.lLuma + st.lChroma);
		st.linear[i].fbcY = st.linear[i].fbcC = st.linear[i].mv = 0;
		st.linearOffset[i] = l;
		memset(a.virt, 0, a.size);
		flush_phys(s.flush, a.phys, a.size);
	}

	uint32 picSize = (st.picW << 16) | st.picH;
	status = register_frames(s, st.linear, st.fbCount, true, picSize,
		st.stride);
	if (status == B_OK) {
		wr(s.regs, W5_CMD_SET_FB_ADDR_TASK_BUF, (uint32)st.b.phys);
		wr(s.regs, W5_CMD_SET_FB_TASK_BUF_SIZE, (uint32)taskSize);
		status = register_frames(s, st.compressed, st.fbCount, false,
			picSize, st.stride);
	}
	if (status != B_OK)
		return status;
	INFO("stream: %" B_PRIu32 "x%" B_PRIu32 " crop l%" B_PRIu32 " r%"
		B_PRIu32 " t%" B_PRIu32 " b%" B_PRIu32 ", profile %" B_PRIu32
		", min fb %" B_PRIu32 ", %" B_PRIu32 " buffers, task %" B_PRIuSIZE
		" bytes, %" B_PRIuSIZE " KiB per frame; driver DMA %" B_PRId64
		" KiB in %" B_PRId32 " areas, %" B_PRIuSIZE " KiB parked\n",
		st.picW, st.picH, st.cropL, st.cropR, st.cropT, st.cropB,
		st.profile, st.minFb, st.fbCount, taskSize, perFrame / 1024,
		atomic_get64(&sDmaBytes) / 1024, atomic_get(&sDmaAreas),
		sDmaCacheBytes / 1024);
	st.phase = WAVE511_PHASE_READY;
	return B_OK;
}


static status_t
stream_pic_issue(stream_state& st)
{
	session& s = st.s;
	if (st.clearMask != 0) {
		status_t status = update_disp(s, st.clearMask, 0, NULL, NULL);
		if (status != B_OK)
			return status;
		st.clearMask = 0;
	}
	stream_program(st);
	wr(s.regs, W5_USE_SEC_AXI, 0);
	wr(s.regs, W5_CMD_DEC_USER_MASK, 0);
	wr(s.regs, W5_COMMAND_OPTION, DEC_PIC_NORMAL);
	wr(s.regs, W5_CMD_DEC_TEMPORAL_ID_PLUS1, 0);
	wr(s.regs, W5_CMD_SEQ_CHANGE_ENABLE_FLAG, seq_change_mask(s));
	wr(s.regs, W5_CMD_DEC_FORCE_FB_LATENCY_PLUS1, 0);
	status_t status = send_command(s, W5_DEC_ENC_PIC, true, "DEC_PIC");
	if (status != B_OK)
		return status;
	st.phase = WAVE511_PHASE_PIC;
	st.starved = false;
	st.issued = system_time();
	return B_OK;
}


// Decode timing for the syslog (2026-12-04, VCE clock work): average time
// from DEC_PIC issue to its result (an upper bound of the VPU time: it
// also holds the time until the caller asks for the result) and average
// flush + copy-out per fetched frame, with the VCE clock set at attach.
static const uint32 kStreamTimingEvery = 600;	// frames, ~20 s at 30 fps


static void
stream_log_timing(const stream_state& st, const char* when)
{
	if (st.decoded == 0)
		return;
	uint64 decUs100 = (uint64)st.decodeUs * 100 / st.decoded;
	uint64 copyUs100 = st.fetched != 0
		? (uint64)st.copyUs * 100 / st.fetched : 0;
	INFO("stream timing (%s): %" B_PRIu32 " decoded, DEC_PIC %" B_PRIu64
		".%02" B_PRIu64 " ms/frame avg, flush+copy %" B_PRIu64 ".%02" B_PRIu64
		" ms/frame over %" B_PRIu32 " fetched, %" B_PRIu32 "x%" B_PRIu32
		", VCE %" B_PRIu32 " MHz; %" B_PRIu32 " displayed, %" B_PRIu32
		" dropped, %" B_PRIu32 " errors, %" B_PRIu32 " skipped, %" B_PRIu32
		" flushes, %" B_PRIu32 " PTS-full, longest idle %" B_PRId64 " ms\n",
		when, st.decoded,
		decUs100 / 100000, (decUs100 / 1000) % 100,
		copyUs100 / 100000, (copyUs100 / 1000) % 100, st.fetched,
		st.picW, st.picH, wave511_syscrg_vce_mhz(), st.displayed, st.dropped,
		st.errors, st.skipped, st.flushes, st.ptsFull, st.maxIdle / 1000);
}


static status_t
stream_pic_result(stream_state& st)
{
	session& s = st.s;
	st.decodeUs += system_time() - st.issued;
	set_report_regs(s);
	status_t status = send_query(s, true, GET_RESULT, "DEC_PIC GET_RESULT");
	if (status != B_OK)
		return status;
	uint32 notification = rd(s.regs, W5_RET_DEC_NOTIFICATION);
	uint32 errInfo = rd(s.regs, W5_RET_DEC_ERR_INFO);
	int32 decoded = (int32)rd(s.regs, W5_RET_DEC_DECODED_INDEX);
	int32 display = (int32)rd(s.regs, W5_RET_DEC_DISPLAY_INDEX);
	uint32 picType = rd(s.regs, W5_RET_DEC_PIC_TYPE);
	uint32 success = rd(s.regs, W5_RET_DEC_DECODING_SUCCESS);
	st.phase = WAVE511_PHASE_READY;

	if (decoded >= 0 && (uint32)decoded < st.fbCount) {
		st.decoded++;
		if (st.decoded % kStreamTimingEvery == 0)
			stream_log_timing(st, "running");
		uint32 flags = 0;
		int64 pts = 0;
		if (st.ptsCount > 0) {
			pts = st.pts[st.ptsHead];
			st.ptsHead = (st.ptsHead + 1) % kPtsSlots;
			st.ptsCount--;
			flags |= WAVE511_FRAME_HAS_PTS;
		}
		if (success != 1 || errInfo != 0) {
			flags |= WAVE511_FRAME_ERROR;
			st.errors++;
		}
		st.fbPts[decoded] = pts;
		st.fbFlags[decoded] = flags;
		st.fbPicType[decoded] = picType;
	} else {
		if (decoded == kDecodedIndexSkip) {
			// The firmware consumed an access unit without a picture
			// (wave5 DECODED_IDX_FLAG_SKIP): its PTS goes too, or every
			// later picture would carry the previous unit's PTS.
			st.skipped++;
			if (st.ptsCount > 0) {
				st.ptsHead = (st.ptsHead + 1) % kPtsSlots;
				st.ptsCount--;
			}
		}
		if (success != 1)
			st.errors++;
	}
	if (display >= 0 && (uint32)display < st.fbCount) {
		if (st.qCount < kMaxFbs) {
			stream_frame_ref& f = st.queue[(st.qHead + st.qCount) % kMaxFbs];
			f.index = display;
			f.sequence = st.seqNo++;
			f.pts = st.fbPts[display];
			f.flags = st.fbFlags[display];
			f.picType = st.fbPicType[display];
			st.qCount++;
		} else {
			st.clearMask |= 1u << display;
			st.dropped++;
		}
		st.displayed++;
	}
	if ((notification & seq_change_mask(st.s)) != 0) {
		INFO("stream: sequence change (notification %#" B_PRIx32 ")\n",
			notification);
		st.seqChanged = true;
		st.phase = WAVE511_PHASE_END;
	}
	stream_set_rd(st, query_rd_ptr(s, st.ring.rd));
	if (display == -1)
		st.phase = WAVE511_PHASE_END;
	else if (st.ring.eos && decoded < 0 && display < 0
		&& ++st.emptyResults >= kStreamEmptyResultsEnd)
		st.phase = WAVE511_PHASE_END;
	return B_OK;
}


static status_t
stream_decode(stream_state& st, wave511_stream_decode& req)
{
	req.status_flags = 0;
	req.pictures = 0;
	req.frames_ready = 0;
	if (!st.active)
		return B_NOT_ALLOWED;
	bigtime_t wait = req.timeout_us;
	if (wait > kStreamMaxCallWaitUs)
		wait = kStreamMaxCallWaitUs;
	bigtime_t deadline = system_time() + wait;
	uint32 flags = 0;
	status_t status = B_OK;
	bool done = false;

	for (uint32 loop = 0; loop < kMaxStreamLoop && !done; loop++) {
		switch (st.phase) {
			case WAVE511_PHASE_FAILED:
				return st.lastError;

			case WAVE511_PHASE_END:
				flags |= WAVE511_SF_END;
				if (st.seqChanged)
					flags |= WAVE511_SF_SEQ_CHANGED;
				done = true;
				break;

			case WAVE511_PHASE_OPEN:
				if (stream_ring_used(st) == 0) {
					if (st.ring.eos)
						st.phase = WAVE511_PHASE_END;
					else {
						flags |= WAVE511_SF_NEED_DATA;
						done = true;
					}
					break;
				}
				stream_program(st);
				wr(st.s.regs, W5_COMMAND_OPTION, INIT_SEQ_NORMAL);
				wr(st.s.regs, W5_CMD_DEC_USER_MASK, 0);
				status = send_command(st.s, W5_INIT_SEQ, true, "INIT_SEQ");
				if (status != B_OK)
					return stream_fail(st, status, "INIT_SEQ");
				st.phase = WAVE511_PHASE_SEQ;
				st.starved = false;
				st.issued = system_time();
				break;

			case WAVE511_PHASE_SEQ:
			case WAVE511_PHASE_PIC:
			{
				bool seq = st.phase == WAVE511_PHASE_SEQ;
				if (st.starved) {
					if (st.ring.eos && st.lastEos) {
						// Empty again after the end was flagged: the
						// stream ends inside a picture.
						return stream_fail(st, B_BAD_DATA,
							"bitstream empty after the end");
					}
					if (!stream_has_news(st)) {
						flags |= WAVE511_SF_NEED_DATA | WAVE511_SF_BUSY;
						done = true;
						break;
					}
					status = stream_announce(st);
					if (status != B_OK)
						return stream_fail(st, status, "UPDATE_BS");
				}
				bigtime_t left = deadline - system_time();
				status = poll_interrupt(st.s,
					seq ? INT_WAVE5_INIT_SEQ : INT_WAVE5_DEC_PIC,
					left > 0 ? left : 0);
				if (status == B_OK) {
					if (seq) {
						status = stream_seq_result(st);
						if (status != B_OK)
							return stream_fail(st, status, "sequence");
					} else {
						status = stream_pic_result(st);
						if (status != B_OK)
							return stream_fail(st, status, "picture");
						req.pictures++;
					}
				} else if (status == B_DEV_NOT_READY) {
					st.starved = true;
					st.starvations++;
				} else {
					if (system_time() - st.issued > kStreamPicTimeoutUs) {
						ERROR("stream: %s: no interrupt in %" B_PRId64
							" ms (pc %#" B_PRIx32 ", seen %#" B_PRIx32 ")\n",
							seq ? "INIT_SEQ" : "DEC_PIC",
							kStreamPicTimeoutUs / 1000,
							rd(st.s.regs, W5_VCPU_CUR_PC), st.s.reasons);
						return stream_fail(st, B_TIMED_OUT,
							seq ? "INIT_SEQ wait" : "DEC_PIC wait");
					}
					flags |= WAVE511_SF_BUSY;
					done = true;
				}
				break;
			}

			case WAVE511_PHASE_READY:
				if (st.qCount >= st.queueMax) {
					flags |= WAVE511_SF_QUEUE_FULL;
					done = true;
					break;
				}
				if (req.max_pictures != 0
					&& req.pictures >= req.max_pictures) {
					done = true;
					break;
				}
				if (stream_ring_used(st) == 0 && !st.ring.eos) {
					flags |= WAVE511_SF_NEED_DATA;
					done = true;
					break;
				}
				status = stream_pic_issue(st);
				if (status != B_OK)
					return stream_fail(st, status, "DEC_PIC");
				break;

			default:
				return B_NOT_ALLOWED;
		}
	}
	if (st.fbCount != 0)
		flags |= WAVE511_SF_SEQ_READY;
	if (st.qCount != 0)
		flags |= WAVE511_SF_FRAME_READY;
	req.status_flags = flags;
	req.frames_ready = st.qCount;
	return B_OK;
}


// Seek. The sequence and its frame buffers are kept when FLUSH_INSTANCE
// works; otherwise (or during INIT_SEQ) the instance is recreated and the
// next data must start with SPS/PPS again.
static status_t
stream_flush(stream_state& st)
{
	if (!st.active)
		return B_NOT_ALLOWED;
	if (st.phase == WAVE511_PHASE_FAILED)
		return st.lastError;
	session& s = st.s;
	bool wasSeq = st.phase == WAVE511_PHASE_SEQ;
	status_t status = stream_abort_inflight(st);
	if (status != B_OK)
		return stream_fail(st, status, "flush (command in flight)");

	st.dropped += st.qCount;
	st.qHead = st.qCount = 0;
	bool recreate = st.phase == WAVE511_PHASE_OPEN;
	if (st.phase == WAVE511_PHASE_READY || st.phase == WAVE511_PHASE_END) {
		status = B_ERROR;
		for (int i = 0; i < kFlushRetries; i++) {
			status = send_command(s, W5_FLUSH_INSTANCE, true,
				"FLUSH_INSTANCE");
			if (status == B_OK || status == B_TIMED_OUT)
				break;
			snooze(5000);
		}
		if (status == B_TIMED_OUT)
			return stream_fail(st, status, "FLUSH_INSTANCE");
		if (status == B_OK) {
			status = update_disp(s, st.allMask | st.clearMask, 0, NULL, NULL);
			if (status == B_OK)
				st.clearMask = 0;
		}
		if (status != B_OK)
			recreate = true;
	}
	if (wasSeq || (recreate && st.phase != WAVE511_PHASE_OPEN)) {
		// Fresh instance: the firmware dropped (or never had) the sequence.
		stream_destroy_instance(st);
		if (st.keepDma)
			return stream_fail(st, B_TIMED_OUT, "flush destroy");
		stream_free_frames(st);
		st.fbCount = 0;
		st.clearMask = 0;
		st.seqChanged = false;
		status = stream_create_instance(st);
		if (status != B_OK)
			return stream_fail(st, status, "flush create");
		return B_OK;
	}
	// Keep the ring where the firmware stopped reading (2026-12-06). The
	// firmware does not take a rewound W5_BS_RD_PTR after FLUSH_INSTANCE:
	// it went on reading at its own position, so after every seek it
	// decoded stale bytes of the last pass and then data the host was
	// overwriting (garbage pictures, too many pictures, and after a few
	// thousand frames a DEC_PIC that never ended). wave5 does the same
	// as here after a flush: read pointer from GET_BS_RD_PTR, write
	// pointer = read pointer (streamoff_output() in wave5-vpu-dec.c).
	uint32 rdPtr = query_rd_ptr(s, 0);
	if (rdPtr == st.ring.start + st.ring.size)
		rdPtr = st.ring.start;
	if (rdPtr < st.ring.start || rdPtr >= st.ring.start + st.ring.size) {
		ERROR("stream: FLUSH: read pointer %#" B_PRIx32 " outside the ring; "
			"recreating the instance\n", rdPtr);
		stream_destroy_instance(st);
		if (st.keepDma)
			return stream_fail(st, B_TIMED_OUT, "flush destroy");
		stream_free_frames(st);
		st.fbCount = 0;
		st.clearMask = 0;
		st.seqChanged = false;
		status = stream_create_instance(st);
		if (status != B_OK)
			return stream_fail(st, status, "flush create");
		st.flushes++;
		return B_OK;
	}
	stream_reset_ring_at(st, rdPtr);
	st.flushes++;
	if (st.phase == WAVE511_PHASE_END && !st.seqChanged)
		st.phase = WAVE511_PHASE_READY;
	return B_OK;
}


// Display (cropped) size of the current sequence.
static void
stream_display_size(const stream_state& st, uint32& w, uint32& h)
{
	w = st.picW - st.cropL - st.cropR;
	h = st.picH - st.cropT - st.cropB;
}


// Flush64 exactly the rows of frame buffer `index` that the copy reads,
// then copy them to the caller's planes. `plane`/`stride` are user
// memory, already checked by the caller; NV12 uses plane[0..1].
static status_t
stream_copy_out(stream_state& st, uint32 index, uint32 format,
	uint8* const plane[3], const size_t stride[3], uint32& flushUs,
	uint32& copyUs)
{
	uint32 w, h;
	stream_display_size(st, w, h);
	if (w == 0 || h == 0 || index >= st.fbCount)
		return B_ERROR;
	uint32 cw = (w + 1) / 2;
	uint32 ch = (h + 1) / 2;
	size_t yStride = st.stride;
	size_t cStride = st.stride / 2;
	size_t yOff = (size_t)st.cropT * yStride + st.cropL;
	size_t cOff = (size_t)(st.cropT / 2) * cStride + st.cropL / 2;
	const frame& fb = st.linear[index];
	bool oneFence = (st.openFlags & WAVE511_OPEN_FLUSH_ONE_FENCE) != 0;
	bool plain = (st.openFlags & WAVE511_OPEN_PLAIN_COPY) != 0;

	bigtime_t start = system_time();
	// Rows read: Y rows cropT .. cropT+h-1, chroma rows cropT/2 .. +ch-1.
	size_t ySpan = (size_t)(h - 1) * yStride + w;
	size_t cSpan = (size_t)(ch - 1) * cStride + cw;
	if (oneFence) {
		flush_phys_one_fence(st.s.flush, fb.y + yOff, ySpan);
		flush_phys_one_fence(st.s.flush, fb.cb + cOff, cSpan);
		flush_phys_one_fence(st.s.flush, fb.cr + cOff, cSpan);
	} else {
		flush_phys(st.s.flush, fb.y + yOff, ySpan);
		flush_phys(st.s.flush, fb.cb + cOff, cSpan);
		flush_phys(st.s.flush, fb.cr + cOff, cSpan);
	}
	bigtime_t flushed = system_time();

	const uint8* base = st.fb[index].virt + st.linearOffset[index];
	const uint8* y = base + yOff;
	const uint8* cb = base + (fb.cb - fb.y) + cOff;
	const uint8* cr = base + (fb.cr - fb.y) + cOff;
	bool ok = copy_rows_to_user(plane[0], stride[0], y, yStride, w, h, plain);
	if (ok && format == WAVE511_FMT_I420) {
		ok = copy_rows_to_user(plane[1], stride[1], cb, cStride, cw, ch,
				plain)
			&& copy_rows_to_user(plane[2], stride[2], cr, cStride, cw, ch,
				plain);
	} else if (ok) {
		ok = interleave_rows_to_user(plane[1], stride[1], cb, cr, cStride,
			cw, ch);
	}
	bigtime_t done = system_time();
	if (!ok)
		return B_BAD_ADDRESS;	// picture stays queued

	flushUs = (uint32)(flushed - start);
	copyUs = (uint32)(done - flushed);
	st.flushUs += flushed - start;
	st.copyUs += done - start;
	st.fetched++;
	return B_OK;
}


// The firmware gets the buffer back before the next DEC_PIC.
static void
stream_pop_frame(stream_state& st, bool dropped)
{
	const stream_frame_ref& f = st.queue[st.qHead];
	if (dropped)
		st.dropped++;
	st.clearMask |= 1u << f.index;
	st.qHead = (st.qHead + 1) % kMaxFbs;
	st.qCount--;
}


static status_t
stream_get_frame(stream_state& st, wave511_stream_frame& req)
{
	if (!st.active)
		return B_NOT_ALLOWED;
	if (req.format != WAVE511_FMT_I420 && req.format != WAVE511_FMT_NV12)
		return B_BAD_VALUE;
	if (st.qCount == 0)
		return B_WOULD_BLOCK;
	const stream_frame_ref& f = st.queue[st.qHead];
	uint32 w, h;
	stream_display_size(st, w, h);
	uint32 cw = (w + 1) / 2;
	uint32 ch = (h + 1) / 2;
	size_t need = (size_t)w * h + 2 * (size_t)cw * ch;
	req.width = w;
	req.height = h;
	req.bytes = (uint32)need;
	req.sequence = f.sequence;
	req.fb_index = f.index;
	req.out_flags = f.flags;
	req.pts = f.pts;
	req.pic_type = f.picType;

	if (req.buffer == NULL) {
		stream_pop_frame(st, true);
		return B_OK;
	}
	if (req.size < need)
		return B_BUFFER_OVERFLOW;
	uint8* out = (uint8*)req.buffer;
	if (!IS_USER_ADDRESS(out) || !IS_USER_ADDRESS(out + need - 1)
		|| (addr_t)out + need < (addr_t)out)
		return B_BAD_ADDRESS;
	// Tightly packed: the version-6 layout.
	uint8* plane[3] = { out, out + (size_t)w * h,
		out + (size_t)w * h + (size_t)cw * ch };
	size_t stride[3] = { w, cw, cw };
	if (req.format == WAVE511_FMT_NV12)
		stride[1] = 2 * (size_t)cw;
	uint32 flushUs, copyUs;
	status_t status = stream_copy_out(st, f.index, req.format, plane, stride,
		flushUs, copyUs);
	if (status != B_OK)
		return status;
	stream_pop_frame(st, false);
	return B_OK;
}


// True when [p, p + stride * (rows - 1) + rowBytes) is user address space.
static bool
user_plane_ok(const void* p, size_t stride, size_t rowBytes, uint32 rows)
{
	if (p == NULL || rows == 0)
		return false;
	size_t span = stride * (rows - 1) + rowBytes;
	if (stride != 0 && (rows - 1) > (SIZE_MAX - rowBytes) / stride)
		return false;
	addr_t first = (addr_t)p;
	if (first + span < first)
		return false;
	return IS_USER_ADDRESS(first) && IS_USER_ADDRESS(first + span - 1);
}


static status_t
stream_get_frame_planes(stream_state& st, wave511_stream_frame_planes& req)
{
	if (!st.active)
		return B_NOT_ALLOWED;
	if (req.version < 7 || req.version > WAVE511_IOCTL_VERSION
		|| req.flags != 0
		|| (req.format != WAVE511_FMT_I420 && req.format != WAVE511_FMT_NV12))
		return B_BAD_VALUE;
	req.flush_us = req.copy_us = 0;
	if (st.qCount == 0)
		return B_WOULD_BLOCK;
	const stream_frame_ref& f = st.queue[st.qHead];
	uint32 w, h;
	stream_display_size(st, w, h);
	uint32 cw = (w + 1) / 2;
	uint32 ch = (h + 1) / 2;
	req.width = w;
	req.height = h;
	req.sequence = f.sequence;
	req.fb_index = f.index;
	req.out_flags = f.flags;
	req.pts = f.pts;
	req.pic_type = f.picType;

	if (req.plane[0] == NULL) {
		stream_pop_frame(st, true);
		return B_OK;
	}
	bool nv12 = req.format == WAVE511_FMT_NV12;
	size_t cRow = nv12 ? 2 * (size_t)cw : cw;
	if (w > req.max_width || h > req.max_height || req.stride[0] < w
		|| req.stride[1] < cRow || (!nv12 && req.stride[2] < cw))
		return B_BUFFER_OVERFLOW;
	if (!user_plane_ok(req.plane[0], req.stride[0], w, h)
		|| !user_plane_ok(req.plane[1], req.stride[1], cRow, ch)
		|| (!nv12 && !user_plane_ok(req.plane[2], req.stride[2], cw, ch)))
		return B_BAD_ADDRESS;
	uint8* plane[3] = { (uint8*)req.plane[0], (uint8*)req.plane[1],
		nv12 ? NULL : (uint8*)req.plane[2] };
	size_t stride[3] = { req.stride[0], req.stride[1],
		nv12 ? 0 : req.stride[2] };
	status_t status = stream_copy_out(st, f.index, req.format, plane, stride,
		req.flush_us, req.copy_us);
	if (status != B_OK)
		return status;
	stream_pop_frame(st, false);
	return B_OK;
}


static void
stream_info(const stream_state& st, wave511_stream_info& info)
{
	memset(&info, 0, sizeof(info));
	info.version = WAVE511_IOCTL_VERSION;
	info.phase = st.phase;
	info.last_error = st.lastError;
	info.fail_reason = st.s.failReason;
	info.fw_version = st.fwVersion;
	if (st.active) {
		info.ring_size = st.ring.size;
		info.ring_free = st.ring.eos ? 0 : ring_free(st.ring);
	}
	if (st.fbCount != 0) {
		info.pic_width = st.picW;
		info.pic_height = st.picH;
		info.crop_left = st.cropL;
		info.crop_right = st.cropR;
		info.crop_top = st.cropT;
		info.crop_bottom = st.cropB;
		info.display_width = st.picW - st.cropL - st.cropR;
		info.display_height = st.picH - st.cropT - st.cropB;
		info.min_fb = st.minFb;
		info.fb_count = st.fbCount;
		info.stride = st.stride;
		info.profile = st.profile;
	}
	info.frames_decoded = st.decoded;
	info.frames_displayed = st.displayed;
	info.frames_fetched = st.fetched;
	info.frames_dropped = st.dropped;
	info.frame_errors = st.errors;
	info.starvations = st.starvations;
	info.queued = st.qCount;
	info.bytes_fed = st.fed;
	info.bytes_consumed = st.consumed;
	info.decode_usecs = st.decodeUs;
	info.copy_usecs = st.copyUs;
	info.flush_usecs = st.flushUs;
}


// #pragma mark - streaming, public


status_t
wave511_stream_claim(void)
{
	if (atomic_test_and_set(&sStreamClaimed, 1, 0) != 0)
		return B_BUSY;
	return B_OK;
}


void
wave511_stream_release(void)
{
	mutex_lock(&sStreamLock);
	stream_teardown(sStream);
	free(sStream.rowBuf);
	sStream.rowBuf = NULL;
	mutex_unlock(&sStreamLock);
	atomic_set(&sStreamClaimed, 0);
}


// LOAD_FIRMWARE when the firmware was started once but is not running
// (a failed recovery): try the recovery again if no stream holds the VPU.
status_t
wave511_stream_recover_idle(void)
{
	mutex_lock(&sStreamLock);
	status_t status = B_BUSY;
	if (!sStream.active && atomic_get(&sDecodeBusy) == 0) {
		bool stopped = false;
		status = wave511_firmware_recover(stopped);
		sRecoveries++;
	} else if (!sStream.active && sStream.wedged) {
		bool stopped = false;
		status = wave511_firmware_recover(stopped);
		sRecoveries++;
		if (stopped) {
			sStream.wedged = false;
			atomic_set(&sDecodeBusy, 0);
		}
	}
	mutex_unlock(&sStreamLock);
	return status;
}


void
wave511_stream_shutdown(void)
{
	// Driver unload: no descriptor is open any more. Areas a wedged
	// stream kept are not in the cache and stay.
	mutex_lock(&sStreamLock);
	dma_cache_flush();
	mutex_unlock(&sStreamLock);
	// Pool blocks a wedged stream kept stay allocated in the pool (the
	// module is built into the kernel and is never unloaded).
	dma_pool_release();
}


template<typename T> static status_t
stream_copy_in(T& value, void* buffer, size_t length)
{
	if (buffer == NULL || length < sizeof(T) || !IS_USER_ADDRESS(buffer))
		return B_BAD_VALUE;
	return user_memcpy(&value, buffer, sizeof(T)) == B_OK
		? B_OK : B_BAD_ADDRESS;
}


static status_t
stream_control_locked(uint32 op, void* buffer, size_t length)
{
	status_t status;
	switch (op) {
		case WAVE511_STREAM_OPEN:
		{
			wave511_stream_open req;
			status = stream_copy_in(req, buffer, length);
			if (status != B_OK)
				return status;
			return stream_open(sStream, req);
		}
		case WAVE511_STREAM_FEED:
		{
			wave511_stream_feed req;
			status = stream_copy_in(req, buffer, length);
			if (status != B_OK)
				return status;
			status = stream_feed(sStream, req);
			if (user_memcpy(buffer, &req, sizeof(req)) != B_OK)
				return B_BAD_ADDRESS;
			return status;
		}
		case WAVE511_STREAM_DECODE:
		{
			wave511_stream_decode req;
			status = stream_copy_in(req, buffer, length);
			if (status != B_OK)
				return status;
			status = stream_decode(sStream, req);
			if (user_memcpy(buffer, &req, sizeof(req)) != B_OK)
				return B_BAD_ADDRESS;
			return status;
		}
		case WAVE511_STREAM_GET_FRAME:
		{
			wave511_stream_frame req;
			status = stream_copy_in(req, buffer, length);
			if (status != B_OK)
				return status;
			status = stream_get_frame(sStream, req);
			if (user_memcpy(buffer, &req, sizeof(req)) != B_OK)
				return B_BAD_ADDRESS;
			return status;
		}
		case WAVE511_STREAM_GET_FRAME_PLANES:
		{
			wave511_stream_frame_planes req;
			status = stream_copy_in(req, buffer, length);
			if (status != B_OK)
				return status;
			status = stream_get_frame_planes(sStream, req);
			if (user_memcpy(buffer, &req, sizeof(req)) != B_OK)
				return B_BAD_ADDRESS;
			return status;
		}
		case WAVE511_STREAM_FLUSH:
			return stream_flush(sStream);
		case WAVE511_STREAM_TEST_WEDGE:
			// Test hook (2026-12-06): treat the stream as hung right now,
			// a command possibly still in flight, so closing it runs the
			// recovery (VPU reset + firmware restart) for real.
			if (!sStream.active)
				return B_NOT_ALLOWED;
			INFO("stream: TEST_WEDGE in phase %" B_PRIu32 "\n",
				sStream.phase);
			sStream.keepDma = true;
			sStream.lastError = B_TIMED_OUT;
			sStream.phase = WAVE511_PHASE_FAILED;
			return B_OK;
		case WAVE511_STREAM_INFO:
		{
			if (buffer == NULL || length < sizeof(wave511_stream_info)
				|| !IS_USER_ADDRESS(buffer))
				return B_BAD_VALUE;
			wave511_stream_info info;
			stream_info(sStream, info);
			return user_memcpy(buffer, &info, sizeof(info));
		}
	}
	return B_DEV_INVALID_IOCTL;
}


status_t
wave511_stream_control(uint32 op, void* buffer, size_t length)
{
	mutex_lock(&sStreamLock);
	bigtime_t now = system_time();
	if (sStream.active && sStream.lastCall != 0
		&& now - sStream.lastCall > sStream.maxIdle)
		sStream.maxIdle = now - sStream.lastCall;
	status_t status = stream_control_locked(op, buffer, length);
	if (sStream.active)
		sStream.lastCall = system_time();
	mutex_unlock(&sStreamLock);
	return status;
}
