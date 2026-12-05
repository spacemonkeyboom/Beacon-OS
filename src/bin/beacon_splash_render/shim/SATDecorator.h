/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT License.
 *
 * beacon_splash_render: stand-in for app_server's stackandtile/SATDecorator.h.
 *
 * app_server's built-in "Default" decorator and BeDecorator derive from
 * SATDecorator, which is DefaultDecorator plus one extra highlight state used
 * while Stack & Tile is dragging windows together (HIGHLIGHT_STACK_AND_TILE).
 * A still window (the splash) never uses that highlight, so for drawing
 * SATDecorator is exactly DefaultDecorator. The real header pulls in the
 * whole Stack & Tile engine (SATWindow, StackAndTile, Desktop), which this
 * offscreen tool cannot link, so this shim keeps only the drawing part.
 */
#ifndef BEACON_SPLASH_SHIM_SAT_DECORATOR_H
#define BEACON_SPLASH_SHIM_SAT_DECORATOR_H


#include "DecorManager.h"
#include "DefaultDecorator.h"


class Desktop;


class SATDecorator : public DefaultDecorator {
public:
			enum {
				HIGHLIGHT_STACK_AND_TILE = HIGHLIGHT_USER_DEFINED
			};

public:
								SATDecorator(DesktopSettings& settings,
									BRect frame, Desktop* desktop)
									:
									DefaultDecorator(settings, frame, desktop)
								{
								}
};


#endif	// BEACON_SPLASH_SHIM_SAT_DECORATOR_H
