/*
 * Copyright 2026, The Beacon Project.
 * Distributed under the terms of the MIT License.
 *
 * Still images through FFmpeg's image decoders: TIFF, JPEG 2000, DDS,
 * OpenEXR, XPM, DPX, JPEG-LS, PAM/PBM, Pictor, QuickDraw PICT, Sun raster,
 * XWD and every PCX variant. Uses the system FFmpeg libraries (LGPL,
 * linked dynamically). Only image "pipe" demuxers are accepted, so video
 * and audio files are never claimed. Quality is below every native
 * translator, so this one only answers for formats nothing else reads.
 */


#include "FFmpegImageTranslator.h"

#include <ByteOrder.h>
#include <Catalog.h>
#include <LayoutBuilder.h>
#include <StringView.h>
#include <TranslatorFormats.h>

#include <stdio.h>
#include <string.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "FFmpegImageTranslator"


struct ImageType {
	const char*	demuxer;
	const char*	mime;
	const char*	name;
};

// The demuxers we take, with the MIME type Tracker knows them by.
static const ImageType kImageTypes[] = {
	{ "tiff_pipe",		"image/tiff",					"TIFF image" },
	{ "j2k_pipe",		"image/jp2",					"JPEG 2000 image" },
	{ "dds_pipe",		"image/x-dds",					"DirectDraw surface" },
	{ "exr_pipe",		"image/x-exr",					"OpenEXR image" },
	{ "xpm_pipe",		"image/x-xpixmap",				"X pixmap" },
	{ "dpx_pipe",		"image/x-dpx",					"DPX image" },
	{ "jpegls_pipe",	"image/jls",					"JPEG-LS image" },
	{ "pam_pipe",		"image/x-portable-arbitrarymap", "PAM image" },
	{ "pbm_pipe",		"image/x-portable-bitmap",		"PBM image" },
	{ "pgm_pipe",		"image/x-portable-graymap",		"PGM image" },
	{ "ppm_pipe",		"image/x-portable-pixmap",		"PPM image" },
	{ "pcx_pipe",		"image/x-pcx",					"PCX image" },
	{ "pictor_pipe",	"image/x-pictor",				"Pictor image" },
	{ "qdraw_pipe",		"image/x-pict",					"QuickDraw PICT" },
	{ "sunrast_pipe",	"image/x-sun-raster",			"Sun raster image" },
	{ "xwd_pipe",		"image/x-xwindowdump",			"XWD image" },
	{ "bmp_pipe",		"image/bmp",					"BMP image" },
	{ "gif_pipe",		"image/gif",					"GIF image" },
	{ "png_pipe",		"image/png",					"PNG image" },
	{ "jpeg_pipe",		"image/jpeg",					"JPEG image" },
	{ "webp_pipe",		"image/webp",					"WebP image" },
	{ "psd_pipe",		"image/vnd.adobe.photoshop",	"Photoshop image" },
	{ "sgi_pipe",		"image/x-sgi",					"SGI image" },
};


static const translation_format sInputFormats[] = {
	{ 'TIFF', B_TRANSLATOR_BITMAP, FFIMAGE_IN_QUALITY, FFIMAGE_IN_CAPABILITY,
		"image/tiff", "TIFF image (FFmpeg)" },
	{ 'JP2 ', B_TRANSLATOR_BITMAP, FFIMAGE_IN_QUALITY, FFIMAGE_IN_CAPABILITY,
		"image/jp2", "JPEG 2000 image (FFmpeg)" },
	{ FFIMAGE_FORMAT, B_TRANSLATOR_BITMAP, FFIMAGE_IN_QUALITY,
		FFIMAGE_IN_CAPABILITY, "image/x-vnd.Beacon-ffmpeg-image",
		"Image (FFmpeg)" },
};

static const translation_format sOutputFormats[] = {
	{ B_TRANSLATOR_BITMAP, B_TRANSLATOR_BITMAP, BITS_OUT_QUALITY,
		BITS_OUT_CAPABILITY, "image/x-be-bitmap",
		"Be Bitmap Format (FFmpegImageTranslator)" },
};

static const TranSetting sDefaultSettings[] = {
	{B_TRANSLATOR_EXT_HEADER_ONLY, TRAN_SETTING_BOOL, false},
	{B_TRANSLATOR_EXT_DATA_ONLY, TRAN_SETTING_BOOL, false},
};

const uint32 kNumInputFormats = sizeof(sInputFormats)
	/ sizeof(translation_format);
const uint32 kNumOutputFormats = sizeof(sOutputFormats)
	/ sizeof(translation_format);
const uint32 kNumDefaultSettings = sizeof(sDefaultSettings)
	/ sizeof(TranSetting);

static const int kIOBufferSize = 32 * 1024;
static const int kProbeSize = 64 * 1024;


// #pragma mark - BPositionIO <-> AVIOContext


static int
read_packet(void* cookie, uint8_t* buffer, int size)
{
	ssize_t bytes = ((BPositionIO*)cookie)->Read(buffer, size);
	if (bytes < 0)
		return AVERROR(EIO);
	if (bytes == 0)
		return AVERROR_EOF;
	return (int)bytes;
}


static int64_t
seek_stream(void* cookie, int64_t offset, int whence)
{
	BPositionIO* io = (BPositionIO*)cookie;
	if (whence == AVSEEK_SIZE) {
		off_t size;
		return io->GetSize(&size) == B_OK ? size : -1;
	}
	off_t pos = io->Seek(offset, whence & ~AVSEEK_FORCE);
	return pos < 0 ? -1 : pos;
}


class StreamContext {
public:
	StreamContext(BPositionIO* io)
		:
		fIO(NULL),
		fFormat(NULL)
	{
		io->Seek(0, SEEK_SET);
		uint8_t* buffer = (uint8_t*)av_malloc(kIOBufferSize);
		if (buffer != NULL) {
			fIO = avio_alloc_context(buffer, kIOBufferSize, 0, io,
				read_packet, NULL, seek_stream);
			if (fIO == NULL)
				av_free(buffer);
		}
	}

	~StreamContext()
	{
		if (fFormat != NULL)
			avformat_close_input(&fFormat);
		if (fIO != NULL) {
			av_freep(&fIO->buffer);
			avio_context_free(&fIO);
		}
	}

	AVIOContext*	fIO;
	AVFormatContext* fFormat;
};


static const ImageType*
probe_image_type(StreamContext& context, AVInputFormat** _format)
{
	if (context.fIO == NULL)
		return NULL;
	AVInputFormat* format = NULL;
	if (av_probe_input_buffer(context.fIO, &format, "", NULL, 0, kProbeSize)
			< 0 || format == NULL)
		return NULL;
	for (size_t i = 0; i < sizeof(kImageTypes) / sizeof(kImageTypes[0]);
			i++) {
		if (strcmp(format->name, kImageTypes[i].demuxer) == 0) {
			*_format = format;
			return &kImageTypes[i];
		}
	}
	return NULL;
}


static inline void
write_be32(void* dest, uint32 value)
{
	value = B_HOST_TO_BENDIAN_INT32(value);
	memcpy(dest, &value, 4);
}


static inline void
write_be_float(void* dest, float value)
{
	uint32 bits;
	memcpy(&bits, &value, 4);
	write_be32(dest, bits);
}


// #pragma mark -


FFmpegImageTranslator::FFmpegImageTranslator()
	:
	BaseTranslator(B_TRANSLATE("FFmpeg images"),
		B_TRANSLATE("TIFF, JPEG 2000, DDS, EXR, XPM and more through FFmpeg"),
		FFIMAGE_TRANSLATOR_VERSION,
		sInputFormats, kNumInputFormats,
		sOutputFormats, kNumOutputFormats,
		"FFmpegImageTranslator_Settings",
		sDefaultSettings, kNumDefaultSettings,
		B_TRANSLATOR_BITMAP, FFIMAGE_FORMAT)
{
}


FFmpegImageTranslator::~FFmpegImageTranslator()
{
}


status_t
FFmpegImageTranslator::DerivedIdentify(BPositionIO* stream,
	const translation_format* format, BMessage* ioExtension,
	translator_info* info, uint32 outType)
{
	if (outType == 0)
		outType = B_TRANSLATOR_BITMAP;
	if (outType != B_TRANSLATOR_BITMAP)
		return B_NO_TRANSLATOR;

	StreamContext context(stream);
	AVInputFormat* inputFormat;
	const ImageType* type = probe_image_type(context, &inputFormat);
	stream->Seek(0, SEEK_SET);
	if (type == NULL)
		return B_NO_TRANSLATOR;

	info->type = FFIMAGE_FORMAT;
	if (strcmp(type->mime, "image/tiff") == 0)
		info->type = 'TIFF';
	else if (strcmp(type->mime, "image/jp2") == 0)
		info->type = 'JP2 ';
	info->group = B_TRANSLATOR_BITMAP;
	info->quality = FFIMAGE_IN_QUALITY;
	info->capability = FFIMAGE_IN_CAPABILITY;
	snprintf(info->name, sizeof(info->name), "%s (FFmpeg)",
		B_TRANSLATE_NOCOLLECT(type->name));
	strlcpy(info->MIME, type->mime, sizeof(info->MIME));
	return B_OK;
}


status_t
FFmpegImageTranslator::DerivedTranslate(BPositionIO* source,
	const translator_info* info, BMessage* ioExtension, uint32 outType,
	BPositionIO* target, int32 baseType)
{
	if (baseType != 0 || (outType != 0 && outType != B_TRANSLATOR_BITMAP))
		return B_NO_TRANSLATOR;

	StreamContext context(source);
	AVInputFormat* inputFormat = NULL;
	if (probe_image_type(context, &inputFormat) == NULL)
		return B_NO_TRANSLATOR;

	context.fFormat = avformat_alloc_context();
	if (context.fFormat == NULL)
		return B_NO_MEMORY;
	context.fFormat->pb = context.fIO;
	if (avformat_open_input(&context.fFormat, "", inputFormat, NULL) < 0) {
		// avformat_open_input() frees the context on failure
		context.fFormat = NULL;
		return B_NO_TRANSLATOR;
	}
	if (context.fFormat->nb_streams < 1)
		return B_NO_TRANSLATOR;

	AVCodecParameters* parameters = context.fFormat->streams[0]->codecpar;
	const AVCodec* codec = avcodec_find_decoder(parameters->codec_id);
	if (codec == NULL)
		return B_NO_TRANSLATOR;
	AVCodecContext* codecContext = avcodec_alloc_context3(codec);
	if (codecContext == NULL)
		return B_NO_MEMORY;
	codecContext->thread_count = 1;
	AVFrame* frame = av_frame_alloc();
	AVPacket packet;
	av_init_packet(&packet);
	packet.data = NULL;
	packet.size = 0;

	status_t status = B_NO_TRANSLATOR;
	bool haveFrame = false;
	if (frame != NULL
		&& avcodec_parameters_to_context(codecContext, parameters) >= 0
		&& avcodec_open2(codecContext, codec, NULL) >= 0) {
		while (!haveFrame && av_read_frame(context.fFormat, &packet) >= 0) {
			if (avcodec_send_packet(codecContext, &packet) >= 0
				&& avcodec_receive_frame(codecContext, frame) >= 0)
				haveFrame = true;
			av_packet_unref(&packet);
		}
		if (!haveFrame) {
			avcodec_send_packet(codecContext, NULL);
			haveFrame = avcodec_receive_frame(codecContext, frame) >= 0;
		}
	}

	if (haveFrame && frame->width > 0 && frame->height > 0) {
		const int width = frame->width;
		const int height = frame->height;
		const uint32 rowBytes = width * 4;
		const uint32 dataSize = rowBytes * height;

		uint8 header[sizeof(TranslatorBitmap)];
		memset(header, 0, sizeof(header));
		TranslatorBitmap* h = (TranslatorBitmap*)header;
		write_be32(&h->magic, B_TRANSLATOR_BITMAP);
		write_be_float(&h->bounds.left, 0);
		write_be_float(&h->bounds.top, 0);
		write_be_float(&h->bounds.right, width - 1);
		write_be_float(&h->bounds.bottom, height - 1);
		write_be32(&h->rowBytes, rowBytes);
		write_be32(&h->colors, B_RGBA32);
		write_be32(&h->dataSize, dataSize);

		bool headerOnly = false;
		if (ioExtension != NULL)
			ioExtension->FindBool(B_TRANSLATOR_EXT_HEADER_ONLY, &headerOnly);

		status = target->Write(header, sizeof(header))
			== (ssize_t)sizeof(header) ? B_OK : B_IO_ERROR;

		uint8* pixels = NULL;
		SwsContext* scaler = NULL;
		if (status == B_OK && !headerOnly) {
			// B_RGBA32 is B,G,R,A in memory: FFmpeg's BGRA.
			scaler = sws_getContext(width, height,
				(AVPixelFormat)frame->format, width, height, AV_PIX_FMT_BGRA,
				SWS_POINT, NULL, NULL, NULL);
			pixels = (uint8*)av_malloc(dataSize);
			if (scaler == NULL || pixels == NULL)
				status = B_NO_MEMORY;
		}
		if (status == B_OK && !headerOnly) {
			uint8* planes[4] = { pixels, NULL, NULL, NULL };
			int strides[4] = { (int)rowBytes, 0, 0, 0 };
			sws_scale(scaler, frame->data, frame->linesize, 0, height,
				planes, strides);
			if (target->Write(pixels, dataSize) != (ssize_t)dataSize)
				status = B_IO_ERROR;
		}
		sws_freeContext(scaler);
		av_free(pixels);
	}

	av_frame_free(&frame);
	avcodec_free_context(&codecContext);
	return status;
}


BView*
FFmpegImageTranslator::NewConfigView(TranslatorSettings* settings)
{
	BView* view = new BView("FFmpegImageTranslator", B_WILL_DRAW);
	view->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	BStringView* title = new BStringView("title",
		B_TRANSLATE("FFmpeg images"));
	title->SetFont(be_bold_font);
	BLayoutBuilder::Group<>(view, B_VERTICAL, B_USE_SMALL_SPACING)
		.SetInsets(B_USE_DEFAULT_SPACING)
		.Add(title)
		.Add(new BStringView("formats", B_TRANSLATE(
			"TIFF, JPEG 2000, DDS, OpenEXR, XPM, DPX, JPEG-LS,")))
		.Add(new BStringView("formats2", B_TRANSLATE(
			"PAM/PBM, PICT, Sun raster, XWD and PCX (read only).")))
		.Add(new BStringView("credit", B_TRANSLATE(
			"Decoding by FFmpeg (LGPL), linked dynamically.")))
		.AddGlue();
	if (settings != NULL)
		settings->Release();
	return view;
}


BTranslator*
make_nth_translator(int32 n, image_id you, uint32 flags, ...)
{
	if (n != 0)
		return NULL;
	return new FFmpegImageTranslator();
}
