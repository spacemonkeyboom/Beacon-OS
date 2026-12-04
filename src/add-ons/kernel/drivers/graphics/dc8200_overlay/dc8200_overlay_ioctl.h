/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, The Beacon Project.
 *
 * ioctl contract between the dc8200_overlay test driver and
 * dc8200_overlay_test. Beacon's own code; no register facts in here.
 *
 * Device: /dev/misc/dc8200_overlay (deliberately NOT under graphics/, so
 * app_server never mistakes it for a graphics card).
 *
 * The overlay lives as long as the file descriptor: closing it (or the
 * test app dying) hides the overlay, restores every register the driver
 * changed, waits for the scanout to leave the buffer and frees it.
 */
#ifndef DC8200_OVERLAY_IOCTL_H
#define DC8200_OVERLAY_IOCTL_H

#include <Drivers.h>
#include <SupportDefs.h>


#define DC8200_OVERLAY_DEVICE		"/dev/misc/dc8200_overlay"
#define DC8200_OVERLAY_VERSION		1

enum {
	DC8200_OVERLAY_GET_INFO = B_DEVICE_OP_CODES_END + 0x8200,
	DC8200_OVERLAY_SHOW,
	DC8200_OVERLAY_HIDE,
	DC8200_OVERLAY_BENCH,
};

// Picture formats the stage-1 driver understands.
enum {
	DC8200_FMT_NV12 = 1,	// Y plane, then interleaved CbCr (Cb first)
	DC8200_FMT_I420 = 2,	// Y plane, Cb plane, Cr plane (chroma stride/2)
	DC8200_FMT_YUY2 = 3,	// packed Y0 Cb Y1 Cr (Haiku B_YCbCr422)
	DC8200_FMT_XRGB = 4,	// 32-bit B,G,R,X in memory (Haiku B_RGB32)
};

enum {
	DC8200_SHOW_BT601	= 1 << 0,	// default is BT.709 limited range
	DC8200_SHOW_KEYED	= 1 << 1,	// overlay UNDER the desktop, desktop
									// pixels equal to key_color become
									// transparent (Haiku colour-key model)
};

struct dc8200_overlay_info {
	uint32	version;			// DC8200_OVERLAY_VERSION
	uint32	hw_revision;		// DC register 0x24 (JH7110: 0x5720)
	uint32	hw_chip_id;			// DC register 0x30
	uint32	pmu_power_mode;		// PMU 0x80 (bit 4 = VOUT domain on)
	uint64	boot_frame_buffer;	// physical address app_server writes to
	uint32	primary_address;	// DC 0x1400 (memory-port address)
	uint32	primary_stride;		// DC 0x1408
	uint32	primary_config;		// DC 0x1518
	uint32	primary_config_ex;	// DC 0x1cc0
	uint32	display_h;			// DC 0x1430 (active | total << 16)
	uint32	display_v;			// DC 0x1440
	uint32	overlay_config;		// DC 0x1540
	uint32	overlay_config_ex;	// DC 0x2540
	uint32	overlay_top_left;	// DC 0x1640
	uint32	overlay_bottom_right; // DC 0x1680
	uint32	overlay_address;	// DC 0x15c0
	uint32	panel_config_ex;	// DC 0x2518
	uint32	frame_buffer_config_check; // DC 0x1518 bit 5 = underflow
	uint32	overlay_visible;	// driver state: 1 while shown
	uint32	reserved[8];
};

struct dc8200_overlay_show {
	uint32	format;				// DC8200_FMT_*
	uint32	flags;				// DC8200_SHOW_*
	uint16	width;				// source picture size in pixels
	uint16	height;
	uint32	bytes_per_row;		// luma (or packed) stride; multiple of 32
	int32	dst_x;				// on-screen rectangle; may differ from
	int32	dst_y;				// width/height (hardware scaling,
	uint16	dst_width;			// 1/3x .. 10x)
	uint16	dst_height;
	uint32	key_color;			// 0x00RRGGBB, used with DC8200_SHOW_KEYED
	const void* data;			// user pointer to the picture
	uint32	data_size;			// bytes at data (checked against format)
	// out
	uint64	buffer_physical;	// where the driver put the picture
	uint32	reserved[6];
};

struct dc8200_overlay_bench {
	uint32	bytes;				// in: test size (0 = 4 MiB, max 8 MiB)
	// out, all in microseconds for 'bytes'
	uint32	cached_write_us;	// 64-bit stores through the cached map
	uint32	flush64_us;			// one Flush64 store per 64-byte line
	uint32	uncached_write_us;	// 64-bit stores through the 0x4_0000_0000
								// alias (how app_server writes the screen)
	uint32	uncached_memcpy_us;	// memcpy cached -> alias, 7680-byte rows
								// (CopyBackToFront at 1080p)
	uint32	uncached_read_us;	// 64-bit loads through the alias
	uint32	reserved[6];
};


#endif	// DC8200_OVERLAY_IOCTL_H
