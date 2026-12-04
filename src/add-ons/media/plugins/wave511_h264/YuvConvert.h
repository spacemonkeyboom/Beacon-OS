/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * I420 (8-bit 4:2:0 planar, limited range) to B_RGB32 or B_YCbCr422,
 * split into row bands over a small pool of threads that lives as long as
 * the converter.
 */
#ifndef WAVE511_YUV_CONVERT_H
#define WAVE511_YUV_CONVERT_H


#include <GraphicsDefs.h>
#include <OS.h>


struct yuv_planes {
	const uint8*	plane[3];	// Y, Cb, Cr
	uint32			stride[3];
	uint32			width;
	uint32			height;
};


enum yuv_matrix {
	YUV_MATRIX_BT601 = 0,
	YUV_MATRIX_BT709
};


class YuvConverter {
public:
								YuvConverter();
								~YuvConverter();

			// Writes `width` x `height` pixels of `space` (B_RGB32 or
			// B_YCbCr422) at `dst`, rows `dstBytesPerRow` apart. The source
			// picture is cropped or the rest left as it is when sizes
			// differ.
			status_t			Convert(const yuv_planes& source,
									color_space space, yuv_matrix matrix,
									void* dst, uint32 dstBytesPerRow,
									uint32 width, uint32 height);

private:
	struct Job {
		const yuv_planes*	source;
		color_space			space;
		yuv_matrix			matrix;
		uint8*				dst;
		uint32				dstBytesPerRow;
		uint32				width;
		uint32				height;
	};

	struct Worker {
		YuvConverter*		owner;
		thread_id			thread;
		sem_id				start;
		uint32				rowStart;
		uint32				rowEnd;
	};

			void				_StartPool();
	static	status_t			_WorkerEntry(void* data);
			void				_Run(uint32 rowStart, uint32 rowEnd);

			Job					fJob;
			Worker				fWorkers[3];
			int32				fWorkerCount;
			sem_id				fDone;
			bool				fPoolStarted;
	volatile bool				fQuit;
};


#endif	// WAVE511_YUV_CONVERT_H
