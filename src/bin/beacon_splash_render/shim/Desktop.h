/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT License.
 *
 * beacon_splash_render: stand-in for app_server's Desktop.h.
 *
 * The decorator sources (Decorator.cpp, BeDecorator.cpp) include "Desktop.h"
 * but only ever pass the Desktop pointer through; they never call into it.
 * This tool renders a decorator with no Desktop (NULL), so a forward
 * declaration is all they need. This folder must come first in the include
 * path so this file wins over src/servers/app/Desktop.h.
 */
#ifndef BEACON_SPLASH_SHIM_DESKTOP_H
#define BEACON_SPLASH_SHIM_DESKTOP_H

class Desktop;

#endif	// BEACON_SPLASH_SHIM_DESKTOP_H
