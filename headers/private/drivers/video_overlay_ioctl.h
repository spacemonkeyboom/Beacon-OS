/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, The Beacon Project.
 *
 * video_overlay_ioctl.h: Beacon's SoC-neutral hardware video layer
 * ("overlay") contract, version 4. Beacon's own code; no register facts.
 *
 * One device name for every board:
 *
 *   /dev/misc/video_overlay           exclusive owner (one open at a time)
 *   /dev/misc/video_overlay_capture   read-only observer (any number)
 *
 * Published by
 *   dc8200_overlay   StarFive JH7110 DC8200 (Orange Pi RV, VisionFive 2,
 *                    VisionFive 2 Lite); also keeps its old names
 *                    /dev/misc/dc8200_overlay(_capture)
 *   saturn_overlay   SpacemiT K1 Saturn DPU, HDMI pipeline (Orange Pi RV2,
 *                    Milk-V Jupiter)
 *
 * The opcodes, structure layouts and semantics are identical to
 * dc8200_overlay_ioctl.h version 4 (byte for byte: a client built against
 * either header works with both drivers). Clients open the generic name
 * first and fall back to DC8200_OVERLAY_DEVICE for older images.
 *
 * Model (Haiku's overlay model): one picture layer that the display
 * controller mixes in at scan-out, either on top of the desktop or under
 * it, with desktop pixels inside a colour-key range made transparent.
 * The layer lives as long as the owner's file descriptor: closing it
 * (also when the team dies) hides the layer and restores every register.
 *
 * Streaming (what players use):
 *  1. ALLOC: 1..4 picture buffers in one physically contiguous pool. Clone
 *     `area` (B_ANY_ADDRESS, B_READ_AREA | B_WRITE_AREA) and write pictures
 *     straight into it. The pool is mapped so that the display controller
 *     sees every store without cache maintenance (JH7110: uncached DDR
 *     alias; K1: Svpbmt non-cacheable). Write with sequential 64-bit
 *     stores; reads are slow.
 *  2. CONFIGURE: source crop, screen rectangle (hardware scaling), keyed or
 *     on top, colour space. Again whenever the rectangle changes; with
 *     VIDEO_OVERLAY_CONFIG_VISIBLE clear to hide.
 *  3. FLIP: show buffer N from the next vsync on (no tearing). WAIT_FLIP
 *     returns once it has been latched; then the buffer shown before is
 *     free to be written again.
 * The pool belongs to the driver and is never handed back to the system
 * while a clone may exist.
 *
 * Decoder frames with padding (a 1080p H.264/HEVC stream decodes into
 * 1088 lines): ALLOC 1920x1088 and CONFIGURE src_height 1080. Every
 * driver crops in hardware.
 */
#ifndef _VIDEO_OVERLAY_IOCTL_H
#define _VIDEO_OVERLAY_IOCTL_H


#include <Drivers.h>
#include <SupportDefs.h>


#define VIDEO_OVERLAY_DEVICE			"/dev/misc/video_overlay"
#define VIDEO_OVERLAY_CAPTURE_DEVICE	"/dev/misc/video_overlay_capture"
#define VIDEO_OVERLAY_VERSION			4

// Older images (JH7110 only) publish only these.
#define VIDEO_OVERLAY_DC8200_DEVICE			"/dev/misc/dc8200_overlay"
#define VIDEO_OVERLAY_DC8200_CAPTURE_DEVICE	"/dev/misc/dc8200_overlay_capture"


enum {
	VIDEO_OVERLAY_GET_INFO = B_DEVICE_OP_CODES_END + 0x8200,
	VIDEO_OVERLAY_SHOW,				// video_overlay_show (test: one picture)
	VIDEO_OVERLAY_HIDE,
	VIDEO_OVERLAY_DRIVER_PRIVATE,	// dc8200: memory benchmark
	// version 2: streaming
	VIDEO_OVERLAY_ALLOC,			// video_overlay_alloc
	VIDEO_OVERLAY_CONFIGURE,		// video_overlay_config
	VIDEO_OVERLAY_FLIP,				// video_overlay_flip
	// version 3: scan-out
	VIDEO_OVERLAY_WAIT_FLIP,		// video_overlay_wait_flip
	// version 4: screen capture (also on the capture device)
	VIDEO_OVERLAY_GET_CAPTURE,		// video_overlay_capture
};


enum {
	VIDEO_OVERLAY_FMT_NV12 = 1,	// Y plane, then interleaved CbCr (Cb first)
	VIDEO_OVERLAY_FMT_I420 = 2,	// Y plane, Cb plane, Cr plane (chroma
								// stride = luma stride / 2)
	VIDEO_OVERLAY_FMT_YUY2 = 3,	// packed Y0 Cb Y1 Cr (Haiku B_YCbCr422)
	VIDEO_OVERLAY_FMT_XRGB = 4,	// 32-bit B,G,R,X in memory (Haiku B_RGB32)
};


// #pragma mark - GET_INFO


// Driver ids in video_overlay_info::driver (0 = DC8200 driver of 0.7,
// which leaves the field zero).
#define VIDEO_OVERLAY_DRIVER_DC8200	0x44433832	// 'DC82'
#define VIDEO_OVERLAY_DRIVER_SATURN	0x5341544e	// 'SATN'

enum {
	VIDEO_OVERLAY_CAP_SCANOUT	= 1 << 0,	// VIDEO_OVERLAY_ALLOC_SCANOUT works
	VIDEO_OVERLAY_CAP_KEY_RANGE	= 1 << 1,	// key_low..key_high per channel
	VIDEO_OVERLAY_CAP_CAPTURE	= 1 << 2,	// GET_CAPTURE
	VIDEO_OVERLAY_CAP_WAIT_FLIP	= 1 << 3,	// WAIT_FLIP
};

/*!	Generic fields are marked; the hw_* words are driver-specific register
	snapshots for debugging. The layout is dc8200_overlay_info's.
	The capability block at the end is zero on the 0.7 DC8200 driver: then
	assume the DC8200 limits (1920x1088, 1/3x..10x, src_x multiple of 128
	for NV12/I420 and 32 for YUY2/XRGB, capabilities SCANOUT | KEY_RANGE |
	CAPTURE | WAIT_FLIP).
*/
struct video_overlay_info {
	uint32	version;			// generic: VIDEO_OVERLAY_VERSION of the driver
	uint32	hw_revision;		// display controller id register
	uint32	hw_chip_id;
	uint32	hw_power;			// power-domain state register
	uint64	boot_frame_buffer;	// generic: physical address of the desktop
	uint32	hw_primary_address;	// desktop layer: address as programmed
	uint32	hw_primary_stride;
	uint32	hw_primary_config;
	uint32	hw_primary_config_ex;
	uint32	display_h;			// generic: active width | total << 16
	uint32	display_v;			// generic: active height | total << 16
	uint32	hw_overlay_config;
	uint32	hw_overlay_config_ex;
	uint32	hw_overlay_top_left;
	uint32	hw_overlay_bottom_right;
	uint32	hw_overlay_address;
	uint32	hw_panel_config_ex;
	uint32	hw_underflow;		// non-zero: the display reported underflow
	uint32	overlay_visible;	// generic: 1 while shown
	// capability block (was reserved[8] in dc8200 v4; zero there)
	uint32	driver;				// VIDEO_OVERLAY_DRIVER_*
	uint32	caps;				// VIDEO_OVERLAY_CAP_*
	uint16	max_width;			// largest ALLOC picture
	uint16	max_height;
	uint16	max_downscale;		// dst >= src / max_downscale per axis
	uint16	max_upscale;		// dst <= src * max_upscale per axis
	uint16	src_x_align_yuv420;	// CONFIGURE src_x multiple (NV12, I420)
	uint16	src_x_align_packed;	// CONFIGURE src_x multiple (YUY2, XRGB)
	uint32	frame_period;		// microseconds, 0 = unknown
	uint32	reserved[2];
};


// #pragma mark - SHOW (version 1, test tools)


enum {
	VIDEO_OVERLAY_SHOW_BT601	= 1 << 0,	// default BT.709 limited range
	VIDEO_OVERLAY_SHOW_KEYED	= 1 << 1,	// under the desktop, key_color
};

struct video_overlay_show {
	uint32	format;				// VIDEO_OVERLAY_FMT_*
	uint32	flags;				// VIDEO_OVERLAY_SHOW_*
	uint16	width;
	uint16	height;
	uint32	bytes_per_row;		// luma or packed stride, multiple of 32
	int32	dst_x;
	int32	dst_y;
	uint16	dst_width;
	uint16	dst_height;
	uint32	key_color;			// 0x00RRGGBB
	const void* data;
	uint32	data_size;
	// out
	uint64	buffer_physical;
	uint32	reserved[6];
};


// #pragma mark - version 2: streaming


enum {
	VIDEO_OVERLAY_CONFIG_VISIBLE	= 1 << 0,
	VIDEO_OVERLAY_CONFIG_KEYED		= 1 << 1,	// under the desktop; desktop
												// pixels inside [key_low,
												// key_high] per channel are
												// transparent
	VIDEO_OVERLAY_CONFIG_BT601		= 1 << 2,	// default BT.709 limited
	VIDEO_OVERLAY_CONFIG_WATCHDOG	= 1 << 3,	// hide when no FLIP or
												// CONFIGURE came for
												// VIDEO_OVERLAY_WATCHDOG_TIMEOUT;
												// the next FLIP shows again
};

#define VIDEO_OVERLAY_WATCHDOG_TIMEOUT	2000000	// microseconds

enum {
	VIDEO_OVERLAY_ALLOC_SCANOUT		= 1 << 0,	// XRGB frames a GPU renders
												// into (see CAP_SCANOUT)
};

struct video_overlay_alloc {
	uint32	format;				// VIDEO_OVERLAY_FMT_*
	uint16	width;				// even, 16..max_width
	uint16	height;				// even, 16..max_height
	uint32	count;				// 1..4 (fewer may be given)
	// out
	area_id	area;				// cloneable; all buffers
	uint32	area_size;
	uint32	buffer_size;		// distance between buffers in the area
	uint32	bytes_per_row;		// luma or packed stride (multiple of 64)
	uint32	chroma_offset;		// from the buffer start (NV12 CbCr, I420 Cb)
	uint32	chroma_bytes_per_row;
	uint32	cr_offset;			// I420 Cr plane, 0 otherwise
	uint32	flags;				// in: VIDEO_OVERLAY_ALLOC_* (0 = video)
	uint32	reserved[5];
};

struct video_overlay_config {
	uint32	flags;				// VIDEO_OVERLAY_CONFIG_*
	uint32	buffer;				// buffer index shown from now on
	// Source crop inside the picture; 0/0/0/0 = whole picture. src_x must
	// be a multiple of the driver's src_x_align_*, src_y even.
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
	uint32	background;			// 0x00RRGGBB in keyed holes the picture
								// does not cover
	uint32	reserved[6];
};

struct video_overlay_flip {
	uint32	buffer;
	uint32	reserved[3];
	// out
	bigtime_t	last_flip;		// system_time() of the previous flip
};


// #pragma mark - version 3: scan-out


enum {
	VIDEO_OVERLAY_LATCH_SCANLINE	= 1,	// seen on the display (line
											// counter, vsync interrupt or
											// the commit bit clearing)
	VIDEO_OVERLAY_LATCH_TIMED		= 2,	// one frame period after FLIP
};

struct video_overlay_wait_flip {
	bigtime_t	timeout;		// in, microseconds
	// out
	uint32		method;			// VIDEO_OVERLAY_LATCH_*
	uint32		reserved1;
	bigtime_t	latched;		// system_time() when seen latched
	bigtime_t	frame_period;	// microseconds
	uint32		reserved[4];
};


// #pragma mark - version 4: screen capture


enum {
	VIDEO_OVERLAY_CAPTURE_VISIBLE	= 1 << 0,
	VIDEO_OVERLAY_CAPTURE_KEYED		= 1 << 1,
	VIDEO_OVERLAY_CAPTURE_BT601		= 1 << 2,
};

struct video_overlay_capture {
	uint32	flags;				// VIDEO_OVERLAY_CAPTURE_*
	uint32	format;				// VIDEO_OVERLAY_FMT_*
	area_id	area;				// cloneable pool (read-only clone)
	uint32	area_size;
	uint32	buffer_offset;		// shown buffer, from the area start
	uint32	bytes_per_row;
	uint32	chroma_offset;
	uint32	chroma_bytes_per_row;
	uint32	cr_offset;
	uint16	width;				// picture size
	uint16	height;
	uint16	src_x;				// shown crop
	uint16	src_y;
	uint16	src_width;
	uint16	src_height;
	int32	dst_x;				// screen rectangle
	int32	dst_y;
	uint16	dst_width;
	uint16	dst_height;
	uint32	key_low;
	uint32	key_high;
	uint32	background;
	uint32	flip_count;			// increases with every FLIP
	uint32	reserved[6];
};


#endif	// _VIDEO_OVERLAY_IOCTL_H
