/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * H.264 decoder on the Wave511 through the streaming ioctls of
 * /dev/video/wave511/<n> (wave511_ioctl.h, versions 6 and 7; see
 * docs/beacon/WAVE511-DECODE.md "API"). Written from Haiku's Decoder
 * interface (headers/private/media/DecoderPlugin.h) and the Beacon driver
 * contract; the call sequence follows Beacon's own ffmpeg wrapper
 * (local-build/ffmpeg-wave511_v3/libavcodec/wave511dec.c, same authors).
 *
 * Output: MediaPlayer cannot draw Y'CbCr bitmaps (bitmaps_support_space()
 * gives no B_VIEWS_SUPPORT_DRAW_BITMAP for them) and the board has no
 * overlay, so it ends up asking for B_RGB32. B_YCbCr422 is given when asked
 * for (overlay hardware). The driver copies each picture straight into
 * this decoder's I420 planes (WAVE511_STREAM_GET_FRAME_PLANES); the colour
 * conversion then writes the caller's buffer, in row bands over threads.
 *
 * Fallback: Haiku gives a format to one decoder only. When the hardware
 * cannot be used (busy, too large, unsupported profile, a hardware error
 * mid-stream) this decoder loads the ffmpeg add-on's decoder, if installed,
 * replays the chunks since the last key frame into it and drops pictures
 * already shown.
 */


#include "Wave511Decoder.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <Architecture.h>
#include <FindDirectory.h>
#include <MediaDefs.h>
#include <MediaFormats.h>

#include "Wave511Plugin.h"
#include "wave511_ioctl.h"


static const uint32 kMaxWidth = 1920;
static const uint32 kMaxHeight = 1920;
// Driver default. Each extra picture is one more frame buffer (~7 MiB at
// 1080p) of physically contiguous memory below 4 GiB.
static const uint32 kQueueFrames = 2;
static const uint32 kRingKiB = 1024;
static const int32 kFifoLimit = 40;			// driver PTS FIFO holds 64
static const uint32 kWaitUs = 20000;
static const bigtime_t kStallTimeout = 3000000;
static const bigtime_t kBusyRetryTime = 1500000;
static const int32 kReplayMaxChunks = 600;
static const size_t kReplayMaxBytes = 32 * 1024 * 1024;


static inline bool
has_start_code4(const uint8* data, size_t size)
{
	return size >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 0
		&& data[3] == 1;
}


static inline bool
has_start_code(const uint8* data, size_t size)
{
	return has_start_code4(data, size)
		|| (size >= 3 && data[0] == 0 && data[1] == 0 && data[2] == 1);
}


// #pragma mark - SoftwareFallback


class SoftwareFallback : public ChunkProvider {
public:
	SoftwareFallback(Wave511Decoder* owner)
		:
		fOwner(owner),
		fImage(-1),
		fPlugin(NULL),
		fDecoder(NULL)
	{
	}

	virtual ~SoftwareFallback()
	{
		delete fDecoder;
		delete fPlugin;
		if (fImage >= 0)
			unload_add_on(fImage);
	}

	status_t Init(const media_format& encodedFormat, const void* info,
		size_t infoSize)
	{
		char** paths = NULL;
		size_t count = 0;
		if (find_paths_etc(get_architecture(), B_FIND_PATH_ADD_ONS_DIRECTORY,
				"media/plugins/ffmpeg", B_FIND_PATH_EXISTING_ONLY, &paths,
				&count) != B_OK || count == 0) {
			return B_ENTRY_NOT_FOUND;
		}
		fImage = load_add_on(paths[0]);
		wave511_log("software fallback: %s (%s)", paths[0],
			fImage >= 0 ? "loaded" : strerror(fImage));
		free(paths);
		if (fImage < 0)
			return fImage;

		MediaPlugin* (*instantiate)();
		if (get_image_symbol(fImage, "instantiate_plugin", B_SYMBOL_TYPE_TEXT,
				(void**)&instantiate) != B_OK) {
			return B_BAD_TYPE;
		}
		fPlugin = instantiate();
		DecoderPlugin* decoderPlugin = dynamic_cast<DecoderPlugin*>(fPlugin);
		if (decoderPlugin == NULL)
			return B_BAD_TYPE;

		// Not calling its GetSupportedFormats(): that would MakeFormatFor()
		// every codec again and add duplicate encodings. Its Setup() maps
		// our format back to 'ffmp'/codec with BMediaFormats::GetCodeFor().

		fDecoder = decoderPlugin->NewDecoder(0);
		if (fDecoder == NULL)
			return B_NO_MEMORY;
		fDecoder->SetChunkProvider(this);

		media_format format = encodedFormat;
		return fDecoder->Setup(&format, info, infoSize);
	}

	Decoder* Get() const
	{
		return fDecoder;
	}

	virtual status_t GetNextChunk(const void** buffer, size_t* size,
		media_header* header)
	{
		return fOwner->SoftwareChunk(buffer, size, header);
	}

private:
	Wave511Decoder*	fOwner;
	image_id		fImage;
	MediaPlugin*	fPlugin;
	Decoder*		fDecoder;
};


// #pragma mark - Wave511Decoder


Wave511Decoder::Wave511Decoder()
	:
	fInfo(NULL),
	fInfoSize(0),
	fNalLengthSize(0),
	fHeaders(NULL),
	fHeadersSize(0),
	fProfile(0),
	fWidth(0),
	fHeight(0),
	fNegotiated(false),
	fOutSpace(B_RGB32),
	fOutBytesPerRow(0),
	fMatrix(YUV_MATRIX_BT601),
	fConverter(NULL),
	fDevice(-1),
	fApi(0),
	fHardwareTried(false),
	fNeedHeaders(true),
	fEosFed(false),
	fHardwareEnd(false),
	fFifoUsed(0),
	fStallStart(0),
	fUnit(NULL),
	fUnitCapacity(0),
	fUnitSize(0),
	fUnitOffset(0),
	fUnitPending(false),
	fUnitHasPts(false),
	fUnitEos(false),
	fUnitPts(0),
	fScratch(NULL),
	fScratchSize(0),
	fScratchWidth(0),
	fScratchHeight(0),
	fFrame(0),
	fLastPts(0),
	fLastShownPts(0),
	fShownAny(false),
	fFramesOut(0),
	fSoftware(NULL),
	fSoftwareActive(false),
	fReplay(NULL),
	fReplayCount(0),
	fReplayRead(0),
	fReplayBytes(0),
	fReplayOverflow(false),
	fSkipShown(false)
{
	fInputFormat.Clear();
	fOutputFormat.Clear();
}


Wave511Decoder::~Wave511Decoder()
{
	_CloseHardware();
	delete fSoftware;
	_ReplayClear();
	free(fReplay);
	delete fConverter;
	free(fInfo);
	free(fHeaders);
	free(fUnit);
	free(fScratch);
}


void
Wave511Decoder::GetCodecInfo(media_codec_info* info)
{
	strlcpy(info->short_name, "wave511", sizeof(info->short_name));
	strlcpy(info->pretty_name, "H.264 (Wave511 hardware decoder, Beacon)",
		sizeof(info->pretty_name));
}


status_t
Wave511Decoder::_ParseExtradata(const uint8* data, size_t size)
{
	free(fHeaders);
	fHeaders = NULL;
	fHeadersSize = 0;
	fNalLengthSize = 0;
	fProfile = 0;

	if (size == 0)
		return B_OK;	// Annex-B chunks with SPS/PPS in band

	if (data[0] == 1) {
		// avcC (ISO/IEC 14496-15 AVCDecoderConfigurationRecord)
		if (size < 7)
			return B_BAD_DATA;
		fProfile = data[1];
		fNalLengthSize = (data[4] & 3) + 1;
		if (fNalLengthSize == 3)
			return B_NOT_SUPPORTED;	// not allowed by the spec

		// Annex-B size: every SPS/PPS gets a 4-byte start code
		size_t total = 0;
		size_t pos = 5;
		for (int list = 0; list < 2; list++) {
			if (pos >= size)
				return B_BAD_DATA;
			uint32 count = list == 0 ? (data[pos] & 0x1f) : data[pos];
			pos++;
			for (uint32 i = 0; i < count; i++) {
				if (pos + 2 > size)
					return B_BAD_DATA;
				size_t length = ((size_t)data[pos] << 8) | data[pos + 1];
				pos += 2;
				if (pos + length > size)
					return B_BAD_DATA;
				total += 4 + length;
				pos += length;
			}
		}
		fHeaders = (uint8*)malloc(total > 0 ? total : 1);
		if (fHeaders == NULL)
			return B_NO_MEMORY;
		pos = 5;
		for (int list = 0; list < 2; list++) {
			uint32 count = list == 0 ? (data[pos] & 0x1f) : data[pos];
			pos++;
			for (uint32 i = 0; i < count; i++) {
				size_t length = ((size_t)data[pos] << 8) | data[pos + 1];
				pos += 2;
				static const uint8 kStart[4] = { 0, 0, 0, 1 };
				memcpy(fHeaders + fHeadersSize, kStart, 4);
				memcpy(fHeaders + fHeadersSize + 4, data + pos, length);
				fHeadersSize += 4 + length;
				pos += length;
			}
		}
		return B_OK;
	}

	if (has_start_code(data, size)) {
		// Annex-B extradata (e.g. MPEG-TS or raw .h264 through ffmpeg)
		fHeaders = (uint8*)malloc(size);
		if (fHeaders == NULL)
			return B_NO_MEMORY;
		memcpy(fHeaders, data, size);
		fHeadersSize = size;
		for (size_t i = 0; i + 4 < size; i++) {
			if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1
				&& (data[i + 3] & 0x1f) == 7) {
				fProfile = data[i + 4];
				break;
			}
		}
		return B_OK;
	}

	return B_NOT_SUPPORTED;
}


status_t
Wave511Decoder::Setup(media_format* ioEncodedFormat, const void* infoBuffer,
	size_t infoSize)
{
	if (ioEncodedFormat->type != B_MEDIA_ENCODED_VIDEO)
		return B_MEDIA_BAD_FORMAT;

	fInputFormat = *ioEncodedFormat;
	free(fInfo);
	fInfo = NULL;
	fInfoSize = 0;
	if (infoSize > 0 && infoBuffer != NULL) {
		fInfo = (uint8*)malloc(infoSize);
		if (fInfo == NULL)
			return B_NO_MEMORY;
		memcpy(fInfo, infoBuffer, infoSize);
		fInfoSize = infoSize;
	}

	fWidth = fInputFormat.u.encoded_video.output.display.line_width;
	fHeight = fInputFormat.u.encoded_video.output.display.line_count;
	fMatrix = fHeight >= 720 ? YUV_MATRIX_BT709 : YUV_MATRIX_BT601;

	status_t status = _ParseExtradata(fInfo, fInfoSize);
	wave511_log("setup: %" B_PRIu32 "x%" B_PRIu32 ", extradata %zu bytes, "
		"NAL length %d, profile %" B_PRIu32 ", status %s", fWidth, fHeight,
		fInfoSize, fNalLengthSize, fProfile, strerror(status));

	// Wave511 here: 8-bit 4:2:0 up to High (profile_idc 100), at most
	// 1920 x 1920 (driver limit). Anything else goes to software at once.
	const char* reason = NULL;
	if (status != B_OK)
		reason = "extradata not understood";
	else if (!wave511_hardware_present())
		reason = "no usable /dev/video/wave511 node";
	else if (fWidth == 0 || fHeight == 0)
		reason = "unknown picture size";
	else if (fWidth > kMaxWidth || fHeight > kMaxHeight)
		reason = "picture larger than 1920x1920";
	else if (fProfile > 100)
		reason = "profile above High (10-bit or 4:2:2/4:4:4)";

	if (reason != NULL)
		return _FailOver(reason);

	fConverter = new(std::nothrow) YuvConverter();
	if (fConverter == NULL)
		return B_NO_MEMORY;
	return B_OK;
}


status_t
Wave511Decoder::NegotiateOutputFormat(media_format* ioFormat)
{
	if (fSoftwareActive) {
		status_t status = fSoftware->Get()->NegotiateOutputFormat(ioFormat);
		if (status == B_OK) {
			fOutputFormat = *ioFormat;
			fNegotiated = true;
		}
		return status;
	}

	// B_RGB32 always: MediaPlayer asks for B_YCbCr422 first, and on the
	// board VideoConsumer then fails to create B_YCbCr422 bitmaps ("ERROR
	// CREATING VIDEO RING BUFFER ... Out of memory", 2026-12-04) before it
	// falls back. BEACON_WAVE511_YUV422=1 gives B_YCbCr422 when asked (for
	// overlay hardware).
	color_space requested = ioFormat->u.raw_video.display.format;
	const char* yuvEnv = getenv("BEACON_WAVE511_YUV422");
	bool allowYuv = yuvEnv != NULL && strcmp(yuvEnv, "1") == 0;
	fOutSpace = allowYuv && requested == B_YCbCr422 ? B_YCbCr422 : B_RGB32;
	uint32 minBytesPerRow = fOutSpace == B_YCbCr422
		? ((fWidth * 2 + 3) / 4) * 4 : fWidth * 4;
	uint32 bytesPerRow = ioFormat->u.raw_video.display.bytes_per_row;
	if (bytesPerRow < minBytesPerRow || bytesPerRow > minBytesPerRow * 2)
		bytesPerRow = minBytesPerRow;
	fOutBytesPerRow = bytesPerRow;

	const media_raw_video_format& in = fInputFormat.u.encoded_video.output;
	ioFormat->type = B_MEDIA_RAW_VIDEO;
	ioFormat->require_flags = 0;
	ioFormat->deny_flags = B_MEDIA_MAUI_UNDEFINED_FLAGS;
	ioFormat->u.raw_video = in;
	ioFormat->u.raw_video.interlace = 1;
	ioFormat->u.raw_video.first_active = 0;
	ioFormat->u.raw_video.last_active = fHeight - 1;
	ioFormat->u.raw_video.orientation = B_VIDEO_TOP_LEFT_RIGHT;
	if (in.pixel_width_aspect == 0 || in.pixel_height_aspect == 0) {
		ioFormat->u.raw_video.pixel_width_aspect = 1;
		ioFormat->u.raw_video.pixel_height_aspect = 1;
	}
	if (in.field_rate <= 0 || in.field_rate > 240)
		ioFormat->u.raw_video.field_rate = 0;
	ioFormat->u.raw_video.display.format = fOutSpace;
	ioFormat->u.raw_video.display.line_width = fWidth;
	ioFormat->u.raw_video.display.line_count = fHeight;
	ioFormat->u.raw_video.display.bytes_per_row = fOutBytesPerRow;
	ioFormat->u.raw_video.display.pixel_offset = 0;
	ioFormat->u.raw_video.display.line_offset = 0;
	ioFormat->u.raw_video.display.flags = 0;

	fOutputFormat = *ioFormat;
	fNegotiated = true;
	wave511_log("negotiated %s, %" B_PRIu32 " bytes per row (asked 0x%x)",
		fOutSpace == B_RGB32 ? "B_RGB32" : "B_YCbCr422", fOutBytesPerRow,
		requested);
	return B_OK;
}


status_t
Wave511Decoder::SeekedTo(int64 frame, bigtime_t time)
{
	fFrame = frame;
	fLastPts = time;
	_ReplayClear();
	fSkipShown = false;

	if (fSoftwareActive)
		return fSoftware->Get()->SeekedTo(frame, time);

	if (fDevice >= 0 && _Ioctl(WAVE511_STREAM_FLUSH, NULL, 0) != B_OK) {
		// reopen (with SPS/PPS) on the next Decode()
		wave511_log("seek: FLUSH refused, reopening");
		_CloseHardware();
		fHardwareTried = false;
	}
	fUnitPending = false;
	fUnitEos = false;
	fEosFed = false;
	fHardwareEnd = false;
	fFifoUsed = 0;
	fNeedHeaders = true;
	fStallStart = system_time();
	return B_OK;
}


status_t
Wave511Decoder::Decode(void* buffer, int64* frameCount,
	media_header* mediaHeader, media_decode_info* info)
{
	if (!fNegotiated)
		return B_NO_INIT;

	if (!fSoftwareActive) {
		status_t status = _DecodeHardware(buffer, mediaHeader);
		if (status == B_OK) {
			*frameCount = 1;
			return B_OK;
		}
		if (status == B_LAST_BUFFER_ERROR)
			return status;
		if (_FailOver(strerror(status)) != B_OK)
			return status;
	}
	return _DecodeSoftware(buffer, frameCount, mediaHeader, info);
}


// #pragma mark - hardware


status_t
Wave511Decoder::_Ioctl(uint32 op, void* buffer, size_t size)
{
	// Haiku: -1 and errno = the driver's status_t
	if (ioctl(fDevice, op, buffer, size) < 0)
		return errno != 0 ? errno : B_ERROR;
	return B_OK;
}


status_t
Wave511Decoder::_OpenHardware()
{
	fHardwareTried = true;
	bigtime_t deadline = system_time() + kBusyRetryTime;

	while (true) {
		bool sawBusy = false;
		DIR* dir = opendir(WAVE511_DEVICE_DIR);
		if (dir == NULL)
			return B_ENTRY_NOT_FOUND;
		struct dirent* entry;
		while (fDevice < 0 && (entry = readdir(dir)) != NULL) {
			if (entry->d_name[0] == '.')
				continue;
			char path[B_PATH_NAME_LENGTH];
			snprintf(path, sizeof(path), WAVE511_DEVICE_DIR "/%s",
				entry->d_name);

			// one descriptor at a time: B_BUSY while another decoder
			// (maybe our own previous file, still closing) holds it
			fDevice = open(path, O_RDWR | O_CLOEXEC);
			if (fDevice < 0) {
				if (errno == B_BUSY)
					sawBusy = true;
				continue;
			}

			wave511_info info;
			memset(&info, 0, sizeof(info));
			fApi = 0;
			if (_Ioctl(WAVE511_GET_INFO, &info, sizeof(info)) == B_OK) {
				if (info.version == 6)
					fApi = 6;
				else if (info.version >= 7
					&& info.min_version <= WAVE511_IOCTL_VERSION) {
					fApi = (info.features & WAVE511_FEATURE_FRAME_PLANES)
						? 7 : 6;
					if (fApi == 6 && info.min_version > 6)
						fApi = 0;
				}
			}

			status_t status = fApi != 0 ? B_OK : B_NOT_SUPPORTED;
			if (status == B_OK)
				status = _Ioctl(WAVE511_LOAD_FIRMWARE, NULL, 0);
			if (status == B_OK) {
				wave511_stream_open op;
				memset(&op, 0, sizeof(op));
				op.version = fApi;
				op.codec = WAVE511_CODEC_H264;
				op.max_width = 0;
				op.max_height = 0;
				op.queue_frames = kQueueFrames;
				op.ring_kib = kRingKiB;
				status = _Ioctl(WAVE511_STREAM_OPEN, &op, sizeof(op));
			}
			if (status != B_OK) {
				wave511_log("%s: not usable (%s)", path, strerror(status));
				if (status == B_BUSY)
					sawBusy = true;
				close(fDevice);
				fDevice = -1;
				continue;
			}
			wave511_log("%s: stream open, ioctl v%d, product 0x%" B_PRIx32,
				path, fApi, info.product_code);
		}
		closedir(dir);

		if (fDevice >= 0)
			break;
		if (!sawBusy || system_time() >= deadline)
			return sawBusy ? B_BUSY : B_ENTRY_NOT_FOUND;
		snooze(50000);
	}

	fNeedHeaders = true;
	fEosFed = false;
	fHardwareEnd = false;
	fFifoUsed = 0;
	fUnitPending = false;
	fUnitEos = false;
	fStallStart = system_time();
	return B_OK;
}


void
Wave511Decoder::_CloseHardware()
{
	if (fDevice < 0)
		return;

	wave511_stream_info info;
	memset(&info, 0, sizeof(info));
	if (_Ioctl(WAVE511_STREAM_INFO, &info, sizeof(info)) == B_OK) {
		wave511_log("close: %" B_PRIu32 "x%" B_PRIu32 ", %" B_PRIu32
			" decoded, %" B_PRIu32 " fetched, %" B_PRIu32 " dropped, %"
			B_PRIu32 " errors, VPU %" B_PRId64 " us, copy %" B_PRId64
			" us, last error %" B_PRId32, info.display_width,
			info.display_height, info.frames_decoded, info.frames_fetched,
			info.frames_dropped, info.frame_errors, info.decode_usecs,
			info.copy_usecs, info.last_error);
	}
	// the driver tears the instance down in its free hook
	close(fDevice);
	fDevice = -1;
}


// Fetches the next chunk and turns it into one Annex-B access unit in
// fUnit (SPS/PPS first after an open or a seek). A chunk error is the end
// of the stream.
status_t
Wave511Decoder::_NextAccessUnit()
{
	const uint8* chunk;
	size_t size;
	media_header header;
	status_t status = GetNextChunk((const void**)&chunk, &size, &header);
	if (status != B_OK || size == 0) {
		if (status != B_OK && status != B_LAST_BUFFER_ERROR)
			wave511_log("chunk error %s: treated as end", strerror(status));
		fUnitSize = 0;
		fUnitOffset = 0;
		fUnitHasPts = false;
		fUnitEos = true;
		fUnitPending = true;
		return B_OK;
	}

	_ReplayAdd(chunk, size, header);

	// worst case: headers + every NAL gets a 4-byte start code for at most
	// a 1-byte length field
	size_t needed = (fNeedHeaders ? fHeadersSize : 0) + size * 4 + 16;
	if (needed > fUnitCapacity) {
		uint8* unit = (uint8*)realloc(fUnit, needed);
		if (unit == NULL)
			return B_NO_MEMORY;
		fUnit = unit;
		fUnitCapacity = needed;
	}

	size_t out = 0;
	if (fNeedHeaders && fHeadersSize > 0) {
		memcpy(fUnit, fHeaders, fHeadersSize);
		out = fHeadersSize;
	}

	bool annexB = fNalLengthSize == 0 ? has_start_code(chunk, size)
		: has_start_code4(chunk, size);
	if (annexB) {
		memcpy(fUnit + out, chunk, size);
		out += size;
	} else {
		int lengthSize = fNalLengthSize != 0 ? fNalLengthSize : 4;
		size_t pos = 0;
		while (pos + lengthSize <= size) {
			size_t length = 0;
			for (int i = 0; i < lengthSize; i++)
				length = (length << 8) | chunk[pos + i];
			pos += lengthSize;
			if (length == 0)
				continue;
			if (length > size - pos) {
				wave511_log("bad NAL length %zu at %zu of %zu", length, pos,
					size);
				break;
			}
			fUnit[out++] = 0;
			fUnit[out++] = 0;
			fUnit[out++] = 0;
			fUnit[out++] = 1;
			memcpy(fUnit + out, chunk + pos, length);
			out += length;
			pos += length;
		}
	}

	fNeedHeaders = false;
	fUnitSize = out;
	fUnitOffset = 0;
	fUnitHasPts = true;
	fUnitPts = header.start_time;
	fUnitEos = false;
	fUnitPending = out > 0;
	return B_OK;
}


status_t
Wave511Decoder::_EnsureScratch(uint32 width, uint32 height)
{
	if (width == 0 || height == 0 || width > kMaxWidth
		|| height > kMaxHeight) {
		return B_BAD_VALUE;
	}
	if (fScratch != NULL && width <= fScratchWidth
		&& height <= fScratchHeight) {
		return B_OK;
	}
	uint32 strideY = (width + 63) & ~63u;
	uint32 strideC = ((width + 1) / 2 + 63) & ~63u;
	size_t size = (size_t)strideY * height
		+ 2 * (size_t)strideC * ((height + 1) / 2);
	void* scratch = NULL;
	if (posix_memalign(&scratch, 64, size) != 0)
		return B_NO_MEMORY;
	free(fScratch);
	fScratch = (uint8*)scratch;
	fScratchSize = size;
	fScratchWidth = width;
	fScratchHeight = height;
	return B_OK;
}


status_t
Wave511Decoder::_TakeFrame(void* buffer, media_header* header, bool* _got)
{
	*_got = false;
	if (fScratch == NULL) {
		status_t status = _EnsureScratch(fWidth, fHeight);
		if (status != B_OK)
			return status;
	}

	yuv_planes planes;
	uint32 outFlags = 0;
	int64 pts = 0;

	for (int attempt = 0; attempt < 2; attempt++) {
		status_t status;
		uint32 width = 0;
		uint32 height = 0;
		if (fApi >= 7) {
			// padded strides, the driver's copy goes straight into them
			uint32 strideY = (fScratchWidth + 63) & ~63u;
			uint32 strideC = ((fScratchWidth + 1) / 2 + 63) & ~63u;
			wave511_stream_frame_planes frame;
			memset(&frame, 0, sizeof(frame));
			frame.version = 7;
			frame.format = WAVE511_FMT_I420;
			frame.max_width = fScratchWidth;
			frame.max_height = fScratchHeight;
			frame.plane[0] = fScratch;
			frame.plane[1] = fScratch + (size_t)strideY * fScratchHeight;
			frame.plane[2] = (uint8*)frame.plane[1]
				+ (size_t)strideC * ((fScratchHeight + 1) / 2);
			frame.stride[0] = strideY;
			frame.stride[1] = strideC;
			frame.stride[2] = strideC;
			status = _Ioctl(WAVE511_STREAM_GET_FRAME_PLANES, &frame,
				sizeof(frame));
			width = frame.width;
			height = frame.height;
			if (status == B_OK) {
				for (int i = 0; i < 3; i++) {
					planes.plane[i] = (const uint8*)frame.plane[i];
					planes.stride[i] = frame.stride[i];
				}
				outFlags = frame.out_flags;
				pts = frame.pts;
			}
		} else {
			// version 6: tightly packed I420
			wave511_stream_frame frame;
			memset(&frame, 0, sizeof(frame));
			frame.format = WAVE511_FMT_I420;
			frame.size = fScratchSize;
			frame.buffer = fScratch;
			status = _Ioctl(WAVE511_STREAM_GET_FRAME, &frame, sizeof(frame));
			width = frame.width;
			height = frame.height;
			if (status == B_OK) {
				uint32 chromaWidth = (width + 1) / 2;
				planes.plane[0] = fScratch;
				planes.stride[0] = width;
				planes.plane[1] = fScratch + (size_t)width * height;
				planes.stride[1] = chromaWidth;
				planes.plane[2] = planes.plane[1]
					+ (size_t)chromaWidth * ((height + 1) / 2);
				planes.stride[2] = chromaWidth;
				outFlags = frame.out_flags;
				pts = frame.pts;
			}
		}

		if (status == B_WOULD_BLOCK)
			return B_OK;
		if (status == B_BUFFER_OVERFLOW && attempt == 0) {
			// the stream is larger than the container said
			wave511_log("picture %" B_PRIu32 "x%" B_PRIu32 " larger than "
				"scratch, growing", width, height);
			status = _EnsureScratch(width > fScratchWidth ? width
					: fScratchWidth,
				height > fScratchHeight ? height : fScratchHeight);
			if (status != B_OK)
				return status;
			continue;
		}
		if (status != B_OK)
			return status;

		planes.width = width;
		planes.height = height;
		break;
	}

	if ((outFlags & WAVE511_FRAME_ERROR) != 0)
		wave511_log("frame %" B_PRId64 ": decoder reported an error "
			"(concealed)", fFrame);

	float rate = fOutputFormat.u.raw_video.field_rate;
	bigtime_t frameTime = rate > 0 ? (bigtime_t)(1000000.0 / rate) : 33333;
	if ((outFlags & WAVE511_FRAME_HAS_PTS) == 0)
		pts = fFramesOut > 0 ? fLastPts + frameTime : fLastPts;

	fConverter->Convert(planes, fOutSpace, fMatrix, buffer, fOutBytesPerRow,
		fWidth, fHeight);

	memset(header, 0, sizeof(*header));
	header->type = B_MEDIA_RAW_VIDEO;
	header->start_time = pts;
	header->size_used = fOutBytesPerRow * fHeight;
	header->u.raw_video.display_line_width = fWidth;
	header->u.raw_video.display_line_count = fHeight;
	header->u.raw_video.bytes_per_row = fOutBytesPerRow;
	header->u.raw_video.pixel_width_aspect
		= fOutputFormat.u.raw_video.pixel_width_aspect;
	header->u.raw_video.pixel_height_aspect
		= fOutputFormat.u.raw_video.pixel_height_aspect;
	header->u.raw_video.field_gamma = 1.0;
	header->u.raw_video.field_sequence = (uint32)fFrame;
	header->u.raw_video.field_number = 0;
	header->u.raw_video.pulldown_number = 0;
	header->u.raw_video.first_active_line = 1;
	header->u.raw_video.line_count = fHeight;

	fFrame++;
	fFramesOut++;
	fLastPts = pts;
	fLastShownPts = pts;
	fShownAny = true;
	*_got = true;
	return B_OK;
}


status_t
Wave511Decoder::_DecodeHardware(void* buffer, media_header* header)
{
	if (fDevice < 0) {
		if (fHardwareTried && fFramesOut > 0)
			return B_ERROR;	// lost mid-stream
		status_t status = _OpenHardware();
		if (status != B_OK)
			return status;
	}

	fStallStart = system_time();
	while (true) {
		bool got;
		status_t status = _TakeFrame(buffer, header, &got);
		if (status != B_OK)
			return status;
		if (got)
			return B_OK;
		if (fHardwareEnd)
			return B_LAST_BUFFER_ERROR;

		bool progress = false;
		bool vpuWantsData = false;

		if (!fUnitPending && !fEosFed && fFifoUsed < kFifoLimit) {
			status = _NextAccessUnit();
			if (status != B_OK)
				return status;
		}

		if (fUnitPending) {
			wave511_stream_feed feed;
			memset(&feed, 0, sizeof(feed));
			feed.data = fUnit + fUnitOffset;
			feed.size = fUnitSize - fUnitOffset;
			feed.flags = (fUnitHasPts ? WAVE511_FEED_PTS : 0)
				| (fUnitEos ? WAVE511_FEED_EOS : 0);
			feed.pts = fUnitPts;
			status = _Ioctl(WAVE511_STREAM_FEED, &feed, sizeof(feed));
			if (status != B_OK)
				return status;
			fUnitOffset += feed.accepted;
			if (feed.accepted > 0)
				progress = true;
			if (fUnitOffset >= fUnitSize) {
				fUnitPending = false;
				progress = true;
				if (fUnitHasPts)
					fFifoUsed++;
				if (fUnitEos)
					fEosFed = true;
			}
		}

		wave511_stream_decode decode;
		memset(&decode, 0, sizeof(decode));
		// look once after feeding (the VPU decodes while we fetch the
		// next unit); wait when nothing could be fed
		decode.timeout_us = progress ? 0 : kWaitUs;
		decode.max_pictures = 0;
		status = _Ioctl(WAVE511_STREAM_DECODE, &decode, sizeof(decode));
		if (status != B_OK)
			return status;

		fFifoUsed -= decode.pictures;
		if (fFifoUsed < 0)
			fFifoUsed = 0;
		if (decode.pictures > 0 || decode.frames_ready > 0)
			progress = true;
		if ((decode.status_flags & WAVE511_SF_END) != 0)
			fHardwareEnd = true;
		if ((decode.status_flags & WAVE511_SF_SEQ_CHANGED) != 0) {
			// a new size/profile mid-stream: hand over to software (it
			// replays from the last key frame, which carries the new SPS)
			if (decode.frames_ready == 0)
				return B_MEDIA_BAD_FORMAT;
		}
		vpuWantsData = (decode.status_flags & WAVE511_SF_NEED_DATA) != 0;

		// The PTS budget only guards the driver's FIFO; never let it
		// starve a VPU that asks for data.
		if (vpuWantsData && !fUnitPending && !fEosFed
			&& fFifoUsed >= kFifoLimit) {
			status = _NextAccessUnit();
			if (status != B_OK)
				return status;
			progress = true;
		}

		bigtime_t now = system_time();
		if (progress)
			fStallStart = now;
		else if (now - fStallStart > kStallTimeout) {
			wave511_log("no progress for %" B_PRId64 " us: giving up",
				now - fStallStart);
			return B_TIMED_OUT;
		}
	}
}


// #pragma mark - software fallback


void
Wave511Decoder::_ReplayAdd(const void* data, size_t size,
	const media_header& header)
{
	if ((header.u.encoded_video.field_flags & B_MEDIA_KEY_FRAME) != 0) {
		_ReplayClear();
		fReplayOverflow = false;
	}
	if (fReplayOverflow)
		return;
	if (fReplay == NULL) {
		fReplay = (ReplayChunk*)calloc(kReplayMaxChunks, sizeof(ReplayChunk));
		if (fReplay == NULL) {
			fReplayOverflow = true;
			return;
		}
	}
	if (fReplayCount >= kReplayMaxChunks
		|| fReplayBytes + size > kReplayMaxBytes) {
		_ReplayClear();
		fReplayOverflow = true;	// software restarts at the next chunk
		return;
	}
	uint8* copy = (uint8*)malloc(size);
	if (copy == NULL) {
		_ReplayClear();
		fReplayOverflow = true;
		return;
	}
	memcpy(copy, data, size);
	ReplayChunk& chunk = fReplay[fReplayCount++];
	chunk.data = copy;
	chunk.size = size;
	chunk.header = header;
	fReplayBytes += size;
}


void
Wave511Decoder::_ReplayClear()
{
	for (int32 i = 0; i < fReplayCount; i++)
		free(fReplay[i].data);
	fReplayCount = 0;
	fReplayRead = 0;
	fReplayBytes = 0;
}


status_t
Wave511Decoder::SoftwareChunk(const void** buffer, size_t* size,
	media_header* header)
{
	if (fReplayRead < fReplayCount) {
		const ReplayChunk& chunk = fReplay[fReplayRead++];
		*buffer = chunk.data;
		*size = chunk.size;
		*header = chunk.header;
		return B_OK;
	}
	// The previous replayed chunk is no longer in use once the decoder
	// asks for the next one.
	if (fReplayCount > 0)
		_ReplayClear();
	fReplayOverflow = true;	// no more recording in software mode
	return GetNextChunk(buffer, size, header);
}


status_t
Wave511Decoder::_FailOver(const char* reason)
{
	wave511_log("software fallback: %s", reason);
	_CloseHardware();
	fSoftwareActive = true;

	if (fSoftware == NULL) {
		fSoftware = new(std::nothrow) SoftwareFallback(this);
		if (fSoftware == NULL)
			return B_NO_MEMORY;
		fReplayRead = 0;
		status_t status = fSoftware->Init(fInputFormat, fInfo, fInfoSize);
		if (status != B_OK) {
			wave511_log("software fallback unavailable: %s",
				strerror(status));
			delete fSoftware;
			fSoftware = NULL;
			fSoftwareActive = false;
			return status == B_ENTRY_NOT_FOUND ? B_NOT_SUPPORTED : status;
		}
	}

	fReplayRead = 0;
	fSkipShown = fShownAny;

	if (fNegotiated) {
		media_format format = fOutputFormat;
		status_t status = fSoftware->Get()->NegotiateOutputFormat(&format);
		if (status != B_OK
			|| format.u.raw_video.display.format != fOutSpace
			|| format.u.raw_video.display.bytes_per_row != fOutBytesPerRow) {
			wave511_log("software decoder chose another output format");
			return status != B_OK ? status : B_MEDIA_BAD_FORMAT;
		}
	}
	return B_OK;
}


status_t
Wave511Decoder::_DecodeSoftware(void* buffer, int64* frameCount,
	media_header* header, media_decode_info* info)
{
	if (fSoftware == NULL)
		return B_NO_INIT;

	for (int skipped = 0; skipped < 600; skipped++) {
		status_t status = fSoftware->Get()->Decode(buffer, frameCount,
			header, info);
		if (status != B_OK)
			return status;
		if (fSkipShown && header->start_time <= fLastShownPts)
			continue;	// the hardware already showed this picture
		fSkipShown = false;
		return B_OK;
	}
	fSkipShown = false;
	return B_OK;
}
