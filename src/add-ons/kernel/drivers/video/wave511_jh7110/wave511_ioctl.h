/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * ioctl contract between /dev/video/wave511/<n> and the userland test
 * wave511_h264_test. One call decodes one whole H.264 Annex-B stream
 * held in user memory and reports the first displayed frame. It is a
 * hardware proof, not the media-kit interface.
 *
 * This file contains no third-party code.
 */
#ifndef WAVE511_JH7110_IOCTL_H
#define WAVE511_JH7110_IOCTL_H


#include <Drivers.h>
#include <SupportDefs.h>


#define WAVE511_IOCTL_VERSION		7
// Oldest version STREAM_OPEN and DECODE_TEST still accept.
#define WAVE511_IOCTL_MIN_VERSION	6
// wave511_info was this size up to version 6. GET_INFO with a buffer of
// this size (and less than sizeof(wave511_info)) reports version 6, so
// version-6 clients that test for equality keep working.
#define WAVE511_INFO_V6_SIZE		16

enum {
	// buffer: wave511_info
	WAVE511_GET_INFO = B_DEVICE_OP_CODES_END + 0x5110,
	// buffer: wave511_decode_test
	WAVE511_DECODE_TEST,
	// no buffer: load chagall.bin from /boot/home and run INIT_VPU.
	// Returns B_OK when already running. After a failed init the
	// decoder is held in reset and later calls return B_BUSY until
	// the next boot.
	WAVE511_LOAD_FIRMWARE,

	// Version 6: streaming decode (docs/beacon/WAVE511-DECODE.md "API").
	// One decoder session per open file descriptor; a second open()
	// returns B_BUSY. All calls on one descriptor are serialised.
	// buffer: wave511_stream_open. Creates the decoder instance (tears
	// down an earlier stream on this descriptor first).
	WAVE511_STREAM_OPEN,
	// buffer: wave511_stream_feed. Appends Annex-B bytes to the ring.
	WAVE511_STREAM_FEED,
	// buffer: wave511_stream_decode. INIT_SEQ when needed, then DEC_PIC
	// while data, time and free frame buffers allow.
	WAVE511_STREAM_DECODE,
	// buffer: wave511_stream_frame. Copies out the next displayed picture.
	WAVE511_STREAM_GET_FRAME,
	// no buffer. Seek: drops queued data, pending pictures and the
	// decoder's reference frames; the sequence (frame buffers) is kept.
	WAVE511_STREAM_FLUSH,
	// buffer: wave511_stream_info.
	WAVE511_STREAM_INFO,

	// Version 7: buffer: wave511_stream_frame_planes. Like GET_FRAME, but
	// copies straight into caller planes with caller strides (e.g. the
	// AVFrame from ff_get_buffer), so the caller needs no bounce buffer.
	WAVE511_STREAM_GET_FRAME_PLANES,
	WAVE511_STREAM_TEST_WEDGE,	// test only (2026-12-06): mark the stream
								// hung; closing it resets the VPU
};


// Stage reached by the decode test. A failure reports the stage that
// failed in `stage` and the status in `status`.
enum {
	WAVE511_STAGE_NONE = 0,
	WAVE511_STAGE_CHECK,		// firmware running, arguments valid
	WAVE511_STAGE_VPU_INFO,		// W5_QUERY GET_VPU_INFO
	WAVE511_STAGE_ALLOC,		// DMA areas
	WAVE511_STAGE_CREATE,		// W5_CREATE_INSTANCE
	WAVE511_STAGE_INIT_SEQ,		// W5_INIT_SEQ and its interrupt
	WAVE511_STAGE_SEQ_RESULT,	// W5_QUERY GET_RESULT after INIT_SEQ
	WAVE511_STAGE_SET_FB,		// W5_SET_FB, linear then compressed
	WAVE511_STAGE_DEC_PIC,		// W5_DEC_ENC_PIC loop
	WAVE511_STAGE_DESTROY,		// W5_DESTROY_INSTANCE
	WAVE511_STAGE_DONE
};


struct wave511_info {
	uint32	version;			// out: WAVE511_IOCTL_VERSION
	uint32	product_code;		// out: word at 0x1044 (0 if not read)
	uint32	firmware_running;	// out: 1 after chagall.bin init succeeded
	uint32	vcpu_pc;			// out: W5_VCPU_CUR_PC (0 if not read)

	// Version 7. Filled only when the GET_INFO buffer holds the whole
	// struct; with WAVE511_INFO_V6_SIZE bytes `version` reads 6.
	uint32	min_version;		// out: WAVE511_IOCTL_MIN_VERSION
	uint32	features;			// out: WAVE511_FEATURE_*
	uint32	reserved[2];
};


// wave511_info::features (version 7)
enum {
	WAVE511_FEATURE_FRAME_PLANES	= 1u << 0,	// STREAM_GET_FRAME_PLANES
	// 2026-12-06 (no struct changes, version stays 7):
	WAVE511_FEATURE_SEEK_KEEPS_RING	= 1u << 1,	// STREAM_FLUSH is safe for
												// seeks (ring kept at the
												// firmware read pointer)
	WAVE511_FEATURE_PTS_BACKPRESSURE = 1u << 2,	// FEED takes 0 bytes when the
												// PTS FIFO is full
	WAVE511_FEATURE_RECOVER			= 1u << 3,	// a hung VPU is reset at
												// close, no reboot needed
};


struct wave511_decode_test {
	// in
	uint32		version;		// WAVE511_IOCTL_VERSION
	uint32		stream_size;	// bytes at `stream`, at most 64 MiB (fed through a 1 MiB ring)
	const void*	stream;			// Annex-B H.264, whole clip
	uint32		max_frames;		// stop after this many DEC_PIC results
	uint32		display_width;	// from the avc1 box, for the checksum
	uint32		display_height;
	void*		y_out;			// optional: display_width*display_height
	uint32		y_out_size;		//   bytes of the first displayed luma

	// out
	uint32		stage;			// WAVE511_STAGE_*
	int32		status;			// status_t of the failing stage, or B_OK
	uint32		fail_reason;	// W5_RET_FAIL_REASON or W5_RET_DEC_ERR_INFO
	uint32		fw_version;		// W5_RET_FW_VERSION
	uint32		product_name;	// W5_RET_PRODUCT_NAME, four ASCII bytes
	uint32		pic_width;		// W5_RET_DEC_PIC_SIZE after INIT_SEQ
	uint32		pic_height;
	uint32		min_fb;			// W5_RET_DEC_NUM_REQUIRED_FB
	uint32		frames_decoded;	// DEC_PIC results with decoded index >= 0
	uint32		frames_displayed;	// results with display index >= 0
	uint32		first_y_fnv1a;	// FNV-1a 32 over the first displayed luma,
								// display_width x display_height, row order
	uint32		first_y_untouched;	// 1 if that luma still held the fill byte
	bigtime_t	decode_usecs;	// wall time of the DEC_PIC loop

	// Version 2: diagnostic options. All zero = the version 1 behaviour.
	// in
	uint32		flags;			// WAVE511_TF_*
	uint32		ring_kib;		// bitstream ring, KiB; 0 = 1024
	uint32		work_kib;		// work buffer, KiB; 0 = 1784
	uint32		bs_option_set;	// bits ORed into W5_BS_OPTION
	// out
	uint32		consumed_bytes;	// how far the VPU read pointer moved
	uint32		fills;			// ring fills that copied data
	uint32		timeout_pc;		// W5_VCPU_CUR_PC at a timeout, else 0
	uint32		timeout_reason;	// W5_VPU_VINT_REASON at a timeout
	// cache self-test (WAVE511_TF_SELFTEST), microseconds for 1 MiB
	uint32		st_warm_us;		// read, lines already cached
	uint32		st_flushed_us;	// read right after Flush64 of every line
	uint32		st_evicted_us;	// read after streaming 4 MiB through L2
	uint32		st_data_ok;		// 1 if the pattern survived the flush

	// Version 3: stall diagnosis (2026-12-03, mid-stream DEC_PIC that is
	// queued but never starts).
	// in
	uint32		extra_fb;		// frame buffers beyond min_fb + 1 (0..8)
	// out
	uint32		rescues;		// timeouts a rescue step resolved
	uint32		rescue_kinds;	// OR of WAVE511_RESCUE_* that worked
	uint32		disp_leak_max;	// most display flags still set after
								// our UPDATE_DISP_FLAG (should be 0)
	uint32		report_max;		// most reports left after GET_RESULT
	uint32		timeout_disp_idc;	// display flags at the first timeout
	uint32		timeout_queue;	// W5_RET_QUEUE_STATUS at the first timeout
	uint32		timeout_debug;	// GET_DEBUG_INFO primary reason, or
								// 0xffffffff if the query was refused

	// Version 4: task-buffer budget diagnosis (2026-12-03). Every stall
	// so far fits bytes consumed + frames x ~3 bytes per macroblock of
	// about 4 MiB, the shape of VLC/param data that is never reused.
	// in
	uint32		task_pct;		// task buffer size in percent of
								// vlc*vlc_num + param*cq_depth; 0 = 100
								// (50..400)
	uint32		vlc_num;		// VLC buffers in the task layout;
								// 0 = 3, the StarFive SDK value (1..4)
	// out
	uint32		task_bytes;		// task buffer size given to SET_FB
	uint32		vlc_bytes;		// W5_RET_VLC_BUF_SIZE from INIT_SEQ
	uint32		param_bytes;	// W5_RET_PARAM_BUF_SIZE from INIT_SEQ
	uint32		task_hw;		// highest non-zero byte + 1 in the task
								// buffer at the end (or first timeout)
	uint32		work_hw;		// same for the work buffer

	// Version 5 (2026-12-03): chagall.bin is the StarFive vendor-SDK
	// firmware, whose SDK uses VLC_BUF_NUM 3 and COMMAND_QUEUE_DEPTH 4.
	// The Linux wave5 values (2 and 2) leave the firmware's linear task
	// pointer running into the end of the buffer. See WAVE511-DECODE.md.
	// in
	uint32		cq_depth;		// command queue depth given to
								// CREATE_INSTANCE and used in the task
								// size; 0 = 4 (1..4)
};


// Rescue steps tried, in this order, when a DEC_PIC times out (version 3).
enum {
	// GET_RESULT for reports the firmware still holds, then wait again.
	WAVE511_RESCUE_REPORT	= 1u << 0,
	// Clear the display flags the firmware still reports set, then wait.
	WAVE511_RESCUE_DISP		= 1u << 1,
	// Clear every display flag (all registered buffers), then wait.
	WAVE511_RESCUE_ALL_DISP	= 1u << 2,
};


// Diagnostic flags for wave511_decode_test::flags (version 2).
enum {
	// Before each DEC_PIC, stream 4 MiB of a dummy cached area through the
	// 2 MiB L2 so every dirty line is written back (the effect StarFive's
	// sifive_ccache_flush_entire() has for buffers of 512 KiB and more).
	WAVE511_TF_EVICT_L2		= 1u << 0,
	// Before each DEC_PIC, Flush64 the whole bitstream ring.
	WAVE511_TF_FLUSH_RING	= 1u << 1,
	// Before each DEC_PIC, Flush64 every frame/task buffer.
	WAVE511_TF_FLUSH_FRAMES	= 1u << 2,
	// W5_BS_OPTION without BSOPTION_ENABLE_EXPLICIT_END.
	WAVE511_TF_NO_EXPLICIT_END = 1u << 3,
	// Do not rewrite W5_BS_RD_PTR before each DEC_PIC (write ptr only).
	WAVE511_TF_NO_RD_REWRITE = 1u << 4,
	// Program secondary-AXI base 0 with size 0 at CREATE_INSTANCE.
	WAVE511_TF_SECAXI_ZERO	= 1u << 5,
	// Log read/write pointers and bytes consumed for every picture.
	WAVE511_TF_VERBOSE		= 1u << 6,
	// Run the CPU cache self-test first (results in st_*), then decode.
	WAVE511_TF_SELFTEST		= 1u << 7,
	// Version 3: after every picture clear the display flag of every
	// registered buffer, not only the one just displayed.
	WAVE511_TF_HEAL_DISP	= 1u << 8,
	// Version 3: on a DEC_PIC timeout fail at once (no rescue steps).
	WAVE511_TF_NO_RESCUE	= 1u << 9,
};


// #pragma mark - version 6: streaming decode


enum {
	WAVE511_CODEC_H264	= 1,
	// Beacon 0.7: H.265/HEVC Main (8-bit 4:2:0), same streaming calls.
	// Drivers before 0.7 refuse it with B_BAD_VALUE.
	WAVE511_CODEC_HEVC	= 2,
};

// wave511_stream_frame::format. Both are 8-bit 4:2:0, tightly packed
// (no row padding), cropped to the display size: Y is width x height,
// each chroma plane (I420: Cb then Cr) is ((width+1)/2) x ((height+1)/2),
// NV12 has one interleaved CbCr plane of (width+1)/2 pairs per row.
enum {
	WAVE511_FMT_I420	= 0,
	WAVE511_FMT_NV12	= 1,
};

// wave511_stream_info::phase
enum {
	WAVE511_PHASE_IDLE = 0,	// descriptor open, no WAVE511_STREAM_OPEN yet
	WAVE511_PHASE_OPEN,		// instance created, waiting for data
	WAVE511_PHASE_SEQ,		// INIT_SEQ running
	WAVE511_PHASE_READY,	// frame buffers registered
	WAVE511_PHASE_PIC,		// one DEC_PIC running
	WAVE511_PHASE_END,		// end of stream (or sequence change) reached
	WAVE511_PHASE_FAILED,	// see last_error; WAVE511_STREAM_OPEN again
};

struct wave511_stream_open {
	uint32	version;		// in: WAVE511_IOCTL_VERSION
	uint32	codec;			// in: WAVE511_CODEC_H264
	uint32	max_width;		// in: refuse larger streams; 0 = 1920
	uint32	max_height;		// in: 0 = 1920
	uint32	queue_frames;	// in: decoded pictures the driver may hold
							// for WAVE511_STREAM_GET_FRAME; 0 = 2 (1..8)
	uint32	ring_kib;		// in: bitstream ring, KiB; 0 = 1024
							// (64..16384)
	uint32	flags;			// in: version 6: must be 0; version 7:
							// WAVE511_OPEN_* (test switches)
	uint32	reserved[5];
};

// wave511_stream_open::flags (version 7). Both are A/B test switches for
// the copy-out cost; production callers pass 0.
enum {
	// Before a copy-out, issue the Flush64 stores back to back with one
	// fence at the end instead of a fence after every line (the order
	// Linux sifive_ccache uses). Trust it only after --ref-yuv runs match.
	WAVE511_OPEN_FLUSH_ONE_FENCE	= 1u << 0,
	// Copy-out with user_memcpy per row (the kernel's generic memcpy, the
	// version-6 code) instead of the unrolled 64-byte copy.
	WAVE511_OPEN_PLAIN_COPY			= 1u << 1,
};

// Feed flags
enum {
	// No more data after these bytes. Takes effect only when every byte
	// of this call was accepted.
	WAVE511_FEED_EOS	= 1u << 0,
	// `pts` belongs to the access unit in these bytes. Pushed once, when
	// every byte of this call was accepted; pictures take PTS values in
	// decode order, so feed one access unit per PTS-flagged call.
	WAVE511_FEED_PTS	= 1u << 1,
};

struct wave511_stream_feed {
	const void*	data;		// in: Annex-B bytes (user memory)
	uint32		size;		// in: may be 0 (e.g. only WAVE511_FEED_EOS)
	uint32		flags;		// in: WAVE511_FEED_*
	int64		pts;		// in: with WAVE511_FEED_PTS, any unit
	uint32		accepted;	// out: bytes copied; retry the rest later
	uint32		ring_free;	// out: free ring bytes after this call
};

// wave511_stream_decode::status_flags
enum {
	WAVE511_SF_SEQ_READY	= 1u << 0,	// sequence known; STREAM_INFO valid
	WAVE511_SF_NEED_DATA	= 1u << 1,	// feed more (or WAVE511_FEED_EOS)
	WAVE511_SF_FRAME_READY	= 1u << 2,	// frames_ready > 0
	WAVE511_SF_QUEUE_FULL	= 1u << 3,	// take frames before decoding on
	WAVE511_SF_BUSY			= 1u << 4,	// a picture is still decoding
	WAVE511_SF_END			= 1u << 5,	// stream ended; drain frames
	WAVE511_SF_SEQ_CHANGED	= 1u << 6,	// new SPS size/profile: drain the
										// frames, then STREAM_OPEN again
};

struct wave511_stream_decode {
	uint32	timeout_us;		// in: longest wait for the VPU in this call;
							// 0 = look once, never sleep (max 2000000)
	uint32	max_pictures;	// in: DEC_PIC results to take; 0 = no limit
	uint32	status_flags;	// out: WAVE511_SF_*
	uint32	pictures;		// out: DEC_PIC results taken in this call
	uint32	frames_ready;	// out: pictures waiting for GET_FRAME
	uint32	reserved;
};

// wave511_stream_frame::out_flags
enum {
	WAVE511_FRAME_HAS_PTS	= 1u << 0,	// `pts` came from a feed
	WAVE511_FRAME_ERROR		= 1u << 1,	// the decoder reported an error
										// for this picture (concealed)
};

// Returns B_WOULD_BLOCK when no picture is waiting, B_BUFFER_OVERFLOW
// (picture kept, `bytes` = size needed) when `size` is too small.
// buffer NULL drops the picture.
struct wave511_stream_frame {
	uint32	format;			// in: WAVE511_FMT_*
	uint32	size;			// in: bytes at `buffer`
	void*	buffer;			// in: user memory, or NULL
	uint32	width;			// out: display (cropped) size
	uint32	height;
	uint32	bytes;			// out: bytes written (or needed)
	uint32	sequence;		// out: display order, from 0 since OPEN/FLUSH
	uint32	fb_index;		// out: frame buffer it came from
	uint32	out_flags;		// out: WAVE511_FRAME_*
	int64	pts;			// out: valid with WAVE511_FRAME_HAS_PTS
	uint32	pic_type;		// out: W5_RET_DEC_PIC_TYPE of its decode
	uint32	reserved;
};

struct wave511_stream_info {
	uint32		version;		// out: WAVE511_IOCTL_VERSION
	uint32		phase;			// out: WAVE511_PHASE_*
	int32		last_error;		// out: status_t that failed the stream
	uint32		fail_reason;	// out: firmware fail reason / error info
	uint32		pic_width;		// out: coded size (W5_RET_DEC_PIC_SIZE)
	uint32		pic_height;
	uint32		crop_left;		// out: crop from the SPS
	uint32		crop_right;
	uint32		crop_top;
	uint32		crop_bottom;
	uint32		display_width;	// out: pic size minus crop
	uint32		display_height;
	uint32		min_fb;			// out: W5_RET_DEC_NUM_REQUIRED_FB
	uint32		fb_count;		// out: frame buffers registered
	uint32		stride;			// out: linear luma stride
	uint32		profile;		// out: H.264 profile_idc
	uint32		fw_version;		// out
	uint32		ring_size;		// out: bytes
	uint32		ring_free;		// out: bytes the next FEED can take
	uint32		frames_decoded;	// out: since STREAM_OPEN
	uint32		frames_displayed;
	uint32		frames_fetched;	// out: copied out by GET_FRAME
	uint32		frames_dropped;	// out: dropped by FLUSH or NULL buffer
	uint32		frame_errors;	// out: pictures with an error report
	uint32		starvations;	// out: BSBUF_EMPTY interrupts
	uint32		queued;			// out: pictures waiting for GET_FRAME
	uint64		bytes_fed;		// out
	uint64		bytes_consumed;	// out: VPU read pointer progress
	bigtime_t	decode_usecs;	// out: VPU time, DEC_PIC issue to done
	bigtime_t	copy_usecs;		// out: time spent in GET_FRAME copies,
								// Flush64 included
	// Version 7 (was reserved; the struct size is unchanged).
	bigtime_t	flush_usecs;	// out: the Flush64 part of copy_usecs
	uint32		reserved[2];
};


// Version 7: WAVE511_STREAM_GET_FRAME_PLANES. Same queue and results as
// WAVE511_STREAM_GET_FRAME: B_WOULD_BLOCK when no picture is waiting.
// B_BUFFER_OVERFLOW keeps the picture when it is larger than max_width x
// max_height or a stride is smaller than its plane row (width/height say
// what is needed). B_BAD_ADDRESS keeps the picture when a plane is not
// writable user memory. plane[0] NULL drops the picture.
// Plane rows: Y `width` bytes x `height` rows; I420 Cb and Cr
// (width+1)/2 bytes x (height+1)/2 rows each; NV12 CbCr (plane[1])
// 2*((width+1)/2) bytes x (height+1)/2 rows, plane[2] unused.
struct wave511_stream_frame_planes {
	uint32	version;		// in: 7
	uint32	format;			// in: WAVE511_FMT_*
	uint32	max_width;		// in: largest display size the planes hold
	uint32	max_height;
	void*	plane[3];		// in: user memory
	uint32	stride[3];		// in: bytes from one row to the next
	uint32	flags;			// in: must be 0
	uint32	width;			// out: display (cropped) size
	uint32	height;
	uint32	sequence;		// out: as wave511_stream_frame
	uint32	fb_index;
	uint32	out_flags;		// out: WAVE511_FRAME_*
	uint32	pic_type;
	int64	pts;			// out: valid with WAVE511_FRAME_HAS_PTS
	uint32	flush_us;		// out: Flush64 time of this call
	uint32	copy_us;		// out: copy time of this call, after the flush
	uint32	reserved[4];
};


#endif	/* WAVE511_JH7110_IOCTL_H */
