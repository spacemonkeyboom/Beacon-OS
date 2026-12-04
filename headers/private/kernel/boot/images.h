/*
 * Copyright 2006-2010, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Philippe Houdoin, phoudoin at haiku-os dot org
 */
#ifndef KERNEL_BOOT_IMAGES_H
#define KERNEL_BOOT_IMAGES_H

#ifdef HAIKU_DISTRO_COMPATIBILITY_OFFICIAL
#	ifdef HAIKU_OFFICIAL_RELEASE
#		include <boot/images-tm.h>
#	else
#		include <boot/images-tm-development.h>
#	endif
#else
	// Beacon: boot splash v1, startup panel + puzzle-piece stage icons
	// (data/artwork/beacon/splash_v1, src/make_splash.py). The previous
	// Beacon splash is images-beacon.h: include that instead to go back.
#	include <boot/images-beacon-splash.h>
#endif

#endif	/* KERNEL_BOOT_ARCH_H */
