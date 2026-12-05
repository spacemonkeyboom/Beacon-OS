/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT License.
 *
 * Draws a window frame with app_server's own decorator code, offscreen.
 *
 * The decorator classes (DefaultDecorator, TabDecorator, Decorator from
 * src/servers/app/decorator and FlatDecorator / BeDecorator from
 * src/add-ons/decorators) are compiled into this tool unchanged, together
 * with app_server's real drawing stack: BitmapDrawingEngine (the engine
 * app_server itself uses to draw decorator buttons into bitmaps), Painter /
 * AGG, ServerFont and the FreeType font manager. So the frame, tab, bevels
 * and title text come out pixel for pixel as app_server draws them on screen.
 *
 * What app_server normally gets from its Desktop (colours, fonts, antialiasing
 * settings) is taken here from the client side of the same settings
 * (ui_color(), be_plain_font / be_bold_font, get_subpixel_antialiasing()...),
 * which app_server publishes from the very values it draws with. This file
 * provides the few app_server pieces the decorators touch: DesktopSettings
 * (read side only) and DecorAddOn.
 */


#include "DecoratorRender.h"

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <InterfaceDefs.h>
#include <Path.h>

#include "BitmapDrawingEngine.h"
#include "DecorManager.h"
#include "DesktopListener.h"
#include "DesktopSettings.h"
#include "FontFamily.h"
#include "GlobalFontManager.h"
#include "GlobalSubpixelSettings.h"
#include "ServerBitmap.h"
#include "ServerFont.h"

#include "BeDecorator.h"
#include "FlatDecorator.h"


extern status_t get_subpixel_antialiasing(bool* subpix);
extern status_t get_hinting_mode(uint8* hinting);
extern status_t get_average_weight(uint8* averageWeight);
extern status_t get_is_subpixel_ordering_regular(bool* subpixelOrdering);


static const DecorRenderParams* sParams = NULL;


//	#pragma mark - fonts


static status_t
init_font_manager()
{
	if (gFontManager != NULL)
		return gFontManager->InitCheck();

	gFontManager = new(std::nothrow) GlobalFontManager;
	if (gFontManager == NULL)
		return B_NO_MEMORY;
	// The looper is never Run(): it stays locked by this thread, which is all
	// the font lookups need. Font directory scanning happens on demand.
	return gFontManager->InitCheck();
}


static void
to_server_font(const BFont& font, const ServerFont* fallback, ServerFont& out)
{
	font_family family;
	font_style style;
	font.GetFamilyAndStyle(&family, &style);

	FontStyle* serverStyle = NULL;
	if (gFontManager->Lock()) {
		serverStyle = gFontManager->GetStyle(family, style);
		if (serverStyle != NULL)
			out = ServerFont(*serverStyle, font.Size());
		gFontManager->Unlock();
	}
	if (serverStyle == NULL) {
		fprintf(stderr, "beacon_splash_render: font \"%s\" \"%s\" not found, "
			"using the default\n", family, style);
		if (fallback != NULL) {
			out = *fallback;
			out.SetSize(font.Size());
		}
	}
}


//	#pragma mark - DesktopSettings (read side, from the client settings)


DesktopSettings::DesktopSettings(Desktop* desktop)
	:
	fSettings(NULL)
{
}


void
DesktopSettings::GetDefaultPlainFont(ServerFont& font) const
{
	to_server_font(sParams->plainFont, gFontManager->DefaultPlainFont(), font);
}


void
DesktopSettings::GetDefaultBoldFont(ServerFont& font) const
{
	to_server_font(sParams->boldFont, gFontManager->DefaultBoldFont(), font);
}


void
DesktopSettings::GetDefaultFixedFont(ServerFont& font) const
{
	to_server_font(sParams->fixedFont, gFontManager->DefaultFixedFont(), font);
}


rgb_color
DesktopSettings::UIColor(color_which which) const
{
	return ui_color(which);
}


bool
DesktopSettings::SubpixelAntialiasing() const
{
	return gSubpixelAntialiasing;
}


uint8
DesktopSettings::Hinting() const
{
	return gDefaultHintingMode;
}


uint8
DesktopSettings::SubpixelAverageWeight() const
{
	return gSubpixelAverageWeight;
}


bool
DesktopSettings::IsSubpixelOrderingRegular() const
{
	return gSubpixelOrderingRGB;
}


//	#pragma mark - DecorAddOn (as in DecorManager.cpp, minus the Desktop)


DecorAddOn::DecorAddOn(image_id id, const char* name)
	:
	fImageID(id),
	fName(name)
{
}


DecorAddOn::~DecorAddOn()
{
}


status_t
DecorAddOn::InitCheck() const
{
	return B_OK;
}


Decorator*
DecorAddOn::AllocateDecorator(Desktop* desktop, DrawingEngine* engine,
	BRect rect, const char* title, window_look look, uint32 flags)
{
	// Same sequence as app_server's DecorAddOn::AllocateDecorator().
	DesktopSettings settings(desktop);
	Decorator* decorator = _AllocateDecorator(settings, rect, desktop);
	if (decorator == NULL)
		return NULL;

	decorator->UpdateColors(settings);

	if (decorator->AddTab(settings, title, look, flags) == NULL) {
		delete decorator;
		return NULL;
	}

	decorator->SetDrawingEngine(engine);
	return decorator;
}


WindowBehaviour*
DecorAddOn::AllocateWindowBehaviour(Window* window)
{
	return NULL;
}


const DesktopListenerList&
DecorAddOn::GetDesktopListeners()
{
	return fDesktopListeners;
}


Decorator*
DecorAddOn::_AllocateDecorator(DesktopSettings& settings, BRect rect,
	Desktop* desktop)
{
	// app_server's built-in "Default" decorator is SATDecorator, which draws
	// like DefaultDecorator (see shim/SATDecorator.h).
	return new(std::nothrow) SATDecorator(settings, rect, desktop);
}


//	#pragma mark - rendering


DecorRenderResult::DecorRenderResult()
	:
	bits(NULL),
	width(0),
	height(0),
	bytesPerRow(0)
{
}


DecorRenderResult::~DecorRenderResult()
{
	free(bits);
}


static DecorAddOn*
choose_addon(const char* decoratorPath, BString& used)
{
	BString leaf = decoratorPath != NULL ? decoratorPath : "Default";
	int32 slash = leaf.FindLast('/');
	if (slash >= 0)
		leaf.Remove(0, slash + 1);

	if (leaf == "FlatDecorator") {
		used = "FlatDecorator";
		return new(std::nothrow) FlatDecorAddOn(-1, "FlatDecorator");
	}
	if (leaf == "BeDecorator") {
		used = "BeDecorator";
		return new(std::nothrow) BeDecorAddOn(-1, "BeDecorator");
	}

	if (leaf != "Default") {
		// A decorator this tool does not carry (Mac, Win, third party):
		// draw with app_server's built-in one.
		used.SetToFormat("Default (fallback for %s)", leaf.String());
	} else
		used = "Default";
	return new(std::nothrow) DecorAddOn(-1, "Default");
}


status_t
render_decorated_window(const DecorRenderParams& params,
	DecorRenderResult& result)
{
	sParams = &params;

	// antialiasing settings as app_server uses them
	bool boolValue;
	uint8 byteValue;
	if (get_subpixel_antialiasing(&boolValue) == B_OK)
		gSubpixelAntialiasing = boolValue;
	if (get_hinting_mode(&byteValue) == B_OK)
		gDefaultHintingMode = byteValue;
	if (get_average_weight(&byteValue) == B_OK)
		gSubpixelAverageWeight = byteValue;
	if (get_is_subpixel_ordering_regular(&boolValue) == B_OK)
		gSubpixelOrderingRGB = boolValue;

	status_t status = init_font_manager();
	if (status != B_OK) {
		fprintf(stderr, "beacon_splash_render: font manager: %s\n",
			strerror(status));
		return status;
	}

	BitmapDrawingEngine engine(B_RGBA32);
	status = engine.SetSize(16, 16);
	if (status != B_OK)
		return status;

	DecorAddOn* addOn = choose_addon(params.decoratorPath,
		result.decoratorUsed);
	if (addOn == NULL)
		return B_NO_MEMORY;

	BRect frame(0, 0, params.contentWidth - 1, params.contentHeight - 1);
	Decorator* decorator = addOn->AllocateDecorator(NULL, &engine, frame,
		params.title, B_TITLED_WINDOW_LOOK, params.windowFlags);
	if (decorator == NULL) {
		delete addOn;
		return B_ERROR;
	}
	decorator->SetFocus(0, true);
		// the active window colours, as for the front window

	// move the window so its footprint starts at (0, 0)
	BRect footprint = decorator->GetFootprint().Frame();
	decorator->MoveBy(-footprint.left, -footprint.top);
	frame.OffsetBy(-footprint.left, -footprint.top);
	footprint.OffsetTo(0, 0);

	int32 width = footprint.IntegerWidth() + 1;
	int32 height = footprint.IntegerHeight() + 1;
	if (frame.right >= width)
		width = (int32)frame.right + 1;
	if (frame.bottom >= height)
		height = (int32)frame.bottom + 1;

	status = engine.SetSize(width, height);
	if (status == B_OK && engine.LockParallelAccess()) {
		BRegion all(BRect(0, 0, width - 1, height - 1));
		engine.ConstrainClippingRegion(&all);
		engine.FillRect(all.Frame(), params.backgroundColor);
		engine.FillRect(frame, params.contentColor);

		// as Window::_DrawBorder() does
		BRegion border(decorator->GetFootprint());
		engine.ConstrainClippingRegion(&border);
		decorator->Draw(border.Frame());
		engine.ConstrainClippingRegion(&all);
		engine.UnlockParallelAccess();
	} else if (status == B_OK)
		status = B_ERROR;

	UtilityBitmap* bitmap = NULL;
	if (status == B_OK) {
		bitmap = engine.ExportToBitmap(width, height, B_RGBA32);
		if (bitmap == NULL)
			status = B_NO_MEMORY;
	}

	if (status == B_OK) {
		result.width = width;
		result.height = height;
		result.bytesPerRow = width * 4;
		result.contentRect = frame;
		result.bits = (uint8*)malloc(result.bytesPerRow * height);
		if (result.bits == NULL)
			status = B_NO_MEMORY;
	}

	if (status == B_OK) {
		BRegion opaque(decorator->GetFootprint());
		opaque.Include(frame);
		const uint8* src = bitmap->Bits();
		int32 srcBPR = bitmap->BytesPerRow();
		for (int32 y = 0; y < height; y++) {
			const uint8* s = src + y * srcBPR;
			uint8* d = result.bits + y * result.bytesPerRow;
			for (int32 x = 0; x < width; x++, s += 4, d += 4) {
				d[0] = s[0];
				d[1] = s[1];
				d[2] = s[2];
				d[3] = opaque.Contains(BPoint(x, y)) ? 255 : 0;
			}
		}
	}

	if (bitmap != NULL)
		bitmap->ReleaseReference();
	delete decorator;
	delete addOn;
	sParams = NULL;
	return status;
}
