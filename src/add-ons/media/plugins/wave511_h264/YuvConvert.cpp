/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * Limited-range ("TV") Y'CbCr to RGB with the BT.601 or BT.709 matrix in
 * 16.16 fixed point, table driven. The coefficients are the published ones
 * (ITU-R BT.601 / BT.709, 8-bit 16..235 / 16..240 ranges).
 */


#include "YuvConvert.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>


namespace {

struct matrix_tables {
	int32	y[256];
	int32	rCr[256];
	int32	gCb[256];
	int32	gCr[256];
	int32	bCb[256];
};

static matrix_tables sTables[2];
static uint8 sClampStorage[1024];
static const int32 kClampOffset = 320;
static pthread_once_t sTablesOnce = PTHREAD_ONCE_INIT;


static void
init_tables()
{
	// x 65536: Y gain, Cr->R, Cb->G, Cr->G, Cb->B
	static const int32 kCoefficients[2][5] = {
		{ 76309, 104597, 25675, 53279, 132201 },	// BT.601
		{ 76309, 117489, 13975, 34925, 138438 },	// BT.709
	};
	for (int m = 0; m < 2; m++) {
		const int32* c = kCoefficients[m];
		for (int i = 0; i < 256; i++) {
			sTables[m].y[i] = c[0] * (i - 16) + 32768;
			sTables[m].rCr[i] = c[1] * (i - 128);
			sTables[m].gCb[i] = -c[2] * (i - 128);
			sTables[m].gCr[i] = -c[3] * (i - 128);
			sTables[m].bCb[i] = c[4] * (i - 128);
		}
	}
	for (int i = 0; i < 1024; i++) {
		int v = i - kClampOffset;
		sClampStorage[i] = v < 0 ? 0 : (v > 255 ? 255 : v);
	}
}


static inline uint32
pixel(const matrix_tables& t, const uint8* clamp, int32 y, int32 r, int32 g,
	int32 b)
{
	int32 yy = t.y[y];
	return 0xff000000u
		| ((uint32)clamp[(yy + r) >> 16] << 16)
		| ((uint32)clamp[(yy + g) >> 16] << 8)
		| (uint32)clamp[(yy + b) >> 16];
}


// One output row of RGB32 from a luma row and its chroma rows.
static void
row_rgb32(const matrix_tables& t, const uint8* yRow, const uint8* cbRow,
	const uint8* crRow, uint32* out, uint32 width)
{
	const uint8* clamp = sClampStorage + kClampOffset;
	uint32 pairs = width / 2;
	for (uint32 i = 0; i < pairs; i++) {
		int32 cb = cbRow[i];
		int32 cr = crRow[i];
		int32 r = t.rCr[cr];
		int32 g = t.gCb[cb] + t.gCr[cr];
		int32 b = t.bCb[cb];
		out[0] = pixel(t, clamp, yRow[0], r, g, b);
		out[1] = pixel(t, clamp, yRow[1], r, g, b);
		yRow += 2;
		out += 2;
	}
	if (width & 1) {
		int32 cb = cbRow[pairs];
		int32 cr = crRow[pairs];
		out[0] = pixel(t, clamp, yRow[0], t.rCr[cr], t.gCb[cb] + t.gCr[cr],
			t.bCb[cb]);
	}
}


// One output row of B_YCbCr422 (Y0 Cb Y1 Cr), chroma of the 4:2:0 row.
static void
row_ycbcr422(const uint8* yRow, const uint8* cbRow, const uint8* crRow,
	uint8* out, uint32 width)
{
	uint32 pairs = width / 2;
	for (uint32 i = 0; i < pairs; i++) {
		out[0] = yRow[0];
		out[1] = cbRow[i];
		out[2] = yRow[1];
		out[3] = crRow[i];
		yRow += 2;
		out += 4;
	}
	if (width & 1) {
		out[0] = yRow[0];
		out[1] = cbRow[pairs];
		out[2] = yRow[0];
		out[3] = crRow[pairs];
	}
}

}	// namespace


YuvConverter::YuvConverter()
	:
	fWorkerCount(0),
	fDone(-1),
	fPoolStarted(false),
	fQuit(false)
{
	pthread_once(&sTablesOnce, init_tables);
	memset(&fJob, 0, sizeof(fJob));
}


YuvConverter::~YuvConverter()
{
	fQuit = true;
	for (int32 i = 0; i < fWorkerCount; i++)
		release_sem(fWorkers[i].start);
	for (int32 i = 0; i < fWorkerCount; i++) {
		status_t result;
		wait_for_thread(fWorkers[i].thread, &result);
		delete_sem(fWorkers[i].start);
	}
	if (fDone >= 0)
		delete_sem(fDone);
}


void
YuvConverter::_StartPool()
{
	fPoolStarted = true;

	system_info info;
	int32 cpus = 1;
	if (get_system_info(&info) == B_OK)
		cpus = info.cpu_count;
	int32 wanted = cpus - 1;
	if (wanted > 3)
		wanted = 3;
	if (wanted <= 0)
		return;

	fDone = create_sem(0, "wave511 convert done");
	if (fDone < 0)
		return;

	for (int32 i = 0; i < wanted; i++) {
		Worker& worker = fWorkers[fWorkerCount];
		worker.owner = this;
		worker.start = create_sem(0, "wave511 convert start");
		if (worker.start < 0)
			break;
		worker.thread = spawn_thread(_WorkerEntry, "wave511 convert",
			B_DISPLAY_PRIORITY, &worker);
		if (worker.thread < 0) {
			delete_sem(worker.start);
			break;
		}
		resume_thread(worker.thread);
		fWorkerCount++;
	}
}


status_t
YuvConverter::_WorkerEntry(void* data)
{
	Worker* worker = (Worker*)data;
	YuvConverter* owner = worker->owner;
	while (true) {
		if (acquire_sem(worker->start) != B_OK || owner->fQuit)
			break;
		owner->_Run(worker->rowStart, worker->rowEnd);
		release_sem(owner->fDone);
	}
	return B_OK;
}


void
YuvConverter::_Run(uint32 rowStart, uint32 rowEnd)
{
	const yuv_planes& source = *fJob.source;
	const matrix_tables& t = sTables[fJob.matrix == YUV_MATRIX_BT709 ? 1 : 0];
	uint32 width = fJob.width < source.width ? fJob.width : source.width;

	for (uint32 y = rowStart; y < rowEnd; y++) {
		const uint8* yRow = source.plane[0] + (size_t)y * source.stride[0];
		const uint8* cbRow = source.plane[1]
			+ (size_t)(y / 2) * source.stride[1];
		const uint8* crRow = source.plane[2]
			+ (size_t)(y / 2) * source.stride[2];
		uint8* out = fJob.dst + (size_t)y * fJob.dstBytesPerRow;
		if (fJob.space == B_YCbCr422)
			row_ycbcr422(yRow, cbRow, crRow, out, width);
		else
			row_rgb32(t, yRow, cbRow, crRow, (uint32*)out, width);
	}
}


status_t
YuvConverter::Convert(const yuv_planes& source, color_space space,
	yuv_matrix matrix, void* dst, uint32 dstBytesPerRow, uint32 width,
	uint32 height)
{
	if (space != B_RGB32 && space != B_YCbCr422)
		return B_BAD_VALUE;
	if (dst == NULL || source.plane[0] == NULL)
		return B_BAD_VALUE;

	if (!fPoolStarted)
		_StartPool();

	fJob.source = &source;
	fJob.space = space;
	fJob.matrix = matrix;
	fJob.dst = (uint8*)dst;
	fJob.dstBytesPerRow = dstBytesPerRow;
	fJob.width = width;
	fJob.height = height;

	uint32 rows = height < source.height ? height : source.height;
	int32 bands = fWorkerCount + 1;
	if (rows < 64)
		bands = 1;
	// even band edges, so a band never splits a chroma row pair
	uint32 bandRows = ((rows + bands - 1) / bands + 1) & ~1u;

	int32 started = 0;
	uint32 row = bandRows;
	for (int32 i = 0; i < bands - 1 && row < rows; i++) {
		fWorkers[i].rowStart = row;
		fWorkers[i].rowEnd = row + bandRows < rows ? row + bandRows : rows;
		release_sem(fWorkers[i].start);
		started++;
		row += bandRows;
	}

	_Run(0, bandRows < rows ? bandRows : rows);

	for (int32 i = 0; i < started; i++)
		acquire_sem(fDone);

	return B_OK;
}
