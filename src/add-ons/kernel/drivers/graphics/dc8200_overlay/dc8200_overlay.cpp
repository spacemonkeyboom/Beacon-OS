/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Copyright 2026, The Beacon Project.
 *
 * dc8200_overlay: driver for the StarFive JH7110 DC8200 overlay plane 0.
 * Version 1 (test): puts one static picture (NV12, I420, YUY2 or XRGB)
 * on overlay 0 of display 0, above the desktop or, with
 * DC8200_SHOW_KEYED, under it with the desktop colour-keyed out (the
 * Haiku overlay model). It also has a memory benchmark for the
 * framebuffer path (cached+Flush64 vs the uncached DDR alias).
 * Version 2 (streaming, for video players): ALLOC hands out picture
 * buffers through the uncached alias, CONFIGURE places/scales/keys the
 * plane, FLIP swaps the shown buffer at vsync (see the ioctl header).
 *
 * It is NOT an accelerant and does not touch the display mode, the
 * clocks, HDMI or the primary plane's address. The display must already
 * be running (boot loader BEACON_DC_REPLAY).
 *
 * The programming order and the register facts follow the VeriSilicon
 * DRM driver (vs_dc_hw.c plane_commit / plane_ex_commit and vs_dc.c
 * vs_dc_commit, GPL-2.0); see dc8200_regs.h and THIRD_PARTY.md. This
 * file is therefore GPL-2.0. The ioctl header is MIT.
 *
 * Cache: the DC8200 does not snoop the SiFive L2. The picture is written
 * through the cached kernel mapping and pushed out with one Flush64
 * store per 64-byte line (ccache 0x02010000 + 0x200, memory-port
 * address), before the plane is enabled. The DC is programmed with the
 * memory-port address, never the 0x4_0000_0000 alias.
 */


#include <Drivers.h>
#include <KernelExport.h>
#include <OS.h>
#include <SupportDefs.h>

#include <beacon_dma_pool.h>
#include <boot_item.h>
#include <kernel.h>
#include <frame_buffer_console.h>
#include <lock.h>
#include <util/AutoLock.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dc8200_overlay_ioctl.h"
#include "dc8200_regs.h"


#define DEVICE_NAME	"misc/dc8200_overlay"
#define CAPTURE_DEVICE_NAME	"misc/dc8200_overlay_capture"
// SoC-neutral names (headers/private/drivers/video_overlay_ioctl.h, same
// ABI): the same two devices; the owner device stays exclusive across both
// names.
#define GENERIC_DEVICE_NAME	"misc/video_overlay"
#define GENERIC_CAPTURE_DEVICE_NAME	"misc/video_overlay_capture"
#define INFO(x...)	dprintf("dc8200_overlay: " x)
#define ERROR(x...)	dprintf("dc8200_overlay: ERROR: " x)


int32 api_version = B_CUR_DRIVER_API_VERSION;


// JH7110 facts that are not DC registers (Beacon constants, also used by
// the boot loader and the Wave511 driver).
static const phys_addr_t kPmuBase = 0x17030000;
static const uint32 kPmuPowerMode = 0x80;
static const uint32 kPmuVoutOn = 1u << 4;
static const phys_addr_t kCcacheBase = 0x02010000;
static const uint32 kCcacheFlush64 = 0x200;
static const uint32 kCacheLine = 64;
// Uncached "system port" view of the DDR (JH7110 TRM table 2-4).
static const uint64 kUncachedAlias = 0x400000000ULL;
static const uint64 kFourGiB = 0x100000000ULL;

static const uint32 kMaxWidth = 1920;
static const uint32 kMaxHeight = 1088;
static const size_t kMaxBuffer = 8 * 1024 * 1024;
static const size_t kMaxBench = 8 * 1024 * 1024;
static const size_t kDefaultBench = 4 * 1024 * 1024;
// A few frames at 60 Hz: the scanout has left the old buffer by then.
static const bigtime_t kScanoutDrain = 50000;


static const char* sDeviceNames[] = { DEVICE_NAME, CAPTURE_DEVICE_NAME,
	GENERIC_DEVICE_NAME, GENERIC_CAPTURE_DEVICE_NAME, NULL };

static mutex sLock = MUTEX_INITIALIZER("dc8200_overlay");
static int32 sOpenCount = 0;

static area_id sDcArea = -1;
static volatile uint32* sDc = NULL;
static area_id sCcacheArea = -1;
static volatile uint64* sFlush64 = NULL;
static area_id sPmuArea = -1;
static volatile uint32* sPmu = NULL;
static uint64 sBootFrameBuffer = 0;

// What is on the overlay now.
struct overlay_state {
	bool		visible;
	bool		keyed;
	area_id		area;			// version-1 picture (freed on hide)
	phys_addr_t	physical;
	size_t		size;
	uint32		savedFbBgColor;
	// Registers saved at the first SHOW, put back by HIDE.
	uint32		savedOvConfig;
	uint32		savedOvConfigEx;
	uint32		savedFbConfig;
	uint32		savedFbConfigEx;
	uint32		savedFbColorKey;
	uint32		savedFbColorKeyHigh;
	bool		pooled;			// picture is a Beacon DMA pool block
};

static overlay_state sState = { false, false, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0 };

// Version 2 buffer pool: allocated once, kept until the driver unloads
// (a client's clone of the alias area may outlive its file descriptor;
// the pages must never go back to the system while it can write them).
static const size_t kPoolSize = 4 * (1920 * 1088 * 3 / 2);	// 4 x NV12 1080p
// Version 3 (2026-12-07): the scan-out pool, four XRGB 1920x1088 frames a
// fullscreen GL app renders into with the GPU (DC8200_ALLOC_SCANOUT).
// Allocated at the first such ALLOC only, from the Beacon DMA pool only
// (31.9 MiB; no create_area() fallback, that would eat contiguous memory
// below 4 GiB the system needs), and kept like the video pool. Four, not
// three: without a usable line counter WAIT_FLIP waits a whole frame period
// after a flip, and with three buffers that held a 1080p GL game near
// 52 fps (the buffer replaced by flip N could not be drawn into until 17.7 ms
// after flip N); the fourth gives the GPU a frame of slack.
static const size_t kScanoutPoolSize = 4 * (1920 * 4 * 1088);

struct buffer_pool {
	const char*	name;
	size_t		size;
	area_id		area;			// contiguous, cached kernel map
	phys_addr_t	physical;
	area_id		alias;			// uncached alias, B_CLONEABLE_AREA
	volatile uint64* aliasVirt;
	bool		handedOut;
	bool		pooled;			// area is a Beacon DMA pool block
	bool		poolOnly;		// never a create_area() fallback
};

static buffer_pool sVideoPool = { "dc8200 overlay pool", kPoolSize, -1, 0,
	-1, NULL, false, false, false };
static buffer_pool sScanoutPool = { "dc8200 scan-out pool", kScanoutPoolSize,
	-1, 0, -1, NULL, false, false, true };
static buffer_pool* sPool = &sVideoPool;	// the one the stream uses

// Beacon DMA pool (2026-12-05): contiguous memory below 4 GiB the kernel
// reserves at boot (src/system/kernel/vm/beacon_dma_pool.cpp,
// docs/beacon/DMA-POOL.md). Seen on the Orange Pi RV after hours of
// Netfarer: "vm_page_allocate_page_run(): Failed to allocate run of length
// 3060" and "pool: create_area failed: Out of memory": a fresh 12 MiB run
// below 4 GiB no longer existed. Buffers now come from the pool first;
// without a pool (or when it is full) create_area() as before.
static const area_id kPooledArea = 0x7fffffff;	// not a real area id
static beacon_dma_pool_module_info* sDmaPool = NULL;
static bool sDmaPoolTried = false;


// Caller holds sLock.
static beacon_dma_pool_module_info*
dma_pool()
{
	if (!sDmaPoolTried) {
		sDmaPoolTried = true;
		if (get_module(BEACON_DMA_POOL_MODULE_NAME,
				(module_info**)&sDmaPool) != B_OK) {
			sDmaPool = NULL;
			INFO("no Beacon DMA pool; using contiguous areas\n");
		}
	}
	return sDmaPool;
}


/*!	One physically contiguous buffer below 4 GiB: a pool block, else a
	B_32_BIT_CONTIGUOUS area. On success `area` is a real area id, or
	kPooledArea with `pooled` set. Caller holds sLock.
*/
static status_t
contiguous_alloc(const char* name, size_t size, uint32 poolFlags,
	area_id& area, void*& virt, phys_addr_t& physical, bool& pooled)
{
	size = (size + B_PAGE_SIZE - 1) & ~(size_t)(B_PAGE_SIZE - 1);
	pooled = false;
	beacon_dma_pool_module_info* pool = dma_pool();
	if (pool != NULL) {
		beacon_dma_block block;
		if (pool->alloc(size, poolFlags, name, &block) == B_OK) {
			if (block.phys + block.size <= kFourGiB) {
				area = kPooledArea;
				virt = block.virt;
				physical = block.phys;
				pooled = true;
				return B_OK;
			}
			pool->free(&block);
		}
		INFO("%s: %zu KiB not in the DMA pool, trying a contiguous area\n",
			name, size / 1024);
	}

	area = create_area(name, &virt, B_ANY_KERNEL_ADDRESS, size,
		B_32_BIT_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
	if (area < 0)
		return area;
	physical_entry entry;
	status_t status = get_memory_map(virt, size, &entry, 1);
	if (status != B_OK || entry.size < size
		|| entry.address + size > kFourGiB) {
		delete_area(area);
		area = -1;
		return status != B_OK ? status : B_BAD_ADDRESS;
	}
	physical = entry.address;
	return B_OK;
}


// Caller holds sLock.
static void
contiguous_free(area_id area, phys_addr_t physical, size_t size, bool pooled)
{
	if (pooled) {
		size = (size + B_PAGE_SIZE - 1) & ~(size_t)(B_PAGE_SIZE - 1);
		beacon_dma_block block = { physical, NULL, size };
		if (sDmaPool != NULL)
			sDmaPool->free(&block);
	} else if (area >= 0)
		delete_area(area);
}

struct stream_state {
	bool		allocated;
	uint32		format;
	uint32		width;
	uint32		height;
	uint32		count;
	uint32		bufferSize;
	uint32		bpr;
	uint32		chromaOffset;
	uint32		chromaBpr;
	uint32		crOffset;
	// current configuration
	bool		configured;
	dc8200_overlay_config config;
	bigtime_t	lastFlip;
	// version 3
	bool		watchdog;		// DC8200_CONFIG_WATCHDOG
	bool		watchdogHidden;	// hidden by it; the next FLIP shows again
	bigtime_t	lastActivity;	// last FLIP or CONFIGURE
	uint32		flipLine;		// display line at the last FLIP
	// version 4
	uint32		flipCount;		// for capture clients
};

// Version 3: the display's line counter (DC_DISPLAY_CURRENT_LOCATION in
// the VeriSilicon register list; the layout is checked at run time, see
// probe_scanline()) tells when a FLIP has been latched.
static const uint32 kDcDisplayCurrentLocation = 0x1450;
static int32 sLineShift = -2;			// -2 not probed, -1 unusable, 0/16
static bigtime_t sFramePeriod = 16667;	// measured by probe_scanline()
static thread_id sWatchdogThread = -1;
static volatile bool sWatchdogQuit = false;

static uint32 current_line();
static void start_watchdog();

static stream_state sStream;



// #pragma mark - io helpers


static inline void
io_fence()
{
	__asm__ __volatile__("fence iorw, iorw" ::: "memory");
}


static inline uint32
rd(uint32 offset)
{
	io_fence();
	return sDc[offset / 4];
}


static inline void
wr(uint32 offset, uint32 value)
{
	sDc[offset / 4] = value;
	io_fence();
}


static void
flush_phys(phys_addr_t address, size_t size)
{
	io_fence();
	phys_addr_t line = address & ~(phys_addr_t)(kCacheLine - 1);
	phys_addr_t end = address + size;
	for (; line < end; line += kCacheLine) {
		*sFlush64 = line;
		io_fence();
	}
}


static area_id
map_regs(const char* name, phys_addr_t base, size_t size, void** address)
{
	return map_physical_memory(name, base, size, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, address);
}


static void
unmap_all()
{
	if (sDcArea >= 0)
		delete_area(sDcArea);
	if (sCcacheArea >= 0)
		delete_area(sCcacheArea);
	if (sPmuArea >= 0)
		delete_area(sPmuArea);
	sDcArea = sCcacheArea = sPmuArea = -1;
	sDc = NULL;
	sFlush64 = NULL;
	sPmu = NULL;
}


// #pragma mark - commit bracket (vs_dc_commit)


// Linux: dc_hw_enable_shadow_register(false). The panel "hold" bit keeps
// the DC from latching half-written shadow registers at vsync.
static void
commit_begin(bool primaryToo)
{
	wr(kDcPanelConfigEx, rd(kDcPanelConfigEx) | kPanelCfgExHold);
	wr(kDcOvConfig, rd(kDcOvConfig) & ~kOvCfgShadow);
	if (primaryToo)
		wr(kDcFbConfigEx, rd(kDcFbConfigEx) & ~kFbCfgExShadow);
}


// Linux: dc_hw_enable_shadow_register(true): mark the layers valid, then
// drop the hold; the new values take effect at the next vsync.
static void
commit_end(bool primaryToo)
{
	wr(kDcOvConfig, rd(kDcOvConfig) | kOvCfgShadow);
	if (primaryToo)
		wr(kDcFbConfigEx, rd(kDcFbConfigEx) | kFbCfgExShadow);
	wr(kDcPanelConfigEx, rd(kDcPanelConfigEx) & ~kPanelCfgExHold);
}


static void
load_yuv_to_rgb(const int32* t)
{
	wr(kDcOvYuvToRgbCoef0, (0xffff & t[0]) | ((uint32)t[1] << 16));
	wr(kDcOvYuvToRgbCoef1, (0xffff & t[2]) | ((uint32)t[3] << 16));
	wr(kDcOvYuvToRgbCoef2, (0xffff & t[4]) | ((uint32)t[5] << 16));
	wr(kDcOvYuvToRgbCoef3, (0xffff & t[6]) | ((uint32)t[7] << 16));
	wr(kDcOvYuvToRgbCoef4, (uint32)t[8]);
	wr(kDcOvYuvToRgbCoefD0, (uint32)t[9]);
	wr(kDcOvYuvToRgbCoefD1, (uint32)t[10]);
	wr(kDcOvYuvToRgbCoefD2, (uint32)t[11]);
	wr(kDcOvYClampBound, (uint32)t[12] | ((uint32)t[13] << 16));
	wr(kDcOvUvClampBound, (uint32)t[14] | ((uint32)t[15] << 16));
}


static void
load_default_filter()
{
	wr(kDcOvScaleConfig, kOvScaleDefaultTaps);
	wr(kDcOvInitOffset, kOvInitOffsetDefault);
	wr(kDcOvHFilterIndex, 0);
	for (uint32 i = 0; i < B_COUNT_OF(kDc8200HorizontalFilter); i++)
		wr(kDcOvHFilterData, kDc8200HorizontalFilter[i]);
	wr(kDcOvVFilterIndex, 0);
	for (uint32 i = 0; i < B_COUNT_OF(kDc8200VerticalFilter); i++)
		wr(kDcOvVFilterData, kDc8200VerticalFilter[i]);
}


// vs_dc.c calc_factor()
static uint32
scale_factor(uint32 src, uint32 dst)
{
	if (src > 1 && dst > 1)
		return ((src - 1) << 16) / (dst - 1);
	return 1 << 16;
}


// #pragma mark - overlay


static void
release_buffer()
{
	if (sState.area >= 0) {
		contiguous_free(sState.area, sState.physical, sState.size,
			sState.pooled);
	}
	sState.area = -1;
	sState.physical = 0;
	sState.size = 0;
	sState.pooled = false;
}


// Caller holds sLock.
static void
hide_overlay()
{
	if (!sState.visible)
		return;

	bool keyed = sState.keyed;
	commit_begin(keyed);
	wr(kDcOvConfigEx, sState.savedOvConfigEx);
	if (keyed) {
		wr(kDcFbBgColor, sState.savedFbBgColor);
		wr(kDcFbColorKey, sState.savedFbColorKey);
		wr(kDcFbColorKeyHigh, sState.savedFbColorKeyHigh);
		wr(kDcFbConfig, sState.savedFbConfig);
		wr(kDcFbConfigEx, sState.savedFbConfigEx & ~kFbCfgExShadow);
	}
	wr(kDcOvConfig, sState.savedOvConfig & ~(kOvCfgShadow | kOvCfgEnable));
	commit_end(keyed);

	sState.visible = false;
	sState.keyed = false;

	// The DC only reads memory, but do not hand the pages back while the
	// scanout might still fetch the old picture. (Version-2 pool pages are
	// never handed back, so no wait is needed for them.)
	if (sState.area >= 0) {
		snooze(kScanoutDrain);
		release_buffer();
	}
	INFO("overlay hidden, registers restored\n");
}


static status_t
check_show(const dc8200_overlay_show& s, size_t& size, uint32& chromaOffset,
	uint32& crOffset)
{
	if (s.width < 16 || s.height < 16 || s.width > kMaxWidth
		|| s.height > kMaxHeight)
		return B_BAD_VALUE;
	if (s.bytes_per_row == 0 || (s.bytes_per_row % kDcPitchAlignment) != 0
		|| s.bytes_per_row > 4 * kMaxWidth)
		return B_BAD_VALUE;

	uint32 bpr = s.bytes_per_row;
	uint32 h = s.height;
	chromaOffset = crOffset = 0;
	switch (s.format) {
		case DC8200_FMT_NV12:
			if ((s.width & 1) || (h & 1) || bpr < s.width)
				return B_BAD_VALUE;
			chromaOffset = bpr * h;
			size = (size_t)bpr * h + (size_t)bpr * (h / 2);
			break;
		case DC8200_FMT_I420:
			// chroma stride bpr/2 must stay 32-byte aligned
			if ((s.width & 1) || (h & 1) || bpr < s.width
				|| ((bpr / 2) % kDcPitchAlignment) != 0)
				return B_BAD_VALUE;
			chromaOffset = bpr * h;
			crOffset = chromaOffset + (bpr / 2) * (h / 2);
			size = (size_t)bpr * h + (size_t)bpr * (h / 2);
			break;
		case DC8200_FMT_YUY2:
			if ((s.width & 1) || bpr < (uint32)s.width * 2)
				return B_BAD_VALUE;
			size = (size_t)bpr * h;
			break;
		case DC8200_FMT_XRGB:
			if (bpr < (uint32)s.width * 4)
				return B_BAD_VALUE;
			size = (size_t)bpr * h;
			break;
		default:
			return B_BAD_VALUE;
	}
	if (size > kMaxBuffer || s.data == NULL || s.data_size < size)
		return B_BAD_VALUE;

	// The on-screen rectangle must lie inside display 0's active area.
	uint32 activeW = rd(kDcDisplayH) & 0xffff;
	uint32 activeH = rd(kDcDisplayV) & 0xffff;
	if (s.dst_x < 0 || s.dst_y < 0 || s.dst_width < 16 || s.dst_height < 16
		|| (uint32)s.dst_x + s.dst_width > activeW
		|| (uint32)s.dst_y + s.dst_height > activeH)
		return B_BAD_VALUE;

	// Scaler range of overlay 0: 1/3x .. 10x per axis.
	if ((uint32)s.dst_width * 3 < s.width || (uint32)s.dst_height * 3 < s.height
		|| s.dst_width > (uint32)s.width * 10
		|| s.dst_height > (uint32)s.height * 10)
		return B_BAD_VALUE;
	return B_OK;
}


// Caller holds sLock.
static status_t
show_overlay(dc8200_overlay_show& s)
{
	size_t size;
	uint32 chromaOffset;
	uint32 crOffset;
	status_t status = check_show(s, size, chromaOffset, crOffset);
	if (status != B_OK)
		return status;

	hide_overlay();
	sStream.configured = false;
	sStream.allocated = false;

	size_t areaSize = (size + B_PAGE_SIZE - 1) & ~(size_t)(B_PAGE_SIZE - 1);
	void* virt = NULL;
	area_id area = -1;
	phys_addr_t physical = 0;
	bool pooled = false;
	status = contiguous_alloc("dc8200 overlay picture", areaSize, 0, area,
		virt, physical, pooled);
	if (status != B_OK)
		return status;

	status = user_memcpy(virt, s.data, size);
	if (status != B_OK) {
		contiguous_free(area, physical, areaSize, pooled);
		return status;
	}
	// Push the picture (and the kernel's page clearing) out of the L2.
	flush_phys(physical, areaSize);

	sState.area = area;
	sState.physical = physical;
	sState.size = areaSize;
	sState.pooled = pooled;

	bool keyed = (s.flags & DC8200_SHOW_KEYED) != 0;
	sState.savedOvConfig = rd(kDcOvConfig);
	sState.savedOvConfigEx = rd(kDcOvConfigEx);
	sState.savedFbConfig = rd(kDcFbConfig);
	sState.savedFbConfigEx = rd(kDcFbConfigEx);
	sState.savedFbColorKey = rd(kDcFbColorKey);
	sState.savedFbColorKeyHigh = rd(kDcFbColorKeyHigh);
	sState.savedFbBgColor = rd(kDcFbBgColor);

	uint32 y = (uint32)physical;
	uint32 bpr = s.bytes_per_row;
	uint32 format = 0;
	uint32 u = 0, v = 0, uStride = 0, vStride = 0;
	bool yuv = true;
	switch (s.format) {
		case DC8200_FMT_NV12:
			format = kDcFormatNV12;
			u = y + chromaOffset;
			uStride = bpr;
			break;
		case DC8200_FMT_I420:
			// DRM YUV420 -> FORMAT_YV12 with U = plane 1, V = plane 2
			format = kDcFormatYV12;
			u = y + chromaOffset;
			v = y + crOffset;
			uStride = vStride = bpr / 2;
			break;
		case DC8200_FMT_YUY2:
			format = kDcFormatYUY2;
			break;
		case DC8200_FMT_XRGB:
			format = kDcFormatX8R8G8B8;
			yuv = false;
			break;
	}
	uint32 colorSpace = (s.flags & DC8200_SHOW_BT601) != 0
		? kDcColorSpace601 : kDcColorSpace709;
	bool scaling = s.dst_width != s.width || s.dst_height != s.height;

	commit_begin(keyed);

	// plane_ex_commit: conversion setup first.
	uint32 config = kOvCfgEnable | (format << kOvCfgFormatShift);
	if (yuv) {
		config |= kOvCfgYuvConvert | (colorSpace << kOvCfgColorSpaceShift);
		load_yuv_to_rgb(colorSpace == kDcColorSpace601
			? kDcYuv601ToRgb : kDcYuv709ToRgb);
	}
	// RGB: Linux sets kOvCfgRgbConvert together with a BT.709->BT.2020
	// matrix loaded at init. U-Boot's primary plane uses neither, so the
	// test leaves both off to look like the desktop.

	// plane_commit: buffer.
	wr(kDcOvAddress, y);
	wr(kDcOvUAddress, u);
	wr(kDcOvVAddress, v);
	wr(kDcOvStride, bpr);
	wr(kDcOvUStride, uStride);
	wr(kDcOvVStride, vStride);
	wr(kDcOvSize, (uint32)s.width | ((uint32)s.height << 15));
	wr(kDcOvWaterMark, 0);
	wr(kDcOvColorKey, 0);
	wr(kDcOvColorKeyHigh, 0);

	// Scaler.
	load_default_filter();
	if (scaling) {
		wr(kDcOvScaleFactorX, scale_factor(s.width, s.dst_width));
		wr(kDcOvScaleFactorY, scale_factor(s.height, s.dst_height));
		wr(kDcOvScaleConfig, kOvScaleDefaultTaps | kOvScaleEnable);
	} else {
		wr(kDcOvScaleFactorX, 1 << 16);
		wr(kDcOvScaleFactorY, 1 << 16);
	}

	// Position: end coordinates are exclusive (DRM dst x2/y2).
	wr(kDcOvTopLeft, (uint32)s.dst_x | ((uint32)s.dst_y << 15));
	wr(kDcOvBottomRight, ((uint32)s.dst_x + s.dst_width)
		| (((uint32)s.dst_y + s.dst_height) << 15));

	// Opaque: out = 1.0 * overlay.
	wr(kDcOvSrcGlobalColor, 0xffu << 24);
	wr(kDcOvDstGlobalColor, 0xffu << 24);
	wr(kDcOvBlendConfig, kDcBlendPixelNone);

	if (keyed) {
		// Overlay at the bottom (zpos 0), desktop above it (zpos 1) and
		// transparent wherever its pixel equals the key colour. The
		// primary format becomes XRGB so app_server's alpha byte is
		// ignored.
		uint32 key = s.key_color & 0x00ffffff;
		wr(kDcFbColorKey, key);
		wr(kDcFbColorKeyHigh, key | 0xff000000);
		uint32 fb = sState.savedFbConfig
			& ~(kFbCfgFormatMask | kFbCfgTransparencyMask);
		fb |= (kDcFormatX8R8G8B8 << kFbCfgFormatShift)
			| (kDcTransparencyKey << kFbCfgTransparencyShift);
		wr(kDcFbConfig, fb);
		uint32 fbEx = sState.savedFbConfigEx
			& ~(kFbCfgExZposMask | kFbCfgExShadow);
		wr(kDcFbConfigEx, fbEx | (1u << kFbCfgExZposShift));
		wr(kDcOvConfigEx, 0);
	} else {
		// Above the desktop, display 0 (what U-Boot set up: zpos 1).
		wr(kDcOvConfigEx, 1);
	}

	wr(kDcOvConfig, config);
	commit_end(keyed);

	sState.visible = true;
	sState.keyed = keyed;
	s.buffer_physical = physical;

	INFO("overlay shown: fmt %" B_PRIu32 " %ux%u bpr %" B_PRIu32
		" at %" B_PRId32 ",%" B_PRId32 " size %ux%u%s%s buffer %#"
		B_PRIxPHYSADDR " config %#" B_PRIx32 "\n", s.format, s.width,
		s.height, bpr, s.dst_x, s.dst_y, s.dst_width, s.dst_height,
		scaling ? " scaled" : "", keyed ? " keyed" : "", physical,
		rd(kDcOvConfig));
	return B_OK;
}


// #pragma mark - version 2: streaming


static bool
format_geometry(uint32 format, uint32 width, uint32 height, uint32& bpr,
	uint32& chromaOffset, uint32& chromaBpr, uint32& crOffset, size_t& size)
{
	chromaOffset = chromaBpr = crOffset = 0;
	switch (format) {
		case DC8200_FMT_NV12:
			bpr = (width + 63) & ~63u;
			chromaOffset = bpr * height;
			chromaBpr = bpr;
			size = (size_t)bpr * height * 3 / 2;
			return true;
		case DC8200_FMT_I420:
			// luma stride multiple of 64, so the chroma stride (bpr/2) stays
			// 32-byte aligned (the DC's pitch alignment)
			bpr = (width + 63) & ~63u;
			chromaOffset = bpr * height;
			chromaBpr = bpr / 2;
			crOffset = chromaOffset + chromaBpr * (height / 2);
			size = (size_t)bpr * height * 3 / 2;
			return true;
		case DC8200_FMT_YUY2:
			bpr = (width * 2 + 63) & ~63u;
			size = (size_t)bpr * height;
			return true;
		case DC8200_FMT_XRGB:
			bpr = (width * 4 + 63) & ~63u;
			size = (size_t)bpr * height;
			return true;
	}
	return false;
}


// Caller holds sLock.
static status_t
ensure_pool(buffer_pool& pool)
{
	if (pool.area >= 0)
		return B_OK;
	if (pool.poolOnly && dma_pool() == NULL) {
		ERROR("%s: no Beacon DMA pool\n", pool.name);
		return B_NO_MEMORY;
	}

	void* virt = NULL;
	area_id area = -1;
	physical_entry entry;
	bool pooled = false;
	// Long-lived: kept until the driver unloads (or for good, see
	// uninit_driver()), so it goes to the top of the DMA pool.
	// Cleared: a userland clone of the alias must not see what an earlier
	// user of these pages (e.g. a Wave511 stream) left there.
	status_t status = contiguous_alloc(pool.name, pool.size,
		BEACON_DMA_LONG_LIVED | BEACON_DMA_CLEAR, area, virt, entry.address,
		pooled);
	if (status == B_OK && pool.poolOnly && !pooled) {
		// not out of the DMA pool: give it back, fail (the client falls back)
		contiguous_free(area, entry.address, pool.size, pooled);
		status = B_NO_MEMORY;
	}
	if (status != B_OK) {
		ERROR("%s: allocation failed: %s\n", pool.name, strerror(status));
		return status;
	}
	// No dirty line of the pool may be left in the L2: from now on the
	// pages are only written through the uncached alias, and a later
	// write-back would overwrite those writes.
	flush_phys(entry.address, pool.size);

	void* aliasVirt = NULL;
	area_id alias = map_physical_memory(&pool == &sScanoutPool
			? "dc8200 scan-out buffers" : "dc8200 overlay buffers",
		entry.address + kUncachedAlias, pool.size, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA | B_CLONEABLE_AREA,
		&aliasVirt);
	if (alias < 0) {
		ERROR("%s: alias map failed: %s\n", pool.name, strerror(alias));
		contiguous_free(area, entry.address, pool.size, pooled);
		return alias;
	}
	pool.area = area;
	pool.pooled = pooled;
	pool.physical = entry.address;
	pool.alias = alias;
	pool.aliasVirt = (volatile uint64*)aliasVirt;
	INFO("%s: %zu bytes at %#" B_PRIxPHYSADDR " (%s)\n", pool.name,
		pool.size, entry.address,
		pooled ? "Beacon DMA pool" : "contiguous area");
	return B_OK;
}


// Black, so a buffer shown before the first picture arrives is not noise.
static void
fill_black(uint32 index)
{
	uint8* base = (uint8*)sPool->aliasVirt
		+ (size_t)index * sStream.bufferSize;
	volatile uint64* p = (volatile uint64*)base;
	size_t lumaWords;
	uint64 luma, chroma = 0x8080808080808080ULL;
	switch (sStream.format) {
		case DC8200_FMT_NV12:
		case DC8200_FMT_I420:
			luma = 0x1010101010101010ULL;
			lumaWords = (size_t)sStream.chromaOffset / 8;
			break;
		case DC8200_FMT_YUY2:
			luma = chroma = 0x8010801080108010ULL;
			lumaWords = (size_t)sStream.bpr * sStream.height / 8;
			break;
		default:
			luma = chroma = 0;
			lumaWords = (size_t)sStream.bpr * sStream.height / 8;
			break;
	}
	size_t words = (size_t)sStream.bufferSize / 8;
	for (size_t i = 0; i < words; i++)
		p[i] = i < lumaWords ? luma : chroma;
	io_fence();
}


// Caller holds sLock.
static status_t
stream_alloc(dc8200_overlay_alloc& a)
{
	uint32 bpr, chromaOffset, chromaBpr, crOffset;
	size_t size;
	if (a.width < 16 || a.height < 16 || a.width > kMaxWidth
		|| a.height > kMaxHeight || (a.width & 1) || (a.height & 1)
		|| !format_geometry(a.format, a.width, a.height, bpr, chromaOffset,
			chromaBpr, crOffset, size))
		return B_BAD_VALUE;
	size_t bufferSize = (size + B_PAGE_SIZE - 1) & ~(size_t)(B_PAGE_SIZE - 1);
	uint32 count = a.count < 1 ? 1 : (a.count > 4 ? 4 : a.count);
	if ((a.flags & ~(uint32)DC8200_ALLOC_SCANOUT) != 0)
		return B_BAD_VALUE;
	// version 3: the scan-out pool, XRGB only
	buffer_pool& pool = (a.flags & DC8200_ALLOC_SCANOUT) != 0
		? sScanoutPool : sVideoPool;
	if (&pool == &sScanoutPool && a.format != DC8200_FMT_XRGB)
		return B_BAD_VALUE;
	if (bufferSize > pool.size)
		return B_BAD_VALUE;
	while ((size_t)count * bufferSize > pool.size)
		count--;

	// A new geometry while shown: hide first, the old layout is gone.
	hide_overlay();
	status_t status = ensure_pool(pool);
	if (status != B_OK)
		return status;
	sPool = &pool;

	memset(&sStream, 0, sizeof(sStream));
	sStream.allocated = true;
	sStream.format = a.format;
	sStream.width = a.width;
	sStream.height = a.height;
	sStream.count = count;
	sStream.bufferSize = (uint32)bufferSize;
	sStream.bpr = bpr;
	sStream.chromaOffset = chromaOffset;
	sStream.chromaBpr = chromaBpr;
	sStream.crOffset = crOffset;
	for (uint32 i = 0; i < count; i++)
		fill_black(i);
	pool.handedOut = true;

	a.count = count;
	a.area = pool.alias;
	a.area_size = (uint32)pool.size;
	a.buffer_size = (uint32)bufferSize;
	a.bytes_per_row = bpr;
	a.chroma_offset = chromaOffset;
	a.chroma_bytes_per_row = chromaBpr;
	a.cr_offset = crOffset;
	INFO("alloc: fmt %" B_PRIu32 " %ux%u bpr %" B_PRIu32 ", %" B_PRIu32
		" buffers of %zu bytes\n", a.format, a.width, a.height, bpr, count,
		bufferSize);
	return B_OK;
}


// Plane addresses of buffer 'index' with the configured crop.
static void
stream_addresses(uint32 index, const dc8200_overlay_config& c, uint32& y,
	uint32& u, uint32& v)
{
	uint32 base = (uint32)(sPool->physical + (phys_addr_t)index
		* sStream.bufferSize);
	uint32 sx = c.src_x, sy = c.src_y;
	u = v = 0;
	switch (sStream.format) {
		case DC8200_FMT_NV12:
			y = base + sy * sStream.bpr + sx;
			u = base + sStream.chromaOffset + (sy / 2) * sStream.chromaBpr + sx;
			break;
		case DC8200_FMT_I420:
			y = base + sy * sStream.bpr + sx;
			u = base + sStream.chromaOffset + (sy / 2) * sStream.chromaBpr
				+ sx / 2;
			v = base + sStream.crOffset + (sy / 2) * sStream.chromaBpr + sx / 2;
			break;
		case DC8200_FMT_YUY2:
			y = base + sy * sStream.bpr + sx * 2;
			break;
		default:
			y = base + sy * sStream.bpr + sx * 4;
			break;
	}
}


// Caller holds sLock.
static status_t
stream_configure(dc8200_overlay_config c)
{
	if (!sStream.allocated)
		return B_NO_INIT;
	if ((c.flags & DC8200_CONFIG_VISIBLE) == 0) {
		hide_overlay();
		sStream.configured = false;
		sStream.watchdogHidden = false;
		return B_OK;
	}
	if (c.buffer >= sStream.count)
		return B_BAD_VALUE;

	// Source crop.
	if (c.src_width == 0 || c.src_height == 0) {
		c.src_x = c.src_y = 0;
		c.src_width = sStream.width;
		c.src_height = sStream.height;
	}
	bool yuv420 = sStream.format == DC8200_FMT_NV12
		|| sStream.format == DC8200_FMT_I420;
	uint32 xAlign = yuv420 ? 128 : 32;
	if ((c.src_x % xAlign) != 0 || (c.src_y & 1) != 0
		|| c.src_width < 16 || c.src_height < 16
		|| (uint32)c.src_x + c.src_width > sStream.width
		|| (uint32)c.src_y + c.src_height > sStream.height
		|| (yuv420 && ((c.src_width & 1) || (c.src_height & 1))))
		return B_BAD_VALUE;

	// Screen rectangle and scaler range (1/3x .. 10x per axis).
	uint32 activeW = rd(kDcDisplayH) & 0xffff;
	uint32 activeH = rd(kDcDisplayV) & 0xffff;
	if (c.dst_x < 0 || c.dst_y < 0 || c.dst_width < 16 || c.dst_height < 16
		|| (uint32)c.dst_x + c.dst_width > activeW
		|| (uint32)c.dst_y + c.dst_height > activeH)
		return B_BAD_VALUE;
	if ((uint32)c.dst_width * 3 < c.src_width
		|| (uint32)c.dst_height * 3 < c.src_height
		|| c.dst_width > (uint32)c.src_width * 10
		|| c.dst_height > (uint32)c.src_height * 10)
		return B_BAD_VALUE;

	bool keyed = (c.flags & DC8200_CONFIG_KEYED) != 0;
	if (sState.visible && sState.keyed != keyed)
		hide_overlay();

	bool first = !sState.visible;
	if (first) {
		sState.savedOvConfig = rd(kDcOvConfig);
		sState.savedOvConfigEx = rd(kDcOvConfigEx);
		sState.savedFbConfig = rd(kDcFbConfig);
		sState.savedFbConfigEx = rd(kDcFbConfigEx);
		sState.savedFbColorKey = rd(kDcFbColorKey);
		sState.savedFbColorKeyHigh = rd(kDcFbColorKeyHigh);
		sState.savedFbBgColor = rd(kDcFbBgColor);
	}

	uint32 format = 0, uStride = 0, vStride = 0;
	bool yuv = true;
	switch (sStream.format) {
		case DC8200_FMT_NV12:
			format = kDcFormatNV12;
			uStride = sStream.chromaBpr;
			break;
		case DC8200_FMT_I420:
			format = kDcFormatYV12;
			uStride = vStride = sStream.chromaBpr;
			break;
		case DC8200_FMT_YUY2:
			format = kDcFormatYUY2;
			break;
		default:
			format = kDcFormatX8R8G8B8;
			yuv = false;
			break;
	}
	uint32 colorSpace = (c.flags & DC8200_CONFIG_BT601) != 0
		? kDcColorSpace601 : kDcColorSpace709;
	bool scaling = c.dst_width != c.src_width || c.dst_height != c.src_height;
	uint32 y, u, v;
	stream_addresses(c.buffer, c, y, u, v);

	commit_begin(keyed);

	uint32 config = kOvCfgEnable | (format << kOvCfgFormatShift);
	if (yuv) {
		config |= kOvCfgYuvConvert | (colorSpace << kOvCfgColorSpaceShift);
		load_yuv_to_rgb(colorSpace == kDcColorSpace601
			? kDcYuv601ToRgb : kDcYuv709ToRgb);
	}
	wr(kDcOvAddress, y);
	wr(kDcOvUAddress, u);
	wr(kDcOvVAddress, v);
	wr(kDcOvStride, sStream.bpr);
	wr(kDcOvUStride, uStride);
	wr(kDcOvVStride, vStride);
	wr(kDcOvSize, (uint32)c.src_width | ((uint32)c.src_height << 15));
	wr(kDcOvWaterMark, 0);
	wr(kDcOvColorKey, 0);
	wr(kDcOvColorKeyHigh, 0);

	if (first || scaling)
		load_default_filter();
	if (scaling) {
		wr(kDcOvScaleFactorX, scale_factor(c.src_width, c.dst_width));
		wr(kDcOvScaleFactorY, scale_factor(c.src_height, c.dst_height));
		wr(kDcOvScaleConfig, kOvScaleDefaultTaps | kOvScaleEnable);
	} else {
		wr(kDcOvScaleFactorX, 1 << 16);
		wr(kDcOvScaleFactorY, 1 << 16);
		wr(kDcOvScaleConfig, kOvScaleDefaultTaps);
	}

	wr(kDcOvTopLeft, (uint32)c.dst_x | ((uint32)c.dst_y << 15));
	wr(kDcOvBottomRight, ((uint32)c.dst_x + c.dst_width)
		| (((uint32)c.dst_y + c.dst_height) << 15));

	wr(kDcOvSrcGlobalColor, 0xffu << 24);
	wr(kDcOvDstGlobalColor, 0xffu << 24);
	wr(kDcOvBlendConfig, kDcBlendPixelNone);

	if (keyed) {
		wr(kDcFbColorKey, c.key_low & 0x00ffffff);
		wr(kDcFbColorKeyHigh, (c.key_high & 0x00ffffff) | 0xff000000);
		wr(kDcFbBgColor, c.background & 0x00ffffff);
		uint32 fb = sState.savedFbConfig
			& ~(kFbCfgFormatMask | kFbCfgTransparencyMask);
		fb |= (kDcFormatX8R8G8B8 << kFbCfgFormatShift)
			| (kDcTransparencyKey << kFbCfgTransparencyShift);
		wr(kDcFbConfig, fb);
		uint32 fbEx = sState.savedFbConfigEx
			& ~(kFbCfgExZposMask | kFbCfgExShadow);
		wr(kDcFbConfigEx, fbEx | (1u << kFbCfgExZposShift));
		wr(kDcOvConfigEx, 0);
	} else
		wr(kDcOvConfigEx, 1);

	wr(kDcOvConfig, config);
	commit_end(keyed);

	sState.visible = true;
	sState.keyed = keyed;
	sStream.configured = true;
	sStream.config = c;
	// version 3
	sStream.watchdog = (c.flags & DC8200_CONFIG_WATCHDOG) != 0;
	sStream.watchdogHidden = false;
	sStream.lastActivity = system_time();
	if (sStream.watchdog)
		start_watchdog();
	if (first) {
		INFO("stream shown: fmt %" B_PRIu32 " src %u,%u %ux%u -> %" B_PRId32
			",%" B_PRId32 " %ux%u%s%s\n", sStream.format, c.src_x, c.src_y,
			c.src_width, c.src_height, c.dst_x, c.dst_y, c.dst_width,
			c.dst_height, scaling ? " scaled" : "", keyed ? " keyed" : "");
	}
	return B_OK;
}


// Caller holds sLock.
static status_t
stream_flip(dc8200_overlay_flip& f)
{
	if (!sStream.allocated)
		return B_NO_INIT;
	if (f.buffer >= sStream.count)
		return B_BAD_VALUE;
	f.last_flip = sStream.lastFlip;
	sStream.lastFlip = system_time();
	sStream.flipCount++;
	sStream.lastActivity = sStream.lastFlip;
	sStream.config.buffer = f.buffer;
	if (sStream.watchdogHidden && sStream.configured) {
		// version 3: hidden by the watchdog; the client is back
		sStream.watchdogHidden = false;
		dc8200_overlay_config c = sStream.config;
		status_t status = stream_configure(c);
		sStream.flipLine = current_line();
		return status;
	}
	if (!sState.visible || !sStream.configured)
		return B_OK;

	uint32 y, u, v;
	stream_addresses(f.buffer, sStream.config, y, u, v);
	// Only the overlay's shadow registers: hold, write, mark valid, release.
	wr(kDcPanelConfigEx, rd(kDcPanelConfigEx) | kPanelCfgExHold);
	wr(kDcOvConfig, rd(kDcOvConfig) & ~kOvCfgShadow);
	wr(kDcOvAddress, y);
	wr(kDcOvUAddress, u);
	wr(kDcOvVAddress, v);
	wr(kDcOvConfig, rd(kDcOvConfig) | kOvCfgShadow);
	wr(kDcPanelConfigEx, rd(kDcPanelConfigEx) & ~kPanelCfgExHold);
	sStream.flipLine = current_line();
	return B_OK;
}


// #pragma mark - version 3: flip latch, watchdog


static inline uint32
line_field(uint32 location, int32 shift)
{
	return (location >> shift) & 0xffff;
}


/*!	Finds which half of DC_DISPLAY_CURRENT_LOCATION counts display lines:
	it must stay below the vertical total, take many values and wrap
	around, about once per frame. Measures the frame period on the way.
	Caller holds sLock (~50 ms, once).
*/
static void
probe_scanline()
{
	if (sLineShift != -2)
		return;
	sLineShift = -1;
	uint32 vTotal = (rd(kDcDisplayV) >> 16) & 0xffff;
	if (vTotal < 100)
		return;
	const int32 shifts[] = { 16, 0 };
	for (int32 shift : shifts) {
		uint32 last = line_field(rd(kDcDisplayCurrentLocation), shift);
		uint32 distinct = 0, wraps = 0;
		bigtime_t firstWrap = 0, lastWrap = 0;
		bool bad = false;
		bigtime_t end = system_time() + 50000;
		while (system_time() < end) {
			spin(100);
			uint32 line = line_field(rd(kDcDisplayCurrentLocation), shift);
			if (line > vTotal) {
				bad = true;
				break;
			}
			if (line != last)
				distinct++;
			if (line + vTotal / 2 < last) {
				bigtime_t now = system_time();
				if (wraps++ == 0)
					firstWrap = now;
				lastWrap = now;
			}
			last = line;
		}
		// 50 ms at 24..75 Hz: 1..4 wraps
		if (!bad && distinct > 100 && wraps >= 2 && wraps <= 5) {
			sLineShift = shift;
			bigtime_t period = (lastWrap - firstWrap) / (wraps - 1);
			if (period > 12000 && period < 45000)
				sFramePeriod = period;
			INFO("line counter: bits %" B_PRId32 "..%" B_PRId32 ", frame "
				"period %" B_PRIdBIGTIME " us\n", shift, shift + 15,
				sFramePeriod);
			return;
		}
	}
	INFO("no usable line counter; flips latch after one frame period\n");
}


static uint32
current_line()
{
	if (sLineShift < 0)
		return 0;
	return line_field(rd(kDcDisplayCurrentLocation), sLineShift);
}


/*!	Waits until the last FLIP has been latched: the line counter wrapped
	and the new frame's active lines started (so the buffer shown before
	is no longer read), or, without a usable counter, one frame period
	(plus 1 ms) after the FLIP. Caller holds sLock; released while waiting.
*/
static status_t
stream_wait_flip(dc8200_overlay_wait_flip& w)
{
	if (!sStream.allocated)
		return B_NO_INIT;
	probe_scanline();
	w.frame_period = sFramePeriod;
	bigtime_t flipTime = sStream.lastFlip;
	uint32 line = sStream.flipLine;
	int32 shift = sLineShift;
	uint32 vTotal = (rd(kDcDisplayV) >> 16) & 0xffff;
	uint32 vActive = rd(kDcDisplayV) & 0xffff;
	uint32 activeStart = vTotal > vActive ? vTotal - vActive : 0;
	bigtime_t deadline = system_time() + (w.timeout > 0 ? w.timeout : 0);
	bigtime_t fallback = flipTime + sFramePeriod + 1000;
	bool visible = sState.visible;

	mutex_unlock(&sLock);
	status_t status = B_OK;
	if (shift < 0 || !visible) {
		w.method = DC8200_LATCH_TIMED;
		bigtime_t until = fallback;
		if (until > deadline) {
			until = deadline;
			status = B_TIMED_OUT;
		}
		if (until > system_time())
			snooze_until(until, B_SYSTEM_TIMEBASE);
	} else {
		w.method = DC8200_LATCH_SCANLINE;
		bool wrapped = false;
		while (true) {
			uint32 now = line_field(rd(kDcDisplayCurrentLocation), shift);
			if (now < line)
				wrapped = true;
			line = now;
			if (wrapped && now >= activeStart)
				break;
			// a counter that stopped (display off): never wait past this
			if (system_time() > flipTime + 3 * sFramePeriod)
				break;
			if (system_time() >= deadline) {
				status = B_TIMED_OUT;
				break;
			}
			snooze(250);
		}
	}
	w.latched = system_time();
	mutex_lock(&sLock);
	return status;
}


static status_t
watchdog_thread(void*)
{
	while (!sWatchdogQuit) {
		snooze(250000);
		MutexLocker _(sLock);
		if (sStream.allocated && sStream.watchdog && sState.visible
			&& system_time() - sStream.lastActivity
				> DC8200_WATCHDOG_TIMEOUT) {
			hide_overlay();
			sStream.watchdogHidden = true;
			INFO("watchdog: no flip for %d ms, overlay hidden\n",
				DC8200_WATCHDOG_TIMEOUT / 1000);
		}
	}
	return B_OK;
}


// Caller holds sLock.
static void
start_watchdog()
{
	if (sWatchdogThread >= 0)
		return;
	sWatchdogQuit = false;
	sWatchdogThread = spawn_kernel_thread(watchdog_thread,
		"dc8200 overlay watchdog", B_LOW_PRIORITY, NULL);
	if (sWatchdogThread >= 0)
		resume_thread(sWatchdogThread);
}


// #pragma mark - benchmark


static uint32
elapsed(bigtime_t start)
{
	return (uint32)(system_time() - start);
}


// Caller holds sLock.
static status_t
run_bench(dc8200_overlay_bench& b)
{
	size_t bytes = b.bytes == 0 ? kDefaultBench : b.bytes;
	if (bytes > kMaxBench || bytes < 64 * 1024)
		return B_BAD_VALUE;
	bytes = (bytes + B_PAGE_SIZE - 1) & ~(size_t)(B_PAGE_SIZE - 1);

	void* virt = NULL;
	area_id area = create_area("dc8200 bench", &virt, B_ANY_KERNEL_ADDRESS,
		bytes, B_32_BIT_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
	if (area < 0)
		return area;
	physical_entry entry;
	status_t status = get_memory_map(virt, bytes, &entry, 1);
	if (status != B_OK || entry.size < bytes) {
		delete_area(area);
		return status != B_OK ? status : B_BAD_ADDRESS;
	}

	const size_t kRow = 7680;	// 1920 x 4 bytes
	uint8* row = (uint8*)malloc(kRow);
	if (row == NULL) {
		delete_area(area);
		return B_NO_MEMORY;
	}
	memset(row, 0x5a, kRow);

	size_t words = bytes / sizeof(uint64);
	volatile uint64* cached = (volatile uint64*)virt;

	bigtime_t start = system_time();
	for (size_t i = 0; i < words; i++)
		cached[i] = i;
	b.cached_write_us = elapsed(start);

	start = system_time();
	flush_phys(entry.address, bytes);
	b.flush64_us = elapsed(start);

	// Same pages through the uncached system port. No dirty line of the
	// range is left in the L2 (just flushed), so nothing can be written
	// back over these stores.
	void* aliasVirt = NULL;
	area_id alias = map_physical_memory("dc8200 bench alias",
		entry.address + kUncachedAlias, bytes, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &aliasVirt);
	if (alias >= 0) {
		volatile uint64* uc = (volatile uint64*)aliasVirt;
		start = system_time();
		for (size_t i = 0; i < words; i++)
			uc[i] = i;
		io_fence();
		b.uncached_write_us = elapsed(start);

		start = system_time();
		for (size_t off = 0; off + kRow <= bytes; off += kRow)
			memcpy((uint8*)aliasVirt + off, row, kRow);
		io_fence();
		b.uncached_memcpy_us = elapsed(start);

		uint64 sum = 0;
		start = system_time();
		for (size_t i = 0; i < words; i++)
			sum += uc[i];
		b.uncached_read_us = elapsed(start);
		if (sum == 1)
			INFO("bench: (sum guard)\n");
		delete_area(alias);
	} else
		ERROR("bench: alias map failed: %s\n", strerror(alias));

	// Drop any clean line a speculative fetch may have pulled in while
	// the alias was written, so the next owner of these pages reads DDR.
	flush_phys(entry.address, bytes);
	free(row);
	delete_area(area);

	INFO("bench %zu bytes: cached write %" B_PRIu32 " us, Flush64 %" B_PRIu32
		" us, uncached write %" B_PRIu32 " us, uncached memcpy %" B_PRIu32
		" us, uncached read %" B_PRIu32 " us\n", bytes, b.cached_write_us,
		b.flush64_us, b.uncached_write_us, b.uncached_memcpy_us,
		b.uncached_read_us);
	b.bytes = bytes;
	return B_OK;
}


// #pragma mark - version 4: screen capture


// Caller holds sLock. Only reads driver state; never touches a register.
static void
get_capture(dc8200_overlay_capture& c)
{
	memset(&c, 0, sizeof(c));
	c.area = -1;
	if (!sStream.allocated || !sStream.configured || !sState.visible
		|| sStream.watchdogHidden || sPool == NULL || sPool->alias < 0)
		return;
	const dc8200_overlay_config& config = sStream.config;
	c.flags = DC8200_CAPTURE_VISIBLE;
	if (sState.keyed)
		c.flags |= DC8200_CAPTURE_KEYED;
	if ((config.flags & DC8200_CONFIG_BT601) != 0)
		c.flags |= DC8200_CAPTURE_BT601;
	c.format = sStream.format;
	c.area = sPool->alias;
	c.area_size = (uint32)sPool->size;
	c.buffer_offset = config.buffer * sStream.bufferSize;
	c.bytes_per_row = sStream.bpr;
	c.chroma_offset = sStream.chromaOffset;
	c.chroma_bytes_per_row = sStream.chromaBpr;
	c.cr_offset = sStream.crOffset;
	c.width = (uint16)sStream.width;
	c.height = (uint16)sStream.height;
	c.src_x = config.src_x;
	c.src_y = config.src_y;
	c.src_width = config.src_width;
	c.src_height = config.src_height;
	c.dst_x = config.dst_x;
	c.dst_y = config.dst_y;
	c.dst_width = config.dst_width;
	c.dst_height = config.dst_height;
	c.key_low = config.key_low & 0x00ffffff;
	c.key_high = config.key_high & 0x00ffffff;
	c.background = config.background & 0x00ffffff;
	c.flip_count = sStream.flipCount;
}


static status_t
user_get_capture(void* buffer, size_t length)
{
	if (buffer == NULL || length < sizeof(dc8200_overlay_capture))
		return B_BAD_VALUE;
	dc8200_overlay_capture capture;
	get_capture(capture);
	return user_memcpy(buffer, &capture, sizeof(capture));
}


// #pragma mark - device hooks


static status_t
dc_open(const char* name, uint32 flags, void** cookie)
{
	if (atomic_add(&sOpenCount, 1) != 0) {
		atomic_add(&sOpenCount, -1);
		return B_BUSY;
	}
	*cookie = NULL;
	return B_OK;
}


static status_t
dc_close(void* cookie)
{
	// The overlay never outlives its owner.
	MutexLocker _(sLock);
	hide_overlay();
	sStream.allocated = false;
	sStream.configured = false;
	sStream.watchdog = false;
	sStream.watchdogHidden = false;
	return B_OK;
}


static status_t
dc_free(void* cookie)
{
	atomic_add(&sOpenCount, -1);
	return B_OK;
}


static status_t
dc_read(void*, off_t, void*, size_t* length)
{
	*length = 0;
	return B_NOT_ALLOWED;
}


static status_t
dc_write(void*, off_t, const void*, size_t* length)
{
	*length = 0;
	return B_NOT_ALLOWED;
}


static status_t
dc_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	if (!IS_USER_ADDRESS(buffer) && buffer != NULL)
		return B_BAD_ADDRESS;

	MutexLocker _(sLock);
	switch (op) {
		case DC8200_OVERLAY_GET_INFO:
		{
			dc8200_overlay_info info;
			memset(&info, 0, sizeof(info));
			info.version = DC8200_OVERLAY_VERSION;
			info.hw_revision = rd(kDcHwRevision);
			info.hw_chip_id = rd(kDcHwChipId);
			info.pmu_power_mode = sPmu[kPmuPowerMode / 4];
			info.boot_frame_buffer = sBootFrameBuffer;
			info.primary_address = rd(kDcFbAddress);
			info.primary_stride = rd(kDcFbStride);
			info.primary_config = rd(kDcFbConfig);
			info.primary_config_ex = rd(kDcFbConfigEx);
			info.display_h = rd(kDcDisplayH);
			info.display_v = rd(kDcDisplayV);
			info.overlay_config = rd(kDcOvConfig);
			info.overlay_config_ex = rd(kDcOvConfigEx);
			info.overlay_top_left = rd(kDcOvTopLeft);
			info.overlay_bottom_right = rd(kDcOvBottomRight);
			info.overlay_address = rd(kDcOvAddress);
			info.panel_config_ex = rd(kDcPanelConfigEx);
			info.frame_buffer_config_check = rd(kDcFbConfig) & kFbCfgUnderflow;
			info.overlay_visible = sState.visible ? 1 : 0;
			return user_memcpy(buffer, &info,
				min_c(length, sizeof(info)));
		}

		case DC8200_OVERLAY_SHOW:
		{
			if (length < sizeof(dc8200_overlay_show))
				return B_BAD_VALUE;
			dc8200_overlay_show show;
			if (user_memcpy(&show, buffer, sizeof(show)) != B_OK)
				return B_BAD_ADDRESS;
			if (!IS_USER_ADDRESS(show.data))
				return B_BAD_ADDRESS;
			status_t status = show_overlay(show);
			if (status != B_OK)
				return status;
			return user_memcpy(buffer, &show, sizeof(show));
		}

		case DC8200_OVERLAY_HIDE:
			hide_overlay();
			sStream.configured = false;
			return B_OK;

		case DC8200_OVERLAY_ALLOC:
		{
			if (length < sizeof(dc8200_overlay_alloc))
				return B_BAD_VALUE;
			dc8200_overlay_alloc alloc;
			if (user_memcpy(&alloc, buffer, sizeof(alloc)) != B_OK)
				return B_BAD_ADDRESS;
			status_t status = stream_alloc(alloc);
			if (status != B_OK)
				return status;
			return user_memcpy(buffer, &alloc, sizeof(alloc));
		}

		case DC8200_OVERLAY_CONFIGURE:
		{
			if (length < sizeof(dc8200_overlay_config))
				return B_BAD_VALUE;
			dc8200_overlay_config config;
			if (user_memcpy(&config, buffer, sizeof(config)) != B_OK)
				return B_BAD_ADDRESS;
			return stream_configure(config);
		}

		case DC8200_OVERLAY_FLIP:
		{
			if (length < sizeof(dc8200_overlay_flip))
				return B_BAD_VALUE;
			dc8200_overlay_flip flip;
			if (user_memcpy(&flip, buffer, sizeof(flip)) != B_OK)
				return B_BAD_ADDRESS;
			status_t status = stream_flip(flip);
			if (status != B_OK)
				return status;
			return user_memcpy(buffer, &flip, sizeof(flip));
		}

		case DC8200_OVERLAY_WAIT_FLIP:
		{
			if (length < sizeof(dc8200_overlay_wait_flip))
				return B_BAD_VALUE;
			dc8200_overlay_wait_flip wait;
			if (user_memcpy(&wait, buffer, sizeof(wait)) != B_OK)
				return B_BAD_ADDRESS;
			status_t status = stream_wait_flip(wait);
			if (status != B_OK && status != B_TIMED_OUT)
				return status;
			status_t copied = user_memcpy(buffer, &wait, sizeof(wait));
			return copied != B_OK ? copied : status;
		}

		case DC8200_OVERLAY_GET_CAPTURE:
			return user_get_capture(buffer, length);

		case DC8200_OVERLAY_BENCH:
		{
			if (length < sizeof(dc8200_overlay_bench))
				return B_BAD_VALUE;
			dc8200_overlay_bench bench;
			if (user_memcpy(&bench, buffer, sizeof(bench)) != B_OK)
				return B_BAD_ADDRESS;
			status_t status = run_bench(bench);
			if (status != B_OK)
				return status;
			return user_memcpy(buffer, &bench, sizeof(bench));
		}
	}
	return B_DEV_INVALID_IOCTL;
}


static device_hooks sHooks = {
	dc_open,
	dc_close,
	dc_free,
	dc_control,
	dc_read,
	dc_write,
	NULL, NULL, NULL, NULL
};


// Version 4: the capture device. Any number of readers (app_server's
// ReadBitmap); it cannot show, hide or allocate anything, and closing it
// never touches the overlay.
static status_t
capture_open(const char* name, uint32 flags, void** cookie)
{
	*cookie = NULL;
	return B_OK;
}


static status_t
capture_close(void* cookie)
{
	return B_OK;
}


static status_t
capture_free(void* cookie)
{
	return B_OK;
}


static status_t
capture_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	if (!IS_USER_ADDRESS(buffer) && buffer != NULL)
		return B_BAD_ADDRESS;
	if (op != DC8200_OVERLAY_GET_CAPTURE)
		return B_DEV_INVALID_IOCTL;
	MutexLocker _(sLock);
	return user_get_capture(buffer, length);
}


static device_hooks sCaptureHooks = {
	capture_open,
	capture_close,
	capture_free,
	capture_control,
	dc_read,
	dc_write,
	NULL, NULL, NULL, NULL
};


// #pragma mark - driver hooks


// Only the JH7110 path hands app_server the uncached DDR alias as the
// boot frame buffer (boot loader arch_dtb.cpp). Use that as the board
// check, so nothing is mapped on any other machine.
extern "C" status_t
init_hardware(void)
{
	frame_buffer_boot_info* fb = (frame_buffer_boot_info*)get_boot_item(
		FRAME_BUFFER_BOOT_INFO, NULL);
	if (fb == NULL)
		return B_ERROR;
	uint64 physical = fb->physical_frame_buffer;
	if (physical < kUncachedAlias + 0x40000000ULL
		|| physical >= kUncachedAlias + kFourGiB)
		return B_ERROR;
	return B_OK;
}


extern "C" status_t
init_driver(void)
{
	if (init_hardware() != B_OK)
		return B_ERROR;
	frame_buffer_boot_info* fb = (frame_buffer_boot_info*)get_boot_item(
		FRAME_BUFFER_BOOT_INFO, NULL);
	sBootFrameBuffer = fb->physical_frame_buffer;

	void* address;
	sPmuArea = map_regs("dc8200_overlay pmu", kPmuBase, B_PAGE_SIZE,
		&address);
	if (sPmuArea < 0)
		return sPmuArea;
	sPmu = (volatile uint32*)address;

	// A load from the DC while the VOUT domain is off can stall the bus.
	uint32 power = sPmu[kPmuPowerMode / 4];
	if ((power & kPmuVoutOn) == 0) {
		ERROR("VOUT power domain is off (PMU 0x80 = %#" B_PRIx32 ")\n",
			power);
		unmap_all();
		return B_ERROR;
	}

	sDcArea = map_regs("dc8200_overlay regs", kDc8200Base, kDc8200Size,
		&address);
	if (sDcArea < 0) {
		status_t status = sDcArea;
		unmap_all();
		return status;
	}
	sDc = (volatile uint32*)address;

	sCcacheArea = map_regs("dc8200_overlay ccache", kCcacheBase, B_PAGE_SIZE,
		&address);
	if (sCcacheArea < 0) {
		status_t status = sCcacheArea;
		unmap_all();
		return status;
	}
	sFlush64 = (volatile uint64*)((addr_t)address + kCcacheFlush64);

	uint32 revision = rd(kDcHwRevision);
	uint32 primary = rd(kDcFbAddress);
	uint64 expected = sBootFrameBuffer - kUncachedAlias;
	INFO("revision %#" B_PRIx32 " chip %#" B_PRIx32 ", primary %#" B_PRIx32
		" stride %#" B_PRIx32 ", boot fb %#" B_PRIx64 ", overlay0 cfg %#"
		B_PRIx32 " ex %#" B_PRIx32 "\n", revision, rd(kDcHwChipId), primary,
		rd(kDcFbStride), sBootFrameBuffer, rd(kDcOvConfig),
		rd(kDcOvConfigEx));
	if (revision != 0x5720 || primary != (uint32)expected) {
		ERROR("not the DC8200 setup this driver knows; not publishing\n");
		unmap_all();
		return B_ERROR;
	}
	return B_OK;
}


extern "C" void
uninit_driver(void)
{
	if (sWatchdogThread >= 0) {
		sWatchdogQuit = true;
		status_t result;
		wait_for_thread(sWatchdogThread, &result);
		sWatchdogThread = -1;
	}
	{
		MutexLocker _(sLock);
		hide_overlay();
		buffer_pool* pools[] = { &sVideoPool, &sScanoutPool };
		for (buffer_pool* pool : pools) {
			if (pool->handedOut) {
				// A client may still hold a clone of the alias: keep the
				// pages out of the allocator for good (leak) rather than
				// let it write into memory someone else gets next.
				INFO("%s kept allocated at unload (%zu bytes)\n",
					pool->name, pool->size);
			} else if (pool->area >= 0) {
				delete_area(pool->alias);
				contiguous_free(pool->area, pool->physical, pool->size,
					pool->pooled);
			}
			pool->area = pool->alias = -1;
			pool->pooled = false;
			pool->aliasVirt = NULL;
		}
		sPool = &sVideoPool;
		if (sDmaPool != NULL)
			put_module(BEACON_DMA_POOL_MODULE_NAME);
		sDmaPool = NULL;
		sDmaPoolTried = false;
	}
	unmap_all();
}


extern "C" const char**
publish_devices(void)
{
	return sDeviceNames;
}


extern "C" device_hooks*
find_device(const char* name)
{
	if (strcmp(name, DEVICE_NAME) == 0
		|| strcmp(name, GENERIC_DEVICE_NAME) == 0)
		return &sHooks;
	if (strcmp(name, CAPTURE_DEVICE_NAME) == 0
		|| strcmp(name, GENERIC_CAPTURE_DEVICE_NAME) == 0)
		return &sCaptureHooks;
	return NULL;
}
