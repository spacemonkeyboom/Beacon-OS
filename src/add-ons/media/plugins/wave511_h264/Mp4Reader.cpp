/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * Written from the ISO base media file format box layout (ISO/IEC
 * 14496-12: moov/trak/mdia/minf/stbl, stsd, stts, ctts, stss, stsc,
 * stsz/stz2, stco/co64, mdhd, hdlr, tkhd, edts/elst) and the avcC record
 * (ISO/IEC 14496-15). No third-party code.
 */


#include "Mp4Reader.h"

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <DataIO.h>
#include <MediaDefs.h>
#include <MediaFormats.h>

#include "Wave511Plugin.h"


static const size_t kMaxMoovSize = 64 * 1024 * 1024;
static const uint32 kMaxSamples = 8 * 1024 * 1024;
static const uint32 kMaxSampleSize = 16 * 1024 * 1024;


#define FOURCC(a, b, c, d) \
	(((uint32)(a) << 24) | ((uint32)(b) << 16) | ((uint32)(c) << 8) \
		| (uint32)(d))


static inline uint32
be16(const uint8* p)
{
	return ((uint32)p[0] << 8) | p[1];
}


static inline uint32
be32(const uint8* p)
{
	return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) | ((uint32)p[2] << 8)
		| p[3];
}


static inline uint64
be64(const uint8* p)
{
	return ((uint64)be32(p) << 32) | be32(p + 4);
}


// Walks the boxes in [data, data + size).
class BoxIterator {
public:
	BoxIterator(const uint8* data, size_t size)
		:
		fData(data),
		fEnd(data + size),
		fPayload(NULL),
		fPayloadSize(0),
		fType(0)
	{
	}

	bool Next()
	{
		if (fPayload != NULL)
			fData = fPayload + fPayloadSize;
		if (fEnd - fData < 8)
			return false;
		uint64 size = be32(fData);
		fType = be32(fData + 4);
		size_t header = 8;
		if (size == 1) {
			if (fEnd - fData < 16)
				return false;
			size = be64(fData + 8);
			header = 16;
		} else if (size == 0)
			size = fEnd - fData;
		if (size < header || size > (uint64)(fEnd - fData))
			return false;
		fPayload = fData + header;
		fPayloadSize = size - header;
		return true;
	}

	uint32			Type() const { return fType; }
	const uint8*	Payload() const { return fPayload; }
	size_t			PayloadSize() const { return fPayloadSize; }

private:
	const uint8*	fData;
	const uint8*	fEnd;
	const uint8*	fPayload;
	size_t			fPayloadSize;
	uint32			fType;
};


struct table_ref {
	const uint8*	data;
	size_t			size;
};


struct Mp4Reader::Track {
	uint32		timescale;
	uint64		duration;
	uint32		handler;
	uint32		codec;
	uint32		width;
	uint32		height;
	const uint8* avcC;
	size_t		avcCSize;
	int64		mediaTime;		// first edit's media_time, track timescale
	table_ref	stts, ctts, stss, stsc, stsz, stz2, stco, co64;
};


Mp4Reader::Mp4Reader()
	:
	fIO(NULL),
	fSamples(NULL),
	fSampleCount(0),
	fPosition(0),
	fDuration(0),
	fWidth(0),
	fHeight(0),
	fAvcC(NULL),
	fAvcCSize(0),
	fChunk(NULL),
	fChunkCapacity(0),
	fFoundTrack(false)
{
}


Mp4Reader::~Mp4Reader()
{
	free(fSamples);
	free(fAvcC);
	free(fChunk);
}


const char*
Mp4Reader::Copyright()
{
	return "Beacon MP4 reader for Wave511 H.264, (c) 2026 The Beacon Project "
		"(MIT)";
}


status_t
Mp4Reader::Sniff(int32* _streamCount)
{
	fIO = dynamic_cast<BPositionIO*>(Source());
	if (fIO == NULL)
		return B_NOT_SUPPORTED;

	uint8 head[16];
	if (fIO->ReadAt(0, head, 12) != 12)
		return B_NOT_SUPPORTED;
	uint32 firstType = be32(head + 4);
	if (firstType != FOURCC('f', 't', 'y', 'p')
		&& firstType != FOURCC('m', 'o', 'o', 'v')
		&& firstType != FOURCC('m', 'd', 'a', 't')
		&& firstType != FOURCC('f', 'r', 'e', 'e')
		&& firstType != FOURCC('w', 'i', 'd', 'e')) {
		return B_NOT_SUPPORTED;
	}

	// The ffmpeg add-on reads MP4 with audio; leave the file to it. Without
	// the Wave511 decoder nothing could decode what we would offer.
	if (wave511_ffmpeg_addon_present()) {
		wave511_log("reader: ffmpeg add-on installed, leaving MP4 to it");
		return B_NOT_SUPPORTED;
	}
	if (!wave511_hardware_present())
		return B_NOT_SUPPORTED;

	off_t fileSize = fIO->Seek(0, SEEK_END);
	if (fileSize <= 0)
		return B_NOT_SUPPORTED;

	// find moov among the top-level boxes (it may follow mdat)
	off_t position = 0;
	while (position + 8 <= fileSize) {
		if (fIO->ReadAt(position, head, 16) < 8)
			return B_NOT_SUPPORTED;
		uint64 size = be32(head);
		uint32 type = be32(head + 4);
		uint32 header = 8;
		if (size == 1) {
			size = be64(head + 8);
			header = 16;
		} else if (size == 0)
			size = fileSize - position;
		if (size < header || position + (off_t)size > fileSize) {
			// a truncated last box: stop
			break;
		}
		if (type == FOURCC('m', 'o', 'o', 'v')) {
			size_t payloadSize = size - header;
			if (payloadSize > kMaxMoovSize)
				return B_NOT_SUPPORTED;
			uint8* moov = (uint8*)malloc(payloadSize);
			if (moov == NULL)
				return B_NO_MEMORY;
			status_t status = B_NOT_SUPPORTED;
			if (fIO->ReadAt(position + header, moov, payloadSize)
					== (ssize_t)payloadSize) {
				status = _ParseMoov(moov, payloadSize);
			}
			free(moov);
			if (status != B_OK)
				return status;
			break;
		}
		position += size;
	}

	if (!fFoundTrack || fSampleCount == 0)
		return B_NOT_SUPPORTED;

	wave511_log("reader: H.264 %" B_PRIu32 "x%" B_PRIu32 ", %" B_PRId64
		" samples, %" B_PRId64 " us", fWidth, fHeight, fSampleCount,
		fDuration);
	*_streamCount = 1;
	return B_OK;
}


status_t
Mp4Reader::_ParseMoov(const uint8* data, size_t size)
{
	BoxIterator boxes(data, size);
	while (boxes.Next()) {
		if (boxes.Type() != FOURCC('t', 'r', 'a', 'k'))
			continue;
		if (_ParseTrak(boxes.Payload(), boxes.PayloadSize()) == B_OK)
			return B_OK;
	}
	return B_NOT_SUPPORTED;
}


status_t
Mp4Reader::_ParseTrak(const uint8* data, size_t size)
{
	Track track;
	memset(&track, 0, sizeof(track));

	BoxIterator trak(data, size);
	while (trak.Next()) {
		if (trak.Type() == FOURCC('e', 'd', 't', 's')) {
			BoxIterator edts(trak.Payload(), trak.PayloadSize());
			while (edts.Next()) {
				if (edts.Type() != FOURCC('e', 'l', 's', 't'))
					continue;
				const uint8* p = edts.Payload();
				size_t n = edts.PayloadSize();
				if (n < 8 || be32(p + 4) == 0)
					continue;
				uint8 version = p[0];
				// first edit; an empty edit (media_time -1) is skipped
				const uint8* e = p + 8;
				size_t entrySize = version == 1 ? 20 : 12;
				uint32 count = be32(p + 4);
				for (uint32 i = 0; i < count && e + entrySize <= p + n;
						i++, e += entrySize) {
					int64 mediaTime = version == 1 ? (int64)be64(e + 8)
						: (int64)(int32)be32(e + 4);
					if (mediaTime >= 0) {
						track.mediaTime = mediaTime;
						break;
					}
				}
			}
		} else if (trak.Type() == FOURCC('m', 'd', 'i', 'a')) {
			BoxIterator mdia(trak.Payload(), trak.PayloadSize());
			while (mdia.Next()) {
				const uint8* p = mdia.Payload();
				size_t n = mdia.PayloadSize();
				if (mdia.Type() == FOURCC('m', 'd', 'h', 'd')) {
					if (n >= 32 && p[0] == 1) {
						track.timescale = be32(p + 20);
						track.duration = be64(p + 24);
					} else if (n >= 20) {
						track.timescale = be32(p + 12);
						track.duration = be32(p + 16);
					}
				} else if (mdia.Type() == FOURCC('h', 'd', 'l', 'r')) {
					if (n >= 12)
						track.handler = be32(p + 8);
				} else if (mdia.Type() == FOURCC('m', 'i', 'n', 'f')) {
					BoxIterator minf(p, n);
					while (minf.Next()) {
						if (minf.Type() != FOURCC('s', 't', 'b', 'l'))
							continue;
						BoxIterator stbl(minf.Payload(), minf.PayloadSize());
						while (stbl.Next()) {
							table_ref ref = { stbl.Payload(),
								stbl.PayloadSize() };
							switch (stbl.Type()) {
								case FOURCC('s', 't', 's', 'd'):
								{
									// full box + count, then the first entry
									if (ref.size < 16)
										break;
									const uint8* entry = ref.data + 8;
									size_t entrySize = be32(entry);
									if (entrySize < 86 || entrySize
											> ref.size - 8) {
										break;
									}
									track.codec = be32(entry + 4);
									// VisualSampleEntry: width/height at
									// 8 + 24 into the entry
									track.width = be16(entry + 32);
									track.height = be16(entry + 34);
									BoxIterator children(entry + 86,
										entrySize - 86);
									while (children.Next()) {
										if (children.Type() == FOURCC('a',
												'v', 'c', 'C')) {
											track.avcC = children.Payload();
											track.avcCSize
												= children.PayloadSize();
										}
									}
									break;
								}
								case FOURCC('s', 't', 't', 's'):
									track.stts = ref;
									break;
								case FOURCC('c', 't', 't', 's'):
									track.ctts = ref;
									break;
								case FOURCC('s', 't', 's', 's'):
									track.stss = ref;
									break;
								case FOURCC('s', 't', 's', 'c'):
									track.stsc = ref;
									break;
								case FOURCC('s', 't', 's', 'z'):
									track.stsz = ref;
									break;
								case FOURCC('s', 't', 'z', '2'):
									track.stz2 = ref;
									break;
								case FOURCC('s', 't', 'c', 'o'):
									track.stco = ref;
									break;
								case FOURCC('c', 'o', '6', '4'):
									track.co64 = ref;
									break;
							}
						}
					}
				}
			}
		}
	}

	if (track.handler != FOURCC('v', 'i', 'd', 'e'))
		return B_NOT_SUPPORTED;
	if (track.codec != FOURCC('a', 'v', 'c', '1')
		&& track.codec != FOURCC('a', 'v', 'c', '3')) {
		wave511_log("reader: video track is not H.264");
		return B_NOT_SUPPORTED;
	}
	if (track.timescale == 0 || track.width == 0 || track.height == 0)
		return B_NOT_SUPPORTED;
	// avc1 must carry avcC; avc3 may carry SPS/PPS in band only
	if (track.avcC == NULL && track.codec == FOURCC('a', 'v', 'c', '1'))
		return B_NOT_SUPPORTED;

	status_t status = _BuildSamples(track);
	if (status != B_OK)
		return status;

	if (track.avcC != NULL) {
		fAvcC = (uint8*)malloc(track.avcCSize);
		if (fAvcC == NULL)
			return B_NO_MEMORY;
		memcpy(fAvcC, track.avcC, track.avcCSize);
		fAvcCSize = track.avcCSize;
	}
	fWidth = track.width;
	fHeight = track.height;
	fDuration = (bigtime_t)(track.duration * 1000000.0 / track.timescale);
	if (fDuration <= 0 && fSampleCount > 0)
		fDuration = fSamples[fSampleCount - 1].pts;
	fFoundTrack = true;
	return B_OK;
}


status_t
Mp4Reader::_BuildSamples(Track& track)
{
	// sample sizes
	uint32 count = 0;
	uint32 fixedSize = 0;
	uint32 fieldBits = 32;
	const uint8* sizes = NULL;
	if (track.stsz.data != NULL && track.stsz.size >= 12) {
		fixedSize = be32(track.stsz.data + 4);
		count = be32(track.stsz.data + 8);
		sizes = track.stsz.data + 12;
		if (fixedSize == 0 && (uint64)count * 4 > track.stsz.size - 12)
			return B_NOT_SUPPORTED;
	} else if (track.stz2.data != NULL && track.stz2.size >= 12) {
		fieldBits = track.stz2.data[7];
		count = be32(track.stz2.data + 8);
		sizes = track.stz2.data + 12;
		if (fieldBits != 4 && fieldBits != 8 && fieldBits != 16)
			return B_NOT_SUPPORTED;
		if (((uint64)count * fieldBits + 7) / 8 > track.stz2.size - 12)
			return B_NOT_SUPPORTED;
	} else
		return B_NOT_SUPPORTED;
	if (count == 0 || count > kMaxSamples)
		return B_NOT_SUPPORTED;

	// chunk offsets
	bool wide = track.co64.data != NULL;
	const table_ref& offsets = wide ? track.co64 : track.stco;
	if (offsets.data == NULL || offsets.size < 8)
		return B_NOT_SUPPORTED;
	uint32 chunkCount = be32(offsets.data + 4);
	if ((uint64)chunkCount * (wide ? 8 : 4) > offsets.size - 8)
		return B_NOT_SUPPORTED;

	if (track.stsc.data == NULL || track.stsc.size < 8)
		return B_NOT_SUPPORTED;
	uint32 stscCount = be32(track.stsc.data + 4);
	if ((uint64)stscCount * 12 > track.stsc.size - 8 || stscCount == 0)
		return B_NOT_SUPPORTED;

	fSamples = (Sample*)calloc(count, sizeof(Sample));
	if (fSamples == NULL)
		return B_NO_MEMORY;

	// sizes
	for (uint32 i = 0; i < count; i++) {
		uint32 size;
		if (fixedSize != 0)
			size = fixedSize;
		else if (fieldBits == 32)
			size = be32(sizes + i * 4);
		else if (fieldBits == 16)
			size = be16(sizes + i * 2);
		else if (fieldBits == 8)
			size = sizes[i];
		else
			size = (i & 1) ? (sizes[i / 2] & 0x0f) : (sizes[i / 2] >> 4);
		fSamples[i].size = size;
	}

	// offsets: walk stsc runs over the chunks
	uint32 sample = 0;
	const uint8* stsc = track.stsc.data + 8;
	for (uint32 e = 0; e < stscCount && sample < count; e++) {
		uint32 firstChunk = be32(stsc + e * 12);
		uint32 perChunk = be32(stsc + e * 12 + 4);
		uint32 lastChunk = e + 1 < stscCount
			? be32(stsc + (e + 1) * 12) - 1 : chunkCount;
		if (firstChunk == 0 || lastChunk > chunkCount)
			lastChunk = chunkCount;
		for (uint32 chunk = firstChunk; chunk <= lastChunk && sample < count;
				chunk++) {
			uint64 offset = wide ? be64(offsets.data + 8 + (chunk - 1) * 8)
				: be32(offsets.data + 8 + (chunk - 1) * 4);
			for (uint32 k = 0; k < perChunk && sample < count; k++) {
				fSamples[sample].offset = offset;
				offset += fSamples[sample].size;
				sample++;
			}
		}
	}
	if (sample < count) {
		// a broken table: keep what has offsets
		count = sample;
	}
	if (count == 0)
		return B_NOT_SUPPORTED;

	// decode times
	double scale = 1000000.0 / track.timescale;
	uint64 dts = 0;
	uint32 index = 0;
	if (track.stts.data != NULL && track.stts.size >= 8) {
		uint32 entries = be32(track.stts.data + 4);
		const uint8* p = track.stts.data + 8;
		for (uint32 e = 0; e < entries && index < count
				&& (size_t)(p - track.stts.data) + 8 <= track.stts.size;
				e++, p += 8) {
			uint32 n = be32(p);
			uint32 delta = be32(p + 4);
			for (uint32 k = 0; k < n && index < count; k++) {
				fSamples[index].dts = (bigtime_t)dts;	// ticks for now
				dts += delta;
				index++;
			}
		}
	}
	for (; index < count; index++)
		fSamples[index].dts = (bigtime_t)dts;

	// presentation times: dts + composition offset - first edit
	for (uint32 i = 0; i < count; i++)
		fSamples[i].pts = fSamples[i].dts;
	if (track.ctts.data != NULL && track.ctts.size >= 8) {
		uint32 entries = be32(track.ctts.data + 4);
		const uint8* p = track.ctts.data + 8;
		index = 0;
		for (uint32 e = 0; e < entries && index < count
				&& (size_t)(p - track.ctts.data) + 8 <= track.ctts.size;
				e++, p += 8) {
			uint32 n = be32(p);
			int32 offset = (int32)be32(p + 4);
			for (uint32 k = 0; k < n && index < count; k++)
				fSamples[index++].pts += offset;
		}
	}
	for (uint32 i = 0; i < count; i++) {
		fSamples[i].pts = (bigtime_t)((fSamples[i].pts - track.mediaTime)
			* scale);
		fSamples[i].dts = (bigtime_t)((fSamples[i].dts - track.mediaTime)
			* scale);
	}

	// sync samples (no stss: every sample is a key frame)
	if (track.stss.data != NULL && track.stss.size >= 8) {
		uint32 entries = be32(track.stss.data + 4);
		for (uint32 e = 0; e < entries && 8 + (size_t)e * 4 + 4
				<= track.stss.size; e++) {
			uint32 number = be32(track.stss.data + 8 + e * 4);
			if (number >= 1 && number <= count)
				fSamples[number - 1].key = 1;
		}
		fSamples[0].key = 1;
	} else {
		for (uint32 i = 0; i < count; i++)
			fSamples[i].key = 1;
	}

	fSampleCount = count;
	return B_OK;
}


void
Mp4Reader::GetFileFormatInfo(media_file_format* mff)
{
	memset(mff, 0, sizeof(*mff));
	mff->capabilities = media_file_format::B_READABLE
		| media_file_format::B_KNOWS_ENCODED_VIDEO
		| media_file_format::B_IMPERFECTLY_SEEKABLE;
	mff->family = B_QUICKTIME_FORMAT_FAMILY;
	mff->version = 100;
	strlcpy(mff->mime_type, "video/mp4", sizeof(mff->mime_type));
	strlcpy(mff->file_extension, "mp4", sizeof(mff->file_extension));
	strlcpy(mff->short_name, "MP4", sizeof(mff->short_name));
	strlcpy(mff->pretty_name, "MPEG-4 video (Beacon, video only)",
		sizeof(mff->pretty_name));
}


status_t
Mp4Reader::AllocateCookie(int32 streamNumber, void** cookie)
{
	if (streamNumber != 0)
		return B_BAD_INDEX;
	*cookie = this;
	return B_OK;
}


status_t
Mp4Reader::FreeCookie(void* cookie)
{
	return B_OK;
}


status_t
Mp4Reader::GetStreamInfo(void* cookie, int64* frameCount,
	bigtime_t* duration, media_format* format, const void** infoBuffer,
	size_t* infoSize)
{
	if (wave511_h264_format(format) != B_OK)
		return B_ERROR;

	format->user_data_type = B_CODEC_TYPE_INFO;
	// libavformat's codec_tag for 'avc1' (MKTAG, little endian), as the
	// ffmpeg reader passes it
	uint32 tag = 'a' | ('v' << 8) | ('c' << 16) | ('1' << 24);
	memcpy(format->user_data, &tag, 4);
	format->user_data[4] = 0;

	media_raw_video_format& output = format->u.encoded_video.output;
	output.field_rate = fDuration > 0
		? (float)(fSampleCount * 1000000.0 / fDuration) : 0;
	output.interlace = 1;
	output.first_active = 0;
	output.last_active = fHeight - 1;
	output.orientation = B_VIDEO_TOP_LEFT_RIGHT;
	output.pixel_width_aspect = 1;
	output.pixel_height_aspect = 1;
	// Preferred: B_RGB32, so MediaPlayer does not try B_YCbCr422 bitmaps
	// first (they fail on boards without overlay).
	output.display.format = B_RGB32;
	output.display.line_width = fWidth;
	output.display.line_count = fHeight;
	output.display.bytes_per_row = 0;
	output.display.pixel_offset = 0;
	output.display.line_offset = 0;
	output.display.flags = 0;

	*frameCount = fSampleCount;
	*duration = fDuration;
	*infoBuffer = fAvcC;
	*infoSize = fAvcCSize;
	return B_OK;
}


int64
Mp4Reader::_FindKey(uint32 flags, int64 frame, bigtime_t time) const
{
	int64 target;
	if ((flags & B_MEDIA_SEEK_TO_FRAME) != 0)
		target = frame;
	else {
		// last sample whose decode time is <= time (samples are in decode
		// order, so dts is monotonic)
		int64 low = 0;
		int64 high = fSampleCount - 1;
		target = 0;
		while (low <= high) {
			int64 mid = (low + high) / 2;
			if (fSamples[mid].dts <= time) {
				target = mid;
				low = mid + 1;
			} else
				high = mid - 1;
		}
	}
	if (target < 0)
		target = 0;
	if (target >= fSampleCount)
		target = fSampleCount - 1;

	if ((flags & B_MEDIA_SEEK_CLOSEST_FORWARD) != 0) {
		for (int64 i = target; i < fSampleCount; i++) {
			if (fSamples[i].key)
				return i;
		}
	}
	for (int64 i = target; i >= 0; i--) {
		if (fSamples[i].key)
			return i;
	}
	return 0;
}


status_t
Mp4Reader::FindKeyFrame(void* cookie, uint32 flags, int64* frame,
	bigtime_t* time)
{
	if (fSampleCount == 0)
		return B_ERROR;
	int64 key = _FindKey(flags, *frame, *time);
	*frame = key;
	*time = fSamples[key].pts;
	return B_OK;
}


status_t
Mp4Reader::Seek(void* cookie, uint32 flags, int64* frame, bigtime_t* time)
{
	status_t status = FindKeyFrame(cookie, flags, frame, time);
	if (status != B_OK)
		return status;
	fPosition = *frame;
	wave511_log("reader: seek to sample %" B_PRId64 " (%" B_PRId64 " us)",
		*frame, *time);
	return B_OK;
}


status_t
Mp4Reader::GetNextChunk(void* cookie, const void** chunkBuffer,
	size_t* chunkSize, media_header* mediaHeader)
{
	if (fPosition >= fSampleCount)
		return B_LAST_BUFFER_ERROR;

	const Sample& sample = fSamples[fPosition];
	if (sample.size == 0 || sample.size > kMaxSampleSize)
		return B_BAD_DATA;
	if (sample.size > fChunkCapacity) {
		size_t capacity = sample.size + 64 * 1024;
		uint8* chunk = (uint8*)realloc(fChunk, capacity);
		if (chunk == NULL)
			return B_NO_MEMORY;
		fChunk = chunk;
		fChunkCapacity = capacity;
	}
	if (fIO->ReadAt(sample.offset, fChunk, sample.size)
			!= (ssize_t)sample.size) {
		return B_LAST_BUFFER_ERROR;
	}

	memset(mediaHeader, 0, sizeof(*mediaHeader));
	mediaHeader->type = B_MEDIA_ENCODED_VIDEO;
	mediaHeader->start_time = sample.pts;
	mediaHeader->file_pos = sample.offset;
	mediaHeader->orig_size = sample.size;
	mediaHeader->size_used = sample.size;
	mediaHeader->u.encoded_video.field_flags
		= sample.key ? B_MEDIA_KEY_FRAME : 0;
	mediaHeader->u.encoded_video.field_sequence = (uint32)fPosition;
	mediaHeader->u.encoded_video.first_active_line = 0;
	mediaHeader->u.encoded_video.line_count = fHeight;

	*chunkBuffer = fChunk;
	*chunkSize = sample.size;
	fPosition++;
	return B_OK;
}
