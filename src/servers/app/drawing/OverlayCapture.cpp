/*
 * Copyright 2026, The Beacon Project.
 * Distributed under the terms of the MIT License.
 * SPDX-License-Identifier: MIT
 */


#include "OverlayCapture.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <OS.h>

#include "ParallelRows.h"
#include "ServerBitmap.h"

#include <video_overlay_ioctl.h>


/*!	The hardware video layer (Beacon: DC8200 overlay on the JH7110,
	saturn_overlay on the K1; video_overlay_ioctl.h) scans video and fullscreen GL frames
	out of their own buffers; app_server's frame buffer only holds the
	colour key (16,0,16) where a keyed video is, and whatever sat below a
	fullscreen scan-out (mostly black). Screenshots and screen recordings
	showed exactly that. Here the overlay's current buffer is mixed back in
	on the CPU, only when somebody reads the screen.

	The buffers are mapped through the SoC's uncached DDR alias, where every
	load is a bus transaction: each needed source row is copied once with
	64-bit loads into cached memory, converted to RGB, then scaled
	(bilinear, like the DC's filter) into the screen rectangle.
*/


namespace {

static const bigtime_t kRetryOpen = 5000000;	// after a failed open

static int sDevice = -1;
static bigtime_t sNextOpen = 0;
static area_id sSourceArea = -1;
static area_id sClone = -1;
static const uint8* sCloneBase = NULL;
static size_t sCloneSize = 0;


struct Coefficients {
	int32	y;		// all 16.16
	int32	rv;
	int32	gu;
	int32	gv;
	int32	bu;
};

// limited range (16..235 / 16..240)
static const Coefficients kBT709 = { 76309, 117489, -13975, -34925, 138438 };
static const Coefficients kBT601 = { 76309, 104597, -25675, -53279, 132201 };


struct SourceColumn {
	int32	x0;
	int32	x1;
	uint32	fraction;	// 0..256
};


struct Job {
	video_overlay_capture	capture;
	const uint8*			buffer;		// shown buffer in the clone
	Coefficients			coefficients;
	bool					keyed;

	uint8*					bits;		// the captured bitmap
	int32					bitsBPR;
	int32					originX;	// screen point of bitmap pixel 0,0
	int32					originY;
	int32					width;		// captured pixels
	int32					firstRow;	// bitmap rows this job covers
	int32					rows;

	// overlay rectangle in bitmap coordinates, clipped (left > right if
	// the overlay is not inside the capture)
	int32					left;
	int32					top;
	int32					right;
	int32					bottom;
	const SourceColumn*		columns;	// for left..right
};


static inline uint8
clamp_channel(int32 value)
{
	value >>= 16;
	return value < 0 ? 0 : (value > 255 ? 255 : (uint8)value);
}


static inline uint32
yuv_to_rgb(const Coefficients& c, int32 y, int32 u, int32 v)
{
	int32 luma = (y - 16) * c.y + 32768;	// + 0.5: rounding
	u -= 128;
	v -= 128;
	return 0xff000000u
		| ((uint32)clamp_channel(luma + c.rv * v) << 16)
		| ((uint32)clamp_channel(luma + c.gu * u + c.gv * v) << 8)
		| (uint32)clamp_channel(luma + c.bu * u);
}


/*!	Copies \a bytes from uncached memory with aligned 64-bit loads. Reads up
	to 7 bytes past the end; the planes' strides are multiples of 32, so the
	extra bytes are still inside the row.
*/
static void
copy_uncached(uint8* to, const uint8* from, size_t bytes)
{
	if (((addr_t)from & 7) != 0) {
		// not expected (all plane offsets are multiples of 32): no
		// misaligned loads on uncached memory
		const volatile uint8* source = from;
		for (size_t i = 0; i < bytes; i++)
			to[i] = source[i];
		return;
	}
	const volatile uint64* source = (const volatile uint64*)from;
	uint64* target = (uint64*)to;
	size_t words = (bytes + 7) / 8;
	size_t i = 0;
	for (; i + 4 <= words; i += 4) {
		uint64 a = source[i];
		uint64 b = source[i + 1];
		uint64 c = source[i + 2];
		uint64 d = source[i + 3];
		target[i] = a;
		target[i + 1] = b;
		target[i + 2] = c;
		target[i + 3] = d;
	}
	for (; i < words; i++)
		target[i] = source[i];
}


//!	Scratch memory for one thread's range of rows.
struct RowCache {
	uint32*	rgb[2];
	int32	row[2];
	uint8*	luma;		// raw copies of one source row
	uint8*	chroma;
	uint8*	chroma2;

	bool Init(const video_overlay_capture& c)
	{
		size_t width = c.src_width + 8;
		rgb[0] = (uint32*)malloc(width * 4);
		rgb[1] = (uint32*)malloc(width * 4);
		luma = (uint8*)malloc(width * 4 + 64);
		chroma = (uint8*)malloc(width + 64);
		chroma2 = (uint8*)malloc(width + 64);
		row[0] = row[1] = -1;
		return rgb[0] != NULL && rgb[1] != NULL && luma != NULL
			&& chroma != NULL && chroma2 != NULL;
	}

	~RowCache()
	{
		free(rgb[0]);
		free(rgb[1]);
		free(luma);
		free(chroma);
		free(chroma2);
	}
};


//!	Converts crop row \a y (0..src_height-1) into \a out (B,G,R,A).
static void
fetch_row(const Job& job, RowCache& cache, int32 y, uint32* out)
{
	const video_overlay_capture& c = job.capture;
	const Coefficients& k = job.coefficients;
	int32 pictureY = c.src_y + y;
	int32 width = c.src_width;
	const uint8* base = job.buffer;

	switch (c.format) {
		case VIDEO_OVERLAY_FMT_NV12:
		{
			copy_uncached(cache.luma, base + (size_t)pictureY * c.bytes_per_row
				+ c.src_x, width);
			copy_uncached(cache.chroma, base + c.chroma_offset
				+ (size_t)(pictureY / 2) * c.chroma_bytes_per_row + c.src_x,
				(width + 1) & ~1);
			for (int32 x = 0; x < width; x++) {
				const uint8* uv = cache.chroma + (x & ~1);
				out[x] = yuv_to_rgb(k, cache.luma[x], uv[0], uv[1]);
			}
			break;
		}
		case VIDEO_OVERLAY_FMT_I420:
		{
			size_t chromaRow = (size_t)(pictureY / 2) * c.chroma_bytes_per_row
				+ c.src_x / 2;
			copy_uncached(cache.luma, base + (size_t)pictureY * c.bytes_per_row
				+ c.src_x, width);
			copy_uncached(cache.chroma, base + c.chroma_offset + chromaRow,
				(width + 1) / 2);
			copy_uncached(cache.chroma2, base + c.cr_offset + chromaRow,
				(width + 1) / 2);
			for (int32 x = 0; x < width; x++) {
				out[x] = yuv_to_rgb(k, cache.luma[x], cache.chroma[x / 2],
					cache.chroma2[x / 2]);
			}
			break;
		}
		case VIDEO_OVERLAY_FMT_YUY2:
		{
			copy_uncached(cache.luma, base + (size_t)pictureY * c.bytes_per_row
				+ c.src_x * 2, ((width + 1) & ~1) * 2);
			for (int32 x = 0; x < width; x++) {
				const uint8* pair = cache.luma + (x & ~1) * 2;
				out[x] = yuv_to_rgb(k, pair[(x & 1) * 2], pair[1], pair[3]);
			}
			break;
		}
		default:
		{
			// XRGB: B,G,R,X in memory, as B_RGB32
			copy_uncached((uint8*)out, base + (size_t)pictureY
				* c.bytes_per_row + c.src_x * 4, width * 4);
			for (int32 x = 0; x < width; x++)
				out[x] |= 0xff000000u;
			break;
		}
	}
}


static const uint32*
cached_row(const Job& job, RowCache& cache, int32 y)
{
	if (cache.row[0] == y)
		return cache.rgb[0];
	if (cache.row[1] == y)
		return cache.rgb[1];
	// replace the slot not holding y - 1 (rows come in increasing order)
	int32 slot = cache.row[0] == y - 1 ? 1 : 0;
	fetch_row(job, cache, y, cache.rgb[slot]);
	cache.row[slot] = y;
	return cache.rgb[slot];
}


static inline uint32
lerp(uint32 a, uint32 b, uint32 f)
{
	// f in 0..256, per channel on two lanes at once
	uint32 g = 256 - f;
	uint32 rb = (((a & 0x00ff00ff) * g + (b & 0x00ff00ff) * f) >> 8)
		& 0x00ff00ff;
	uint32 ag = ((((a >> 8) & 0x00ff00ff) * g + ((b >> 8) & 0x00ff00ff) * f))
		& 0xff00ff00;
	return rb | ag;
}


static inline bool
in_key(uint32 pixel, uint32 low, uint32 high)
{
	for (int shift = 0; shift <= 16; shift += 8) {
		uint32 value = (pixel >> shift) & 0xff;
		if (value < ((low >> shift) & 0xff) || value > ((high >> shift) & 0xff))
			return false;
	}
	return true;
}


static void
fill_holes(const Job& job, uint32* row, int32 from, int32 to)
{
	uint32 background = 0xff000000u | job.capture.background;
	for (int32 x = from; x <= to; x++) {
		if (in_key(row[x], job.capture.key_low, job.capture.key_high))
			row[x] = background;
	}
}


static void
composite_rows(void* cookie, int32 first, int32 count)
{
	const Job& job = *(const Job*)cookie;
	const video_overlay_capture& c = job.capture;

	RowCache cache;
	if (!cache.Init(c))
		return;

	for (int32 i = first; i < first + count; i++) {
		int32 y = job.firstRow + i;
		uint32* row = (uint32*)(job.bits + (size_t)y * job.bitsBPR);
		bool inOverlay = y >= job.top && y <= job.bottom
			&& job.left <= job.right;
		if (!inOverlay) {
			if (job.keyed)
				fill_holes(job, row, 0, job.width - 1);
			continue;
		}
		if (job.keyed) {
			fill_holes(job, row, 0, job.left - 1);
			fill_holes(job, row, job.right + 1, job.width - 1);
		}

		// source rows for this screen row (pixel centres)
		int32 dstY = job.originY + y - c.dst_y;
		int64 position = ((int64)(2 * dstY + 1) * c.src_height
			- c.dst_height) * 65536 / (2 * c.dst_height);
		if (position < 0)
			position = 0;
		int32 y0 = (int32)(position >> 16);
		if (y0 > c.src_height - 1)
			y0 = c.src_height - 1;
		int32 y1 = y0 + 1 < c.src_height ? y0 + 1 : y0;
		uint32 fy = (uint32)((position >> 8) & 0xff);
		if (y1 == y0)
			fy = 0;

		const uint32* top = cached_row(job, cache, y0);
		const uint32* bottom = fy != 0 ? cached_row(job, cache, y1) : top;

		const SourceColumn* column = job.columns;
		for (int32 x = job.left; x <= job.right; x++, column++) {
			if (job.keyed && !in_key(row[x], c.key_low, c.key_high))
				continue;
			uint32 pixel = lerp(top[column->x0], top[column->x1],
				column->fraction);
			if (fy != 0) {
				pixel = lerp(pixel, lerp(bottom[column->x0],
					bottom[column->x1], column->fraction), fy);
			}
			row[x] = pixel | 0xff000000u;
		}
	}
}


static bool
open_device()
{
	if (sDevice >= 0)
		return true;
	bigtime_t now = system_time();
	if (now < sNextOpen)
		return false;
	sDevice = open(VIDEO_OVERLAY_CAPTURE_DEVICE, O_RDONLY | O_CLOEXEC);
	if (sDevice < 0 && errno == ENOENT) {
		// older JH7110 images publish only the dc8200 name
		sDevice = open(VIDEO_OVERLAY_DC8200_CAPTURE_DEVICE,
			O_RDONLY | O_CLOEXEC);
	}
	if (sDevice < 0) {
		sNextOpen = now + kRetryOpen;
		return false;
	}
	return true;
}


static void
close_device()
{
	if (sDevice >= 0)
		close(sDevice);
	sDevice = -1;
	sNextOpen = system_time() + kRetryOpen;
}


static bool
map_source(area_id area, size_t size)
{
	if (sClone >= 0 && sSourceArea == area && sCloneSize >= size)
		return true;
	if (sClone >= 0)
		delete_area(sClone);
	sClone = -1;
	sCloneBase = NULL;
	sSourceArea = -1;

	void* address = NULL;
	area_id clone = clone_area("overlay capture", &address, B_ANY_ADDRESS,
		B_READ_AREA, area);
	if (clone < 0)
		return false;
	area_info info;
	if (get_area_info(clone, &info) != B_OK || info.size < size) {
		delete_area(clone);
		return false;
	}
	sClone = clone;
	sCloneBase = (const uint8*)address;
	sCloneSize = info.size;
	sSourceArea = area;
	return true;
}


//!	Checks the geometry the driver reported against the mapped area.
static bool
valid_capture(const video_overlay_capture& c)
{
	if (c.src_width == 0 || c.src_height == 0 || c.dst_width == 0
		|| c.dst_height == 0 || c.width == 0 || c.height == 0
		|| (uint32)c.src_x + c.src_width > c.width
		|| (uint32)c.src_y + c.src_height > c.height
		|| c.bytes_per_row == 0)
		return false;

	uint64 end;
	switch (c.format) {
		case VIDEO_OVERLAY_FMT_NV12:
			if (c.bytes_per_row < c.width || c.chroma_bytes_per_row < c.width)
				return false;
			end = (uint64)c.chroma_offset
				+ (uint64)c.chroma_bytes_per_row * ((c.height + 1) / 2);
			break;
		case VIDEO_OVERLAY_FMT_I420:
		{
			if (c.bytes_per_row < c.width
				|| c.chroma_bytes_per_row < (c.width + 1u) / 2)
				return false;
			uint64 chroma = (uint64)c.chroma_bytes_per_row
				* ((c.height + 1) / 2);
			end = (uint64)(c.chroma_offset > c.cr_offset
				? c.chroma_offset : c.cr_offset) + chroma;
			break;
		}
		case VIDEO_OVERLAY_FMT_YUY2:
			if (c.bytes_per_row < c.width * 2u)
				return false;
			end = (uint64)c.bytes_per_row * c.height;
			break;
		case VIDEO_OVERLAY_FMT_XRGB:
			if (c.bytes_per_row < c.width * 4u)
				return false;
			end = (uint64)c.bytes_per_row * c.height;
			break;
		default:
			return false;
	}
	if (end < (uint64)c.bytes_per_row * c.height)
		end = (uint64)c.bytes_per_row * c.height;
	// + 8: copy_uncached() may read a word past a row end
	return (uint64)c.buffer_offset + end + 8 <= c.area_size;
}

}	// namespace


void
composite_hardware_overlay(ServerBitmap* bitmap, BRect bounds)
{
	if (bitmap == NULL || !bounds.IsValid())
		return;
	color_space space = bitmap->ColorSpace();
	if (space != B_RGB32 && space != B_RGBA32)
		return;

	if (!open_device())
		return;

	video_overlay_capture capture;
	memset(&capture, 0, sizeof(capture));
	if (ioctl(sDevice, VIDEO_OVERLAY_GET_CAPTURE, &capture,
			sizeof(capture)) != 0) {
		// an older driver without the capture ioctl
		if (errno != B_INTERRUPTED)
			close_device();
		return;
	}
	if ((capture.flags & VIDEO_OVERLAY_CAPTURE_VISIBLE) == 0 || capture.area < 0
		|| !valid_capture(capture)
		|| !map_source(capture.area, capture.area_size))
		return;

	Job job;
	job.capture = capture;
	job.buffer = sCloneBase + capture.buffer_offset;
	job.coefficients = (capture.flags & VIDEO_OVERLAY_CAPTURE_BT601) != 0
		? kBT601 : kBT709;
	job.keyed = (capture.flags & VIDEO_OVERLAY_CAPTURE_KEYED) != 0;
	job.bits = bitmap->Bits();
	job.bitsBPR = bitmap->BytesPerRow();
	job.originX = (int32)bounds.left;
	job.originY = (int32)bounds.top;
	job.width = bounds.IntegerWidth() + 1;
	int32 height = bounds.IntegerHeight() + 1;
	if (job.width > bitmap->Width())
		job.width = bitmap->Width();
	if (height > bitmap->Height())
		height = bitmap->Height();
	if (job.width <= 0 || height <= 0)
		return;

	// overlay rectangle in bitmap coordinates
	job.left = capture.dst_x - job.originX;
	job.top = capture.dst_y - job.originY;
	job.right = job.left + capture.dst_width - 1;
	job.bottom = job.top + capture.dst_height - 1;
	int32 clipLeft = job.left < 0 ? 0 : job.left;
	int32 clipTop = job.top < 0 ? 0 : job.top;
	int32 clipRight = job.right > job.width - 1 ? job.width - 1 : job.right;
	int32 clipBottom = job.bottom > height - 1 ? height - 1 : job.bottom;

	SourceColumn* columns = NULL;
	if (clipLeft <= clipRight && clipTop <= clipBottom) {
		columns = (SourceColumn*)malloc(sizeof(SourceColumn)
			* (clipRight - clipLeft + 1));
		if (columns == NULL)
			return;
		for (int32 x = clipLeft; x <= clipRight; x++) {
			int32 dstX = x - job.left;
			int64 position = ((int64)(2 * dstX + 1) * capture.src_width
				- capture.dst_width) * 65536 / (2 * capture.dst_width);
			if (position < 0)
				position = 0;
			SourceColumn& column = columns[x - clipLeft];
			column.x0 = (int32)(position >> 16);
			if (column.x0 > capture.src_width - 1)
				column.x0 = capture.src_width - 1;
			column.x1 = column.x0 + 1 < capture.src_width
				? column.x0 + 1 : column.x0;
			column.fraction = column.x1 == column.x0
				? 0 : (uint32)((position >> 8) & 0xff);
		}
	} else if (!job.keyed)
		return;		// on top, but not inside what was read

	job.left = clipLeft;
	job.top = clipTop;
	job.right = columns != NULL ? clipRight : -1;
	job.bottom = clipBottom;
	if (columns == NULL)
		job.left = 0;
	job.columns = columns;

	// on top: only the rectangle's rows; keyed: every row (holes)
	if (job.keyed) {
		job.firstRow = 0;
		job.rows = height;
	} else {
		job.firstRow = clipTop;
		job.rows = clipBottom - clipTop + 1;
	}

	size_t work = (size_t)job.rows * job.width * 4;
	if (!parallel_rows(job.rows, work, composite_rows, &job))
		composite_rows(&job, 0, job.rows);

	free(columns);
}
