/*
 * Copyright 2026, The Beacon Project.
 * Distributed under the terms of the MIT License.
 */
#ifndef SVG_TRANSLATOR_H
#define SVG_TRANSLATOR_H


#include "BaseTranslator.h"


#define SVG_TRANSLATOR_VERSION	B_TRANSLATION_MAKE_VERSION(1, 0, 0)
#define SVG_IMAGE_FORMAT		'SVG '

#define SVG_IN_QUALITY			0.6
#define SVG_IN_CAPABILITY		0.6
#define BITS_OUT_QUALITY		1
#define BITS_OUT_CAPABILITY		0.9

// Settings: the longest side of the rendered picture when the SVG has no
// size of its own, and the cap for very large drawings.
#define SVG_SETTING_DEFAULT_SIZE	"svg /default size"
#define SVG_SETTING_MAX_SIZE		"svg /max size"


class SVGTranslator : public BaseTranslator {
public:
								SVGTranslator();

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
	virtual						~SVGTranslator();
};


#endif	// SVG_TRANSLATOR_H
