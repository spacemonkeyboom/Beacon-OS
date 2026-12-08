/*
 * Copyright 2026, The Beacon Project.
 * Distributed under the terms of the MIT License.
 *
 * SVG -> B_TRANSLATOR_BITMAP with nanosvg (Mikko Mononen, zlib licence,
 * nanosvg.h / nanosvgrast.h in this directory, see THIRD_PARTY.md).
 * Read-only. Text elements are not drawn (nanosvg has no text support);
 * shapes, paths, gradients, transforms and viewBox are.
 */


#include "SVGTranslator.h"

#include <ByteOrder.h>
#include <Catalog.h>
#include <LayoutBuilder.h>
#include <StringView.h>
#include <TranslatorFormats.h>

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NANOSVG_IMPLEMENTATION
#define NANOSVGRAST_IMPLEMENTATION
#include "nanosvg.h"
#include "nanosvgrast.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "SVGTranslator"

#define kSVGMimeType "image/svg+xml"

static const size_t kMaxSVGFileSize = 32 * 1024 * 1024;


static const translation_format sInputFormats[] = {
	{
		SVG_IMAGE_FORMAT,
		B_TRANSLATOR_BITMAP,
		SVG_IN_QUALITY,
		SVG_IN_CAPABILITY,
		kSVGMimeType,
		"SVG image"
	},
};

static const translation_format sOutputFormats[] = {
	{
		B_TRANSLATOR_BITMAP,
		B_TRANSLATOR_BITMAP,
		BITS_OUT_QUALITY,
		BITS_OUT_CAPABILITY,
		"image/x-be-bitmap",
		"Be Bitmap Format (SVGTranslator)"
	},
};

static const TranSetting sDefaultSettings[] = {
	{B_TRANSLATOR_EXT_HEADER_ONLY, TRAN_SETTING_BOOL, false},
	{B_TRANSLATOR_EXT_DATA_ONLY, TRAN_SETTING_BOOL, false},
	{SVG_SETTING_DEFAULT_SIZE, TRAN_SETTING_INT32, 512},
	{SVG_SETTING_MAX_SIZE, TRAN_SETTING_INT32, 4096},
};

const uint32 kNumInputFormats = sizeof(sInputFormats)
	/ sizeof(translation_format);
const uint32 kNumOutputFormats = sizeof(sOutputFormats)
	/ sizeof(translation_format);
const uint32 kNumDefaultSettings = sizeof(sDefaultSettings)
	/ sizeof(TranSetting);


/*!	Looks for an <svg element near the start: optional BOM, XML prolog,
	comments, DOCTYPE. Only plain text SVG (not .svgz).
*/
static bool
looks_like_svg(BPositionIO* stream)
{
	char buffer[4096];
	ssize_t bytes = stream->ReadAt(0, buffer, sizeof(buffer) - 1);
	if (bytes < 5)
		return false;
	buffer[bytes] = '\0';

	const char* p = buffer;
	if ((uint8)p[0] == 0xef && (uint8)p[1] == 0xbb && (uint8)p[2] == 0xbf)
		p += 3;
	while (isspace((uint8)*p))
		p++;
	if (*p != '<')
		return false;
	// Binary data has no business in the first block of an SVG file.
	for (ssize_t i = 0; i < bytes; i++) {
		if (buffer[i] == '\0')
			return false;
	}
	return strstr(p, "<svg") != NULL;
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
	// Byte swap the bit pattern (not B_HOST_TO_BENDIAN_FLOAT(): that
	// macro was a no-op on riscv64 before Beacon's libroot fix).
	uint32 bits;
	memcpy(&bits, &value, 4);
	write_be32(dest, bits);
}


//	#pragma mark -


SVGTranslator::SVGTranslator()
	:
	BaseTranslator(B_TRANSLATE("SVG images"),
		B_TRANSLATE("SVG image translator (nanosvg)"),
		SVG_TRANSLATOR_VERSION,
		sInputFormats, kNumInputFormats,
		sOutputFormats, kNumOutputFormats,
		"SVGTranslator_Settings",
		sDefaultSettings, kNumDefaultSettings,
		B_TRANSLATOR_BITMAP, SVG_IMAGE_FORMAT)
{
}


SVGTranslator::~SVGTranslator()
{
}


status_t
SVGTranslator::DerivedIdentify(BPositionIO* stream,
	const translation_format* format, BMessage* ioExtension,
	translator_info* info, uint32 outType)
{
	if (outType == 0)
		outType = B_TRANSLATOR_BITMAP;
	if (outType != B_TRANSLATOR_BITMAP)
		return B_NO_TRANSLATOR;
	if (!looks_like_svg(stream))
		return B_NO_TRANSLATOR;

	info->type = SVG_IMAGE_FORMAT;
	info->group = B_TRANSLATOR_BITMAP;
	info->quality = SVG_IN_QUALITY;
	info->capability = SVG_IN_CAPABILITY;
	strlcpy(info->name, B_TRANSLATE("SVG image"), sizeof(info->name));
	strlcpy(info->MIME, kSVGMimeType, sizeof(info->MIME));
	return B_OK;
}


status_t
SVGTranslator::DerivedTranslate(BPositionIO* source,
	const translator_info* info, BMessage* ioExtension, uint32 outType,
	BPositionIO* target, int32 baseType)
{
	if (baseType != 0 || (outType != 0 && outType != B_TRANSLATOR_BITMAP))
		return B_NO_TRANSLATOR;

	off_t size = 0;
	if (source->GetSize(&size) != B_OK || size <= 0)
		return B_NO_TRANSLATOR;
	if ((size_t)size > kMaxSVGFileSize)
		return B_NO_MEMORY;

	char* text = (char*)malloc(size + 1);
	if (text == NULL)
		return B_NO_MEMORY;
	if (source->ReadAt(0, text, size) != size) {
		free(text);
		return B_IO_ERROR;
	}
	text[size] = '\0';

	NSVGimage* image = nsvgParse(text, "px", 96.0f);
	free(text);
	if (image == NULL)
		return B_NO_TRANSLATOR;

	int32 defaultSize = fSettings->SetGetInt32(SVG_SETTING_DEFAULT_SIZE);
	int32 maxSize = fSettings->SetGetInt32(SVG_SETTING_MAX_SIZE);
	if (defaultSize < 16)
		defaultSize = 512;
	if (maxSize < 64)
		maxSize = 4096;

	float width = image->width;
	float height = image->height;
	float scale = 1.0f;
	if (width < 1 || height < 1) {
		// No size and no viewBox: draw it at the default size.
		width = height = defaultSize;
	}
	float longest = width > height ? width : height;
	if (longest > maxSize)
		scale = maxSize / longest;
	int32 outWidth = (int32)ceilf(width * scale);
	int32 outHeight = (int32)ceilf(height * scale);
	if (outWidth < 1)
		outWidth = 1;
	if (outHeight < 1)
		outHeight = 1;

	const uint32 rowBytes = outWidth * 4;
	const uint32 dataSize = rowBytes * outHeight;

	uint8 header[sizeof(TranslatorBitmap)];
	memset(header, 0, sizeof(header));
	TranslatorBitmap* h = (TranslatorBitmap*)header;
	write_be32(&h->magic, B_TRANSLATOR_BITMAP);
	write_be_float(&h->bounds.left, 0);
	write_be_float(&h->bounds.top, 0);
	write_be_float(&h->bounds.right, outWidth - 1);
	write_be_float(&h->bounds.bottom, outHeight - 1);
	write_be32(&h->rowBytes, rowBytes);
	write_be32(&h->colors, B_RGBA32);
	write_be32(&h->dataSize, dataSize);

	bool headerOnly = false;
	if (ioExtension != NULL)
		ioExtension->FindBool(B_TRANSLATOR_EXT_HEADER_ONLY, &headerOnly);

	status_t status = target->Write(header, sizeof(header))
		== (ssize_t)sizeof(header) ? B_OK : B_IO_ERROR;
	if (status != B_OK || headerOnly) {
		nsvgDelete(image);
		return status;
	}

	uint8* pixels = (uint8*)calloc(dataSize, 1);
	NSVGrasterizer* rasterizer = nsvgCreateRasterizer();
	if (pixels == NULL || rasterizer == NULL) {
		free(pixels);
		nsvgDeleteRasterizer(rasterizer);
		nsvgDelete(image);
		return B_NO_MEMORY;
	}

	nsvgRasterize(rasterizer, image, 0, 0, scale, pixels, outWidth, outHeight,
		rowBytes);
	nsvgDeleteRasterizer(rasterizer);
	nsvgDelete(image);

	// nanosvg writes R,G,B,A (straight alpha); B_RGBA32 is B,G,R,A.
	for (uint32 i = 0; i < dataSize; i += 4) {
		uint8 r = pixels[i];
		pixels[i] = pixels[i + 2];
		pixels[i + 2] = r;
	}

	if (target->Write(pixels, dataSize) != (ssize_t)dataSize)
		status = B_IO_ERROR;
	free(pixels);
	return status;
}


BView*
SVGTranslator::NewConfigView(TranslatorSettings* settings)
{
	BView* view = new BView("SVGTranslator", B_WILL_DRAW);
	view->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	BStringView* title = new BStringView("title",
		B_TRANSLATE("SVG images"));
	title->SetFont(be_bold_font);
	char version[128];
	snprintf(version, sizeof(version), B_TRANSLATE("Version %d.%d.%d"),
		(int)B_TRANSLATION_MAJOR_VERSION(SVG_TRANSLATOR_VERSION),
		(int)B_TRANSLATION_MINOR_VERSION(SVG_TRANSLATOR_VERSION),
		(int)B_TRANSLATION_REVISION_VERSION(SVG_TRANSLATOR_VERSION));
	BLayoutBuilder::Group<>(view, B_VERTICAL, B_USE_SMALL_SPACING)
		.SetInsets(B_USE_DEFAULT_SPACING)
		.Add(title)
		.Add(new BStringView("version", version))
		.Add(new BStringView("credit",
			B_TRANSLATE("Uses nanosvg by Mikko Mononen (zlib licence).")))
		.AddGlue();
	if (settings != NULL)
		settings->Release();
	return view;
}


//	#pragma mark -


BTranslator*
make_nth_translator(int32 n, image_id you, uint32 flags, ...)
{
	if (n != 0)
		return NULL;
	return new SVGTranslator();
}
