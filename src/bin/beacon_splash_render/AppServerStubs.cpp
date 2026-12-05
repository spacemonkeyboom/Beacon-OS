/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT License.
 *
 * beacon_splash_render: stand-ins for app_server code that the drawing
 * libraries reference but that decorator drawing never reaches.
 *
 *  - Canvas / OffscreenCanvas / ServerPicture / PictureBoundingBoxPlayer:
 *    only used by AlphaMask for BView::ClipToPicture() masks.
 *  - ClientMemory: shared memory with a client team, used by ServerBitmaps
 *    that clients create; the UtilityBitmaps used here live in the heap.
 *
 * Linking the real ones would pull in the whole server (views, windows,
 * ServerApp, Desktop). If one of these is ever reached, it says so on
 * stderr and does nothing.
 */


#include <stdio.h>

#include "Canvas.h"
#include "ClientMemoryAllocator.h"
#include "DrawState.h"
#include "IntRect.h"
#include "PictureBoundingBoxPlayer.h"
#include "ServerPicture.h"


static void
not_supported(const char* what)
{
	fprintf(stderr, "beacon_splash_render: %s is not supported offscreen\n",
		what);
}


//	#pragma mark - Canvas


Canvas::Canvas(const DrawState& state)
{
	not_supported("Canvas");
}


Canvas::~Canvas()
{
}


void
Canvas::PushState()
{
}


void
Canvas::PopState()
{
}


OffscreenCanvas::OffscreenCanvas(DrawingEngine* engine,
	const DrawState& state, const IntRect& bounds)
	:
	Canvas(state),
	fDrawingEngine(engine),
	fBounds(bounds)
{
}


OffscreenCanvas::~OffscreenCanvas()
{
}


void
OffscreenCanvas::ResyncDrawState()
{
}


void
OffscreenCanvas::UpdateCurrentDrawingRegion()
{
}


IntRect
OffscreenCanvas::Bounds() const
{
	return fBounds;
}


//	#pragma mark - pictures


void
ServerPicture::Play(Canvas* target)
{
	not_supported("ServerPicture::Play()");
}


void
PictureBoundingBoxPlayer::Play(ServerPicture* picture,
	const DrawState* drawState, BRect* outBoundingBox)
{
	not_supported("PictureBoundingBoxPlayer::Play()");
	if (outBoundingBox != NULL)
		*outBoundingBox = BRect();
}


//	#pragma mark - ClientMemory


ClientMemory::ClientMemory()
	:
	fAllocator(NULL),
	fBlock(NULL)
{
}


ClientMemory::~ClientMemory()
{
}


void*
ClientMemory::Allocate(ClientMemoryAllocator* allocator, size_t size)
{
	not_supported("ClientMemory::Allocate()");
	return NULL;
}


area_id
ClientMemory::Area()
{
	return -1;
}


uint8*
ClientMemory::Address()
{
	return NULL;
}


size_t
ClientMemory::AreaOffset()
{
	return 0;
}
