/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef BEACON_SPLASH_DECORATOR_RENDER_H
#define BEACON_SPLASH_DECORATOR_RENDER_H


#include <Font.h>
#include <GraphicsDefs.h>
#include <Rect.h>
#include <String.h>


struct DecorRenderParams {
	const char*		decoratorPath;
		// as returned by BPrivate::get_decorator(): "Default" or the path of
		// a decorator add-on (only the leaf name is used)
	const char*		title;
	int32			contentWidth;
	int32			contentHeight;
	rgb_color		contentColor;
		// window body (what a BView with B_PANEL_BACKGROUND_COLOR shows)
	rgb_color		backgroundColor;
		// what antialiased decorator edges are blended against
	uint32			windowFlags;
	BFont			plainFont;
	BFont			boldFont;
	BFont			fixedFont;
};


struct DecorRenderResult {
					DecorRenderResult();
					~DecorRenderResult();

	uint8*			bits;
		// B_RGBA32 (bytes B, G, R, A); A = 255 inside the window footprint
		// and body, 0 elsewhere
	int32			width;
	int32			height;
	int32			bytesPerRow;
	BRect			contentRect;
		// the window body inside the result
	BString			decoratorUsed;
};


status_t render_decorated_window(const DecorRenderParams& params,
	DecorRenderResult& result);


#endif	// BEACON_SPLASH_DECORATOR_RENDER_H
