/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * ioctl contract of /dev/video/linlon/<n>, the SpacemiT K1 Arm China
 * Linlon v52_v76 video codec (driver linlon_k1). This header is MIT so
 * userland (FFmpeg *_linlon wrappers, the Media Kit add-on, linlon_test)
 * is not bound by the driver's GPL-2.0. It contains no third-party code.
 *
 * Version 1 (c1, probe): LINLON_GET_INFO only. The hardware is brought up
 * by the first open() and put back into reset by the last close().
 *
 * Version 2 (c3): streaming decode with the semantics of wave511_ioctl.h
 * version 7 (STREAM_OPEN, FEED, DECODE, GET_FRAME[_PLANES], FLUSH, INFO),
 * so one FFmpeg wrapper shape serves both decoders. Differences:
 *  - the bitstream goes into `ring_kib` worth of firmware input buffers
 *    (8 slots); one FEED fills at most one slot, so feed one access unit
 *    per call and retry the rest (accepted < size) after DECODE;
 *  - no DEC_PIC: the firmware decodes on its own, DECODE only waits;
 *  - one stream on the whole device at a time (STREAM_OPEN on a second
 *    descriptor returns B_BUSY); LINLON_STREAM_CLOSE (or close()) ends it.
 * Version-1 GET_INFO callers keep working: the struct only grew at the end.
 */
#ifndef LINLON_K1_IOCTL_H
#define LINLON_K1_IOCTL_H


#include <Drivers.h>
#include <SupportDefs.h>


#define LINLON_DEVICE_PATH			"/dev/video/linlon/1"
#define LINLON_IOCTL_VERSION		2
#define LINLON_IOCTL_MIN_VERSION	1


enum {
	// buffer: linlon_info (any size up to sizeof; the driver fills what fits)
	LINLON_GET_INFO = B_DEVICE_OP_CODES_END + 0x4c50,

	// Version 2: streaming decode. Calls on one descriptor are serialised.
	// buffer: linlon_stream_open. Loads <codec>dec.fwb, maps it, starts the
	// firmware and waits (2 s) until it answered; tears down an earlier
	// stream on this descriptor first.
	LINLON_STREAM_OPEN,
	// buffer: linlon_stream_feed. Copies bytes into one free input slot.
	LINLON_STREAM_FEED,
	// buffer: linlon_stream_decode. Waits for pictures, see the flags.
	LINLON_STREAM_DECODE,
	// buffer: linlon_stream_frame. Copies out the next displayed picture.
	LINLON_STREAM_GET_FRAME,
	// no buffer. Seek: STOP, input and output flush, drop queued pictures
	// and input; the frame buffers are kept and the firmware restarted.
	LINLON_STREAM_FLUSH,
	// buffer: linlon_stream_info.
	LINLON_STREAM_INFO,
	// buffer: linlon_stream_frame_planes (copy into caller planes).
	LINLON_STREAM_GET_FRAME_PLANES,
	// no buffer: end the stream, free its memory (close() does the same).
	LINLON_STREAM_CLOSE,
};


// linlon_info::state
enum {
	LINLON_STATE_OFF = 0,		// no open file: domain may be on, VPU in reset
	LINLON_STATE_READY,			// powered, clocked, out of reset, HW id read
	LINLON_STATE_FAILED,		// bring-up failed: see bringup_status
};

// linlon_info::features
enum {
	LINLON_FEATURE_DECODE	= 1u << 0,	// streaming decode available
	LINLON_FEATURE_ENCODE	= 1u << 1,	// streaming encode available
	LINLON_FEATURE_FRAME_PLANES = 1u << 2,	// STREAM_GET_FRAME_PLANES
	LINLON_FEATURE_SEEK		= 1u << 3,	// STREAM_FLUSH keeps the frame buffers
	LINLON_FEATURE_PTS		= 1u << 4,	// FEED pts come back on frames
	LINLON_FEATURE_RECOVER	= 1u << 5,	// a hung stream is terminated (or
										// the cores reset) at close
	LINLON_FEATURE_IRQ		= 1u << 6,	// PLIC 74 handler installed (else
										// the driver polls every 2 ms)
};

// linlon_info::codecs (bit = codec)
enum {
	LINLON_CODEC_H264	= 1,
	LINLON_CODEC_HEVC	= 2,
	LINLON_CODEC_VP9	= 3,
	LINLON_CODEC_VP8	= 4,
	LINLON_CODEC_MPEG2	= 5,
	LINLON_CODEC_MPEG4	= 6,
	LINLON_CODEC_JPEG	= 7,
};


struct linlon_info {
	uint32	version;			// out: LINLON_IOCTL_VERSION
	uint32	min_version;		// out: LINLON_IOCTL_MIN_VERSION
	uint32	features;			// out: LINLON_FEATURE_*
	uint32	state;				// out: LINLON_STATE_*
	int32	bringup_status;		// out: status_t of the last bring-up

	uint32	hw_id_raw;			// out: register 0x00 (0 if not read)
	uint32	product;			// out: hw_id_raw >> 16 (0x5662/3 = v52_v76)
	uint32	revision;			// out: bits 15:8 (K1: 80)
	uint32	patch;				// out: bits 7:0 (K1: 2)
	uint32	ncores;				// out: register 0x08
	uint32	nlsid;				// out: register 0x0c
	uint32	corelsid;			// out: register 0x10 after the core reset
	uint32	fuse;				// out: register 0x34
	uint32	config;				// out: register 0x38
	uint32	protctrl;			// out: register 0x40

	uint32	clock_khz;			// out: programmed VPU clock
	uint32	apmu_pwr_status;	// out: APMU+0xf0
	uint32	apmu_vpu_pwr_ctrl;	// out: APMU+0xa8
	uint32	apmu_vpu_clk_res;	// out: APMU+0xa4
	uint32	reset_usecs;		// out: core reset (RESET -> CORELSID) time

	uint32	open_count;			// out: open file descriptors
	uint32	codecs_decode;		// out: 1 << LINLON_CODEC_* with firmware
	uint32	codecs_encode;		//		present (decoders, encoders)
	char	firmware_dir[64];	// out: firmware folder the driver uses
	uint32	reserved[8];

	// Version 2 (filled when the buffer holds them)
	uint32	irq_count;			// out: VPU interrupts since bring-up
	uint32	stream_active;		// out: 1 while a stream is open
	uint32	core_resets;		// out: recovery core resets since bring-up
	uint32	reserved2[5];
};


// #pragma mark - version 2: streaming decode


// linlon_stream_frame::format; same values and packing as wave511:
// 8-bit 4:2:0, cropped to the display size, no row padding.
enum {
	LINLON_FMT_I420	= 0,
	LINLON_FMT_NV12	= 1,
};

// linlon_stream_info::phase (numbering shared with WAVE511_PHASE_*)
enum {
	LINLON_PHASE_IDLE	= 0,	// no stream on this descriptor
	LINLON_PHASE_OPEN	= 1,	// firmware running, sequence not known yet
	LINLON_PHASE_SEQ	= 2,	// sequence known, frame buffers being set up
	LINLON_PHASE_READY	= 3,	// frame buffers given to the firmware
	LINLON_PHASE_END	= 5,	// end of stream (or sequence change) reached
	LINLON_PHASE_FAILED	= 6,	// see last_error; STREAM_OPEN again
};

struct linlon_stream_open {
	uint32	version;		// in: LINLON_IOCTL_VERSION (2)
	uint32	codec;			// in: LINLON_CODEC_H264, _HEVC, _VP9 (also
							// _VP8, _MPEG2, _MPEG4 when firmware exists)
	uint32	max_width;		// in: refuse larger streams; 0 = 4096
	uint32	max_height;		// in: 0 = 2304
	uint32	queue_frames;	// in: decoded pictures the driver may hold
							// for GET_FRAME; 0 = 2 (1..8)
	uint32	ring_kib;		// in: input buffers in total, KiB; 0 = 4096
							// (512..32768), split into 8 slots
	uint32	flags;			// in: LINLON_OPEN_*
	uint32	reserved[5];
};

// linlon_stream_open::flags
enum {
	// Frame buffers non-cacheable instead of cached + cache maintenance
	// (A/B switch for the copy-out cost; the result must be identical).
	LINLON_OPEN_NC_FRAMES	= 1u << 0,
	// Log every firmware message to the syslog (slow; bring-up only).
	LINLON_OPEN_TRACE		= 1u << 1,
	// Ask the firmware not to reorder (output in decode order).
	LINLON_OPEN_NO_REORDER	= 1u << 2,
};

// linlon_stream_feed::flags
enum {
	LINLON_FEED_EOS			= 1u << 0,	// no more data after these bytes
	LINLON_FEED_PTS			= 1u << 1,	// `pts` belongs to these bytes
	LINLON_FEED_END_OF_FRAME = 1u << 2,	// the bytes end an access unit
	LINLON_FEED_CODEC_CONFIG = 1u << 3,	// the bytes are only headers
};

struct linlon_stream_feed {
	const void*	data;		// in: Annex-B (H.264/HEVC) or frame bytes
	uint32		size;		// in: may be 0 (e.g. only LINLON_FEED_EOS)
	uint32		flags;		// in: LINLON_FEED_*
	int64		pts;		// in: with LINLON_FEED_PTS, any unit
	uint32		accepted;	// out: bytes taken; 0 = no free slot (or the
							// PTS table is full): DECODE, then retry
	uint32		ring_free;	// out: bytes the free slots hold
};

// linlon_stream_decode::status_flags (same bits as WAVE511_SF_*)
enum {
	LINLON_SF_SEQ_READY		= 1u << 0,
	LINLON_SF_NEED_DATA		= 1u << 1,	// a slot is free (and no EOS yet)
	LINLON_SF_FRAME_READY	= 1u << 2,
	LINLON_SF_QUEUE_FULL	= 1u << 3,	// take frames to keep it decoding
	LINLON_SF_BUSY			= 1u << 4,	// the firmware holds input
	LINLON_SF_END			= 1u << 5,	// end of stream reached; drain
	LINLON_SF_SEQ_CHANGED	= 1u << 6,	// buffers too small for the new
										// sequence: drain, STREAM_OPEN again
};

struct linlon_stream_decode {
	uint32	timeout_us;		// in: longest wait; 0 = look once (max 2 s)
	uint32	max_pictures;	// in: unused, for wave511 symmetry
	uint32	status_flags;	// out: LINLON_SF_*
	uint32	pictures;		// out: pictures that became ready in this call
	uint32	frames_ready;	// out: pictures waiting for GET_FRAME
	uint32	reserved;
};

// linlon_stream_frame::out_flags
enum {
	LINLON_FRAME_HAS_PTS	= 1u << 0,
	LINLON_FRAME_ERROR		= 1u << 1,	// firmware flagged it corrupt
};

// B_WOULD_BLOCK when no picture is waiting, B_BUFFER_OVERFLOW (picture
// kept, `bytes` = size needed) when `size` is too small; buffer NULL
// drops the picture.
struct linlon_stream_frame {
	uint32	format;			// in: LINLON_FMT_*
	uint32	size;			// in: bytes at `buffer`
	void*	buffer;			// in: user memory, or NULL
	uint32	width;			// out: display size
	uint32	height;
	uint32	bytes;			// out: bytes written (or needed)
	uint32	sequence;		// out: display order since OPEN/FLUSH
	uint32	fb_index;		// out: frame buffer it came from
	uint32	out_flags;		// out: LINLON_FRAME_*
	int64	pts;			// out: valid with LINLON_FRAME_HAS_PTS
	uint32	frame_flags;	// out: raw MVE_BUFFER_FRAME_FLAG_* word
	uint32	reserved;
};

// Same rules as WAVE511_STREAM_GET_FRAME_PLANES.
struct linlon_stream_frame_planes {
	uint32	version;		// in: 2
	uint32	format;			// in: LINLON_FMT_*
	uint32	max_width;		// in: largest display size the planes hold
	uint32	max_height;
	void*	plane[3];		// in: user memory
	uint32	stride[3];		// in: bytes from one row to the next
	uint32	flags;			// in: must be 0
	uint32	width;			// out
	uint32	height;
	uint32	sequence;
	uint32	fb_index;
	uint32	out_flags;
	uint32	frame_flags;
	int64	pts;
	uint32	flush_us;		// out: cache-invalidate time of this call
	uint32	copy_us;		// out: copy time of this call
	uint32	reserved[4];
};

struct linlon_stream_info {
	uint32		version;		// out: LINLON_IOCTL_VERSION
	uint32		phase;			// out: LINLON_PHASE_*
	int32		last_error;		// out: status_t that failed the stream
	uint32		fw_error_code;	// out: MVE_ERROR_* of a firmware ERROR
	char		fw_message[128];	// out: its text (or the last event text)
	uint32		codec;
	uint32		protocol;		// out: major << 8 | minor of the firmware
	uint32		alloc_width;	// out: FRAME_ALLOC_PARAM planar size
	uint32		alloc_height;
	uint32		display_width;	// out: visible size of the last frame
	uint32		display_height;
	uint32		stride;			// out: luma stride of the frame buffers
	uint32		buffers_min;	// out: SEQUENCE_PARAMETERS planar count
	uint32		fb_count;		// out: frame buffers allocated
	uint32		bitdepth;		// out: luma bit depth of the sequence
	uint32		interlaced;
	uint32		ring_size;		// out: bytes in all slots
	uint32		ring_free;		// out: bytes in the free slots
	uint32		slots_at_fw;	// out: input slots the firmware holds
	uint32		frames_at_fw;	// out: frame buffers the firmware holds
	uint32		frames_decoded;	// out: frames returned with a picture
	uint32		frames_fetched;	// out: copied out by GET_FRAME
	uint32		frames_dropped;	// out: dropped by FLUSH or NULL buffer
	uint32		frame_errors;	// out: corrupt flags + corrupt events
	uint32		queued;			// out: pictures waiting for GET_FRAME
	uint32		messages;		// out: firmware messages handled
	uint32		rpc_calls;		// out: firmware memory requests served
	uint32		rpc_pages;		// out: pages the firmware holds now
	uint32		pool_pages;		// out: non-cacheable pages in use
	uint32		irqs;			// out: interrupts during this stream
	uint32		polls;			// out: worker wake-ups without an IRQ
	uint32		switch_ins;		// out: job-queue adds
	uint32		idles;			// out: IDLE messages
	uint64		bytes_fed;
	uint64		bytes_consumed;	// out: bytes of returned input slots
	bigtime_t	open_usecs;		// out: STREAM_OPEN time (firmware start)
	bigtime_t	first_frame_usecs;	// out: OPEN to the first picture
	bigtime_t	copy_usecs;		// out: GET_FRAME copy time, total
	bigtime_t	flush_usecs;	// out: the cache part of copy_usecs
	uint32		reserved[8];
};


#endif	/* LINLON_K1_IOCTL_H */
