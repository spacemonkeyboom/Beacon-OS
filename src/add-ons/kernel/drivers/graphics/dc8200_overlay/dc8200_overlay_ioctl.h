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
#define DC8200_OVERLAY_VERSION		4

// Version 4: read-only observer device for screen capture (see the end).
#define DC8200_OVERLAY_CAPTURE_DEVICE	"/dev/misc/dc8200_overlay_capture"

enum {
	DC8200_OVERLAY_GET_INFO = B_DEVICE_OP_CODES_END + 0x8200,
	DC8200_OVERLAY_SHOW,
	DC8200_OVERLAY_HIDE,
	DC8200_OVERLAY_BENCH,
	// version 2: streaming (video players)
	DC8200_OVERLAY_ALLOC,		// dc8200_overlay_alloc
	DC8200_OVERLAY_CONFIGURE,	// dc8200_overlay_config
	DC8200_OVERLAY_FLIP,		// dc8200_overlay_flip
	// version 3: scan-out (fullscreen GL, see below)
	DC8200_OVERLAY_WAIT_FLIP,	// dc8200_overlay_wait_flip
	// version 4: what the overlay shows now (screen capture)
	DC8200_OVERLAY_GET_CAPTURE,	// dc8200_overlay_capture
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



// #pragma mark - version 2: streaming
//
// A video player keeps the device open and:
//  1. ALLOC: the driver hands out 1..4 picture buffers in one physically
//     contiguous area (below 4 GiB), mapped through the JH7110 UNCACHED
//     DDR alias. Clone 'area' with clone_area(B_ANY_ADDRESS,
//     B_READ_AREA | B_WRITE_AREA) and write pictures straight into it:
//     no cache flush is needed, the DC8200 reads what was written. Only
//     write (sequential 64-bit stores are fast, ~740 MiB/s); reads
//     through the alias are slow.
//  2. CONFIGURE: where and how to show it (source crop, screen rectangle,
//     hardware scaling 1/3x..10x, colour key). Call again whenever the
//     rectangle changes, and with DC8200_CONFIG_VISIBLE clear to hide.
//  3. FLIP: show buffer N from the next vsync on (no tearing). Do not
//     write into a buffer until another one has been flipped to and one
//     frame (~17 ms) has passed.
// The buffers belong to the driver and stay allocated (and mapped in the
// clone) until the driver is unloaded, so a stale clone can never write
// into memory that someone else owns. Closing the device hides the
// overlay and restores every register.

enum {
	DC8200_CONFIG_VISIBLE	= 1 << 0,
	DC8200_CONFIG_KEYED		= 1 << 1,	// overlay under the desktop; desktop
										// pixels inside [key_low, key_high]
										// (per channel) are transparent
	DC8200_CONFIG_BT601		= 1 << 2,	// default BT.709, limited range
	DC8200_CONFIG_WATCHDOG	= 1 << 3,	// version 3: hide the overlay when
										// no FLIP/CONFIGURE came for
										// DC8200_WATCHDOG_TIMEOUT (a hung
										// client); the next FLIP shows it
										// again
};

#define DC8200_WATCHDOG_TIMEOUT	2000000	// microseconds

enum {
	DC8200_ALLOC_SCANOUT	= 1 << 0,	// version 3: XRGB frames in the
										// scan-out pool (3 x 1920x1088,
										// Beacon DMA pool only), for a
										// GPU to render into
};

struct dc8200_overlay_alloc {
	uint32	format;				// DC8200_FMT_NV12 / I420 / YUY2 / XRGB
	uint16	width;				// picture size, even, 16..1920 x 16..1088
	uint16	height;
	uint32	count;				// buffers wanted, 1..4 (fewer may be given)
	// out
	area_id	area;				// cloneable, uncached; all buffers
	uint32	area_size;
	uint32	buffer_size;		// distance between buffers in the area
	uint32	bytes_per_row;		// luma / packed stride (multiple of 64)
	uint32	chroma_offset;		// from the buffer start (NV12 CbCr, I420 Cb)
	uint32	chroma_bytes_per_row;
	uint32	cr_offset;			// I420 Cr plane, 0 otherwise
	uint32	flags;				// in, version 3: DC8200_ALLOC_* (was
								// reserved: older clients pass 0)
	uint32	reserved[5];
};

struct dc8200_overlay_config {
	uint32	flags;				// DC8200_CONFIG_*
	uint32	buffer;				// buffer index shown from now on
	// Source crop inside the picture. src_x must be a multiple of 128
	// pixels (I420/NV12) or 32 (YUY2/XRGB), src_y even; 0/0/0/0 = whole.
	uint16	src_x;
	uint16	src_y;
	uint16	src_width;
	uint16	src_height;
	int32	dst_x;				// screen rectangle; must lie on screen
	int32	dst_y;
	uint16	dst_width;
	uint16	dst_height;
	uint32	key_low;			// 0x00RRGGBB, keyed mode
	uint32	key_high;			// 0x00RRGGBB
	uint32	background;			// 0x00RRGGBB shown in keyed holes that
								// the overlay does not cover
	uint32	reserved[6];
};

struct dc8200_overlay_flip {
	uint32	buffer;
	uint32	reserved[3];
	// out
	bigtime_t	last_flip;		// system_time() of the previous flip
};



// #pragma mark - version 3: scan-out
//
// A fullscreen GL client (Mesa's Haiku EGL) ALLOCs with
// DC8200_ALLOC_SCANOUT, imports the buffers into the GPU
// (POWERVR_IMPORT_AREA accepts the uncached alias area), renders into them
// and FLIPs. WAIT_FLIP returns once the last FLIP has been latched (a vsync
// passed since): from then on the buffer shown before it is free for the
// next frame. With DC8200_CONFIG_WATCHDOG the driver hides the overlay
// when the client stops flipping (a hung game must not freeze the screen);
// closing the device (also when the team dies) hides it as before.

enum {
	DC8200_LATCH_SCANLINE	= 1,	// seen on the display's line counter
	DC8200_LATCH_TIMED		= 2,	// one frame period after the FLIP
};

struct dc8200_overlay_wait_flip {
	bigtime_t	timeout;		// in, microseconds
	// out
	uint32		method;			// DC8200_LATCH_*
	uint32		reserved1;
	bigtime_t	latched;		// system_time() when seen latched
	bigtime_t	frame_period;	// microseconds, from the display timing
	uint32		reserved[4];
};


// #pragma mark - version 4: screen capture
//
// The overlay plane is mixed in by the display controller, so app_server's
// frame buffer never contains the video (only the colour key, or nothing
// under a fullscreen scan-out). app_server's BScreen::ReadBitmap path
// opens DC8200_OVERLAY_CAPTURE_DEVICE (any number of readers, never
// exclusive, cannot change anything), asks GET_CAPTURE and, when an
// overlay is visible, clones 'area' read-only and composites the shown
// buffer into the captured picture. The area is the uncached alias pool
// from ALLOC: reads are slow, copy whole rows with 64-bit loads.
// GET_CAPTURE also works on the owner's device.

enum {
	DC8200_CAPTURE_VISIBLE	= 1 << 0,	// a stream is on screen now
	DC8200_CAPTURE_KEYED	= 1 << 1,	// under the desktop, colour-keyed
	DC8200_CAPTURE_BT601	= 1 << 2,	// default BT.709, limited range
};

struct dc8200_overlay_capture {
	uint32	flags;				// DC8200_CAPTURE_*
	uint32	format;				// DC8200_FMT_*
	area_id	area;				// cloneable alias area with the buffers
	uint32	area_size;
	uint32	buffer_offset;		// shown buffer, from the area start
	uint32	bytes_per_row;		// luma / packed stride
	uint32	chroma_offset;		// from the buffer start (NV12 CbCr, I420 Cb)
	uint32	chroma_bytes_per_row;
	uint32	cr_offset;			// I420 Cr plane, 0 otherwise
	uint16	width;				// picture size
	uint16	height;
	uint16	src_x;				// shown crop inside the picture
	uint16	src_y;
	uint16	src_width;
	uint16	src_height;
	int32	dst_x;				// screen rectangle
	int32	dst_y;
	uint16	dst_width;
	uint16	dst_height;
	uint32	key_low;			// 0x00RRGGBB, keyed mode
	uint32	key_high;
	uint32	background;			// keyed holes outside the rectangle
	uint32	flip_count;			// increases with every FLIP
	uint32	reserved[6];
};


#endif	// DC8200_OVERLAY_IOCTL_H
