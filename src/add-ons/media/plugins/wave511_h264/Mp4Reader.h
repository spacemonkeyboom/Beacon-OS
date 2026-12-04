/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * Minimal ISO-BMFF (MP4/MOV) reader: the first H.264 ('avc1'/'avc3') video
 * track of a non-fragmented file, as length-prefixed access units plus the
 * avcC record. Audio and other tracks are not offered. It steps aside
 * (Sniff fails) when Haiku's ffmpeg add-on is installed or when the Wave511
 * decoder is not usable, so it only fills the gap on images that have no
 * other MP4 reader.
 */
#ifndef WAVE511_MP4_READER_H
#define WAVE511_MP4_READER_H


#include "ReaderPlugin.h"


class BPositionIO;


class Mp4Reader : public Reader {
public:
								Mp4Reader();
	virtual						~Mp4Reader();

	virtual	const char*			Copyright();
	virtual	status_t			Sniff(int32* streamCount);
	virtual	void				GetFileFormatInfo(media_file_format* mff);

	virtual	status_t			AllocateCookie(int32 streamNumber,
									void** cookie);
	virtual	status_t			FreeCookie(void* cookie);

	virtual	status_t			GetStreamInfo(void* cookie, int64* frameCount,
									bigtime_t* duration, media_format* format,
									const void** infoBuffer, size_t* infoSize);

	virtual	status_t			Seek(void* cookie, uint32 flags, int64* frame,
									bigtime_t* time);
	virtual	status_t			FindKeyFrame(void* cookie, uint32 flags,
									int64* frame, bigtime_t* time);

	virtual	status_t			GetNextChunk(void* cookie,
									const void** chunkBuffer,
									size_t* chunkSize,
									media_header* mediaHeader);

private:
	struct Sample {
		uint64		offset;
		uint32		size;
		uint32		key;
		bigtime_t	dts;	// microseconds
		bigtime_t	pts;	// microseconds, edit list applied
	};

	struct Track;

			status_t			_ParseMoov(const uint8* data, size_t size);
			status_t			_ParseTrak(const uint8* data, size_t size);
			status_t			_BuildSamples(Track& track);
			int64				_FindKey(uint32 flags, int64 frame,
									bigtime_t time) const;

			BPositionIO*		fIO;
			Sample*				fSamples;
			int64				fSampleCount;
			int64				fPosition;
			bigtime_t			fDuration;
			uint32				fWidth;
			uint32				fHeight;
			uint8*				fAvcC;
			size_t				fAvcCSize;
			uint8*				fChunk;
			size_t				fChunkCapacity;
			bool				fFoundTrack;
};


#endif	// WAVE511_MP4_READER_H
