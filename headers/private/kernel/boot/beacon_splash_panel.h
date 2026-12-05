/*
 * Copyright 2026, Beacon project.
 * Distributed under the terms of the MIT License.
 */
#ifndef KERNEL_BOOT_BEACON_SPLASH_PANEL_H
#define KERNEL_BOOT_BEACON_SPLASH_PANEL_H

/*!	Beacon: the cached boot splash panel (docs/beacon/SPLASH.md).

	A userland tool renders the "System Starting" window with the user's
	decorator, window tab colour and UI font and stores it in panel.bsp.
	The boot loader draws that file instead of the built-in panel. Everything
	in here is plain integer code without loader dependencies, so the same
	checks and pixel steps also run in the host test
	(src/tests/system/boot/beacon_splash/).

	File format (little-endian), contract version 1:
		char   magic[4]    = "BSPL"
		uint32 version     = 1
		uint32 width        (1..1024)
		uint32 height       (1..768)
		uint32 stride       (bytes per row, = width * 4)
		int32  iconsX       (stage icon row, top-left, relative to the panel)
		int32  iconsY
		uint32 iconSpacing  (pixels between icon left edges, 0 = built in)
		height * stride bytes of B,G,R,A pixels (straight alpha)
*/

#include <SupportDefs.h>


#define BEACON_SPLASH_PANEL_PATH \
	"/boot/system/settings/beacon/splash/panel.bsp"
#define BEACON_SPLASH_PANEL_VERSION		1
#define BEACON_SPLASH_PANEL_HEADER_SIZE	32
#define BEACON_SPLASH_PANEL_MAX_WIDTH	1024
#define BEACON_SPLASH_PANEL_MAX_HEIGHT	768
#define BEACON_SPLASH_PANEL_MAX_OFFSET	4096
	// |iconsX|, |iconsY| and iconSpacing limit (keeps all math in range)


struct beacon_splash_panel_geometry {
	// screen coordinates
	int32	panelLeft;
	int32	panelTop;
	uint32	panelWidth;
	uint32	panelHeight;
	int32	iconsLeft;
	int32	iconsTop;
	uint32	iconSpacing;	// 0: the built-in columns, side by side
};


static inline uint32
beacon_splash_le32(const uint8* p)
{
	return (uint32)p[0] | ((uint32)p[1] << 8) | ((uint32)p[2] << 16)
		| ((uint32)p[3] << 24);
}


/*!	Left edge of stage \a stage's column on screen, relative to iconsLeft. */
static inline int32
beacon_splash_icon_column_offset(uint32 iconSpacing, uint32 iconsWidth,
	uint32 stageCount, uint32 stage)
{
	if (iconSpacing == 0)
		return (int32)(iconsWidth * stage / stageCount);
	return (int32)(iconSpacing * stage);
}


/*!	Checks a panel.bsp header strictly and computes where everything goes.
	\a fileSize is the file's size, \a iconsWidth and \a iconsBandHeight the
	built-in icon image (one band, i.e. half of kSplashIconsHeight),
	\a iconsHalfHeight is used for the built-in centring arithmetic.
	Returns B_OK only if the file is complete and both the panel and the
	whole icon row fit on the screen.
*/
static inline status_t
beacon_splash_panel_check(const uint8* header, uint64 fileSize,
	uint32 screenWidth, uint32 screenHeight, uint32 iconsWidth,
	uint32 iconsBandHeight, uint32 stageCount,
	beacon_splash_panel_geometry& geometry)
{
	if (header == NULL || stageCount == 0 || iconsWidth < stageCount)
		return B_BAD_VALUE;
	if (fileSize < BEACON_SPLASH_PANEL_HEADER_SIZE)
		return B_BAD_DATA;
	if (header[0] != 'B' || header[1] != 'S' || header[2] != 'P'
		|| header[3] != 'L')
		return B_BAD_DATA;
	if (beacon_splash_le32(header + 4) != BEACON_SPLASH_PANEL_VERSION)
		return B_BAD_DATA;

	uint32 width = beacon_splash_le32(header + 8);
	uint32 height = beacon_splash_le32(header + 12);
	uint32 stride = beacon_splash_le32(header + 16);
	int32 iconsX = (int32)beacon_splash_le32(header + 20);
	int32 iconsY = (int32)beacon_splash_le32(header + 24);
	uint32 spacing = beacon_splash_le32(header + 28);

	if (width == 0 || height == 0 || width > BEACON_SPLASH_PANEL_MAX_WIDTH
		|| height > BEACON_SPLASH_PANEL_MAX_HEIGHT || stride != width * 4)
		return B_BAD_DATA;
	if (fileSize != BEACON_SPLASH_PANEL_HEADER_SIZE + (uint64)height * stride)
		return B_BAD_DATA;
	if (iconsX < -BEACON_SPLASH_PANEL_MAX_OFFSET
		|| iconsX > BEACON_SPLASH_PANEL_MAX_OFFSET
		|| iconsY < -BEACON_SPLASH_PANEL_MAX_OFFSET
		|| iconsY > BEACON_SPLASH_PANEL_MAX_OFFSET
		|| spacing > BEACON_SPLASH_PANEL_MAX_OFFSET)
		return B_BAD_DATA;
	if (width > screenWidth || height > screenHeight)
		return B_BAD_VALUE;

	// centred like the built-in panel (compute_splash_logo_placement() with
	// placement 50/50; the built-in arithmetic keeps room for one icon band)
	uint32 groupHeight = height + iconsBandHeight;
	if (groupHeight > screenHeight)
		groupHeight = screenHeight;
	int64 panelLeft = (int64)(screenWidth - width) * 50 / 100;
	int64 panelTop = (int64)(screenHeight - groupHeight) * 50 / 100;

	// the whole icon row must be on the screen
	int64 iconsLeft = panelLeft + iconsX;
	int64 iconsTop = panelTop + iconsY;
	uint32 columnWidth = iconsWidth / stageCount;
	int64 rowWidth = spacing == 0 ? (int64)iconsWidth
		: (int64)spacing * (stageCount - 1) + columnWidth;
	if (iconsLeft < 0 || iconsTop < 0
		|| iconsLeft + rowWidth > (int64)screenWidth
		|| iconsTop + iconsBandHeight > (int64)screenHeight)
		return B_BAD_VALUE;

	geometry.panelLeft = (int32)panelLeft;
	geometry.panelTop = (int32)panelTop;
	geometry.panelWidth = width;
	geometry.panelHeight = height;
	geometry.iconsLeft = (int32)iconsLeft;
	geometry.iconsTop = (int32)iconsTop;
	geometry.iconSpacing = spacing;
	return B_OK;
}


/*!	One row of B,G,R,A pixels -> B,G,R composited over the desktop colour
	\a background (0xRRGGBB). */
static inline void
beacon_splash_panel_row_to_bgr(const uint8* from, uint8* to, uint32 width,
	uint32 background)
{
	const uint32 bg[3] = { background & 0xff, (background >> 8) & 0xff,
		(background >> 16) & 0xff };
	for (uint32 x = 0; x < width; x++, from += 4, to += 3) {
		uint32 alpha = from[3];
		if (alpha == 255) {
			to[0] = from[0];
			to[1] = from[1];
			to[2] = from[2];
			continue;
		}
		for (int c = 0; c < 3; c++)
			to[c] = (uint8)((from[c] * alpha + bg[c] * (255 - alpha) + 127) / 255);
	}
}


/*!	The built-in stage icons sit on the flat desktop colour. Where the icon
	row lies on the panel, move the pixels that are (nearly) desktop colour -
	the background, the ghost of the unlit band and the soft shadows - onto
	the panel pixel underneath, so the opaque columns the kernel copies later
	blend in. \a icons is the 24-bit (B,G,R) image with both bands,
	\a panel the 24-bit panel from beacon_splash_panel_row_to_bgr().
*/
static inline void
beacon_splash_merge_icons(uint8* icons, uint32 iconsWidth,
	uint32 iconsBandHeight, uint32 stageCount, const uint8* panel,
	const beacon_splash_panel_geometry& geometry, uint32 background)
{
	const int32 bg[3] = { (int32)(background & 0xff),
		(int32)((background >> 8) & 0xff), (int32)((background >> 16) & 0xff) };
	const int32 kFull = 24, kNone = 64;
		// distance to the desktop colour: <= kFull moves fully, >= kNone stays

	for (uint32 stage = 0; stage < stageCount; stage++) {
		uint32 sourceLeft = iconsWidth * stage / stageCount;
		uint32 sourceRight = iconsWidth * (stage + 1) / stageCount;
		int32 screenLeft = geometry.iconsLeft + beacon_splash_icon_column_offset(
			geometry.iconSpacing, iconsWidth, stageCount, stage);
		for (uint32 band = 0; band < 2; band++) {
			for (uint32 row = 0; row < iconsBandHeight; row++) {
				int32 py = geometry.iconsTop + (int32)row - geometry.panelTop;
				if (py < 0 || py >= (int32)geometry.panelHeight)
					continue;
				uint8* line = icons
					+ ((size_t)(band * iconsBandHeight + row) * iconsWidth) * 3;
				for (uint32 sx = sourceLeft; sx < sourceRight; sx++) {
					int32 px = screenLeft + (int32)(sx - sourceLeft)
						- geometry.panelLeft;
					if (px < 0 || px >= (int32)geometry.panelWidth)
						continue;
					uint8* pixel = line + sx * 3;
					const uint8* under = panel
						+ ((size_t)py * geometry.panelWidth + px) * 3;
					int32 distance = 0;
					for (int c = 0; c < 3; c++) {
						int32 d = pixel[c] - bg[c];
						if (d < 0)
							d = -d;
						if (d > distance)
							distance = d;
					}
					if (distance >= kNone)
						continue;
					int32 weight = distance <= kFull ? 256
						: (kNone - distance) * 256 / (kNone - kFull);
					for (int c = 0; c < 3; c++) {
						int32 v = pixel[c] + (((under[c] - bg[c]) * weight) >> 8);
						pixel[c] = (uint8)(v < 0 ? 0 : (v > 255 ? 255 : v));
					}
				}
			}
		}
	}
}


#endif	/* KERNEL_BOOT_BEACON_SPLASH_PANEL_H */
