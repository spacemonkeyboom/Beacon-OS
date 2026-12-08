/*
 * Copyright 2026, The Beacon Project.
 * Distributed under the terms of the MIT License.
 */
#ifndef FFMPEG_IMAGE_TRANSLATOR_H
#define FFMPEG_IMAGE_TRANSLATOR_H


#include "BaseTranslator.h"


#define FFIMAGE_TRANSLATOR_VERSION	B_TRANSLATION_MAKE_VERSION(1, 0, 0)
#define FFIMAGE_FORMAT				'FFim'

// Lower than every native translator (0.5 and up), so FFmpeg only answers
// for formats nothing else reads.
#define FFIMAGE_IN_QUALITY			0.3
#define FFIMAGE_IN_CAPABILITY		0.3
#define BITS_OUT_QUALITY			1
#define BITS_OUT_CAPABILITY			0.9


class FFmpegImageTranslator : public BaseTranslator {
public:
								FFmpegImageTranslator();

	virtual status_t			DerivedIdentify(BPositionIO* inSource,
									const translation_format* inFormat,
									BMessage* ioExtension,
									translator_info* outInfo, uint32 outType);

	virtual status_t			DerivedTranslate(BPositionIO* inSource,
									const translator_info* inInfo,
									BMessage* ioExtension, uint32 outType,
									BPositionIO* outDestination,
									int32 baseType);

	virtual BView*				NewConfigView(TranslatorSettings* settings);

protected:
	virtual						~FFmpegImageTranslator();
};


#endif	// FFMPEG_IMAGE_TRANSLATOR_H
