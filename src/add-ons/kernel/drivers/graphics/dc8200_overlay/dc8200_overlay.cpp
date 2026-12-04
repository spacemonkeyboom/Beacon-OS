/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Copyright 2026, The Beacon Project.
 *
 * dc8200_overlay: stage-1 test driver for the StarFive JH7110 DC8200
 * overlay plane 0. It puts one static picture (NV12, I420, YUY2 or
 * XRGB) on overlay 0 of display 0, above the desktop or, with
 * DC8200_SHOW_KEYED, under it with the desktop colour-keyed out (the
 * Haiku overlay model). It also has a memory benchmark for the
 * framebuffer path (cached+Flush64 vs the uncached DDR alias).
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


static const char* sDeviceNames[] = { DEVICE_NAME, NULL };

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
	area_id		area;
	phys_addr_t	physical;
	size_t		size;
	// Registers saved at the first SHOW, put back by HIDE.
	uint32		savedOvConfig;
	uint32		savedOvConfigEx;
	uint32		savedFbConfig;
	uint32		savedFbConfigEx;
	uint32		savedFbColorKey;
	uint32		savedFbColorKeyHigh;
};

static overlay_state sState = { false, false, -1, 0, 0, 0, 0, 0, 0, 0, 0 };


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
	if (sState.area >= 0)
		delete_area(sState.area);
	sState.area = -1;
	sState.physical = 0;
	sState.size = 0;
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
	// scanout might still fetch the old picture.
	snooze(kScanoutDrain);
	release_buffer();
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

	size_t areaSize = (size + B_PAGE_SIZE - 1) & ~(size_t)(B_PAGE_SIZE - 1);
	void* virt = NULL;
	area_id area = create_area("dc8200 overlay picture", &virt,
		B_ANY_KERNEL_ADDRESS, areaSize, B_32_BIT_CONTIGUOUS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
	if (area < 0)
		return area;

	physical_entry entry;
	status = get_memory_map(virt, areaSize, &entry, 1);
	if (status != B_OK || entry.size < areaSize
		|| entry.address + areaSize > kFourGiB) {
		delete_area(area);
		return status != B_OK ? status : B_BAD_ADDRESS;
	}

	status = user_memcpy(virt, s.data, size);
	if (status != B_OK) {
		delete_area(area);
		return status;
	}
	// Push the picture (and the kernel's page clearing) out of the L2.
	flush_phys(entry.address, areaSize);

	sState.area = area;
	sState.physical = entry.address;
	sState.size = areaSize;

	bool keyed = (s.flags & DC8200_SHOW_KEYED) != 0;
	sState.savedOvConfig = rd(kDcOvConfig);
	sState.savedOvConfigEx = rd(kDcOvConfigEx);
	sState.savedFbConfig = rd(kDcFbConfig);
	sState.savedFbConfigEx = rd(kDcFbConfigEx);
	sState.savedFbColorKey = rd(kDcFbColorKey);
	sState.savedFbColorKeyHigh = rd(kDcFbColorKeyHigh);

	uint32 y = (uint32)entry.address;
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
	s.buffer_physical = entry.address;

	INFO("overlay shown: fmt %" B_PRIu32 " %ux%u bpr %" B_PRIu32
		" at %" B_PRId32 ",%" B_PRId32 " size %ux%u%s%s buffer %#"
		B_PRIxPHYSADDR " config %#" B_PRIx32 "\n", s.format, s.width,
		s.height, bpr, s.dst_x, s.dst_y, s.dst_width, s.dst_height,
		scaling ? " scaled" : "", keyed ? " keyed" : "", entry.address,
		rd(kDcOvConfig));
	return B_OK;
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
			return B_OK;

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
	{
		MutexLocker _(sLock);
		hide_overlay();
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
	if (strcmp(name, DEVICE_NAME) == 0)
		return &sHooks;
	return NULL;
}
