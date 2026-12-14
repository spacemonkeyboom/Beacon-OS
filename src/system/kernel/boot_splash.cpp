/*
 * Copyright 2008-2010, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Artur Wyszynski <harakash@gmail.com>
 *
 * Beacon changes (cached splash panel placement): Copyright 2026, Beacon
 * project, MIT License.
 */


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <KernelExport.h>

#define __BOOTSPLASH_KERNEL__
#include <boot/images.h>
#include <boot/kernel_args.h>
#include <boot/beacon_splash_panel.h>
#include <boot/platform/generic/video_blitter.h>
#include <boot/platform/generic/video_splash.h>

#include <boot_item.h>
#include <debug.h>
#include <frame_buffer_console.h>

#include <boot_splash.h>
#if defined(__riscv)
#	include <arch/riscv64/arch_memory_attr.h>
#endif


//#define TRACE_BOOT_SPLASH 1
#ifdef TRACE_BOOT_SPLASH
#	define TRACE(x...) dprintf(x);
#else
#	define TRACE(x...) ;
#endif


static struct frame_buffer_boot_info *sInfo;
static uint8 *sUncompressedIcons;

// Beacon: the loader drew a cached splash panel (docs/beacon/SPLASH.md) and
// placed the stage icons where that panel wants them
static boot_splash_panel_info sPanel;
static bool sHavePanel;


//	#pragma mark - exported functions


void
boot_splash_init(uint8 *bootSplash, const boot_splash_panel_info* panel)
{
	TRACE("boot_splash_init: enter\n");

	if (debug_screen_output_enabled())
		return;

	sInfo = (frame_buffer_boot_info *)get_boot_item(FRAME_BUFFER_BOOT_INFO,
		NULL);

	sUncompressedIcons = bootSplash;

	// Beacon: take the icon placement of a cached panel, but only if the
	// whole row still lies on this frame buffer
	sHavePanel = false;
	if (sInfo != NULL && panel != NULL
		&& panel->version == BOOT_SPLASH_PANEL_INFO_VERSION) {
		sPanel = *panel;
		int64 rowWidth = sPanel.icon_spacing == 0 ? (int64)kSplashIconsWidth
			: (int64)sPanel.icon_spacing * (BOOT_SPLASH_STAGE_MAX - 1)
				+ kSplashIconsWidth / BOOT_SPLASH_STAGE_MAX;
		if (sPanel.icons_left >= 0 && sPanel.icons_top >= 0
			&& sPanel.icon_spacing <= BEACON_SPLASH_PANEL_MAX_OFFSET
			&& sPanel.icons_left + rowWidth <= (int64)sInfo->width
			&& sPanel.icons_top + kSplashIconsHeight / 2
				<= (int64)sInfo->height) {
			sHavePanel = true;
		}
	}
}


void
boot_splash_uninit(void)
{
	sInfo = NULL;
}


void
boot_splash_set_stage(int stage)
{
	TRACE("boot_splash_set_stage: stage=%d\n", stage);

	if (sInfo == NULL || stage < 0 || stage >= BOOT_SPLASH_STAGE_MAX)
		return;

	int width, height, x, y;
	int destinationLeft;
	if (sHavePanel) {
		// Beacon: cached panel, icon row checked in boot_splash_init()
		width = kSplashIconsWidth;
		height = kSplashIconsHeight / 2;
		x = sPanel.icons_left;
		y = sPanel.icons_top;
		destinationLeft = x + beacon_splash_icon_column_offset(
			sPanel.icon_spacing, kSplashIconsWidth, BOOT_SPLASH_STAGE_MAX,
			stage);
	} else {
		compute_splash_icons_placement(sInfo->width, sInfo->height,
			width, height, x, y);
		destinationLeft = x + width * stage / BOOT_SPLASH_STAGE_MAX;
	}

	int stageLeftEdge = width * stage / BOOT_SPLASH_STAGE_MAX;
	int stageRightEdge = width * (stage + 1) / BOOT_SPLASH_STAGE_MAX;

	BlitParameters params;
	params.from = sUncompressedIcons;
	params.fromWidth = kSplashIconsWidth;
	params.fromLeft = stageLeftEdge;
	params.fromTop = 0;
	params.fromRight = stageRightEdge;
	params.fromBottom = height;
	params.to = (uint8*)sInfo->frame_buffer;
	params.toBytesPerRow = sInfo->bytes_per_row;
	params.toLeft = destinationLeft;
	params.toTop = y;

	blit(params, sInfo->depth);

#if defined(__riscv)
	// Beacon: on SoCs whose display does not snoop the CPU caches (the
	// SpacemiT K1) the "frame buffer" area is mapped cacheable, and the
	// icon stays partly in the cache (the first K1 boot showed icon 4 torn
	// into cache-line stripes when the kernel stopped). Write the lines
	// back now. No-op where there are no cache ops (JH7110 has its own
	// ccache flusher thread).
	if (riscv_cache_ops_available()) {
		uint32 bytesPerPixel = (sInfo->depth + 7) / 8;
		size_t rowBytes = (size_t)(stageRightEdge - stageLeftEdge)
			* bytesPerPixel;
		for (int row = 0; row < height; row++) {
			riscv_cache_clean_range(sInfo->frame_buffer
				+ (addr_t)(y + row) * sInfo->bytes_per_row
				+ (addr_t)destinationLeft * bytesPerPixel, rowBytes);
		}
	}
#endif
}
