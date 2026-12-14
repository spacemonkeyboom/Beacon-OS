/*
 * Copyright 2026, The Beacon Project.
 * Distributed under the terms of the MIT License.
 * SPDX-License-Identifier: MIT
 */
#ifndef OVERLAY_CAPTURE_H
#define OVERLAY_CAPTURE_H


#include <Rect.h>
#include <SupportDefs.h>


class ServerBitmap;


/*!	Screen capture of a display-controller overlay plane that app_server's
	frame buffer never sees (Beacon: the StarFive JH7110 DC8200 overlay,
	driver dc8200_overlay, used for zero-copy video and fullscreen GL
	scan-out). After DrawingEngine::ReadBitmap() has copied the frame
	buffer into \a bitmap (whose pixel 0,0 is screen point
	\a bounds.LeftTop()), this composites the overlay's current picture
	into it, scaled and colour-converted into its screen rectangle, the way
	the display controller mixes it: on top, or under the desktop where the
	desktop has the colour key.

	Costs nothing unless someone reads the screen: no device is opened
	before the first call. On boards without the overlay driver the open
	fails and is retried at most every few seconds.
	Caller holds the drawing engine's exclusive lock.
*/
void composite_hardware_overlay(ServerBitmap* bitmap, BRect bounds);


#endif	// OVERLAY_CAPTURE_H
