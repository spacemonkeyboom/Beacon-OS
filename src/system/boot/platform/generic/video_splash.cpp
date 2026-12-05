/*
 * Copyright 2004-2009, Axel Dörfler, axeld@pinc-software.de.
 * Copyright 2008, Stephan Aßmus <superstippi@gmx.de>
 * Copyright 2008, Philippe Saint-Pierre <stpere@gmail.com>
 * Distributed under the terms of the MIT License.
 *
 * Beacon changes (background fill, deferred splash, cached splash panel):
 * Copyright 2026, Beacon project, MIT License.
 */


#include <arch/cpu.h>
#include <boot/stage2.h>
#include <boot/platform.h>
#include <boot/menu.h>
#include <boot/kernel_args.h>
#include <boot/platform/generic/video.h>
#include <boot/platform/generic/video_blitter.h>

#include <boot/images.h>
#include <boot/beacon_splash_panel.h>
#include <boot/platform/generic/video_splash.h>

#include <boot_splash.h>

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <zlib.h>


//#define TRACE_VIDEO
#ifdef TRACE_VIDEO
#	define TRACE(x) dprintf x
#else
#	define TRACE(x) ;
#endif


static status_t
uncompress(const uint8 compressed[], unsigned int compressedSize,
	uint8* uncompressed, unsigned int uncompressedSize)
{
	if (compressedSize == 0 || uncompressedSize == 0)
		return B_BAD_VALUE;

	// prepare zlib stream
	z_stream zStream = {
		(Bytef*)compressed,		// next_in
		compressedSize,			// avail_in
		0,						// total_in
		(Bytef*)uncompressed,	// next_out
		uncompressedSize,		// avail_out
		0,						// total_out
		0,						// msg
		0,						// state
		Z_NULL,					// zalloc (kernel_args_malloc?)
		Z_NULL,					// zfree (kernel_args_free?)
		Z_NULL,					// opaque
		0,						// data_type
		0,						// adler
		0						// reserved
	};

	int zlibError = inflateInit(&zStream);
	if (zlibError != Z_OK)
		return B_ERROR;	// TODO: translate zlibError

	// inflate
	status_t status = B_OK;
	zlibError = inflate(&zStream, Z_FINISH);
	if (zlibError != Z_STREAM_END) {
		if (zlibError == Z_OK)
			status = B_BUFFER_OVERFLOW;
		else
			status = B_ERROR;	// TODO: translate zlibError
	}

	// clean up
	zlibError = inflateEnd(&zStream);
	if (zlibError != Z_OK && status == B_OK)
		status = B_ERROR;	// TODO: translate zlibError

	if (status == B_OK && zStream.total_out != uncompressedSize)
		status = B_ERROR;

	return status;
}


extern "C" void
video_blit_image(addr_t frameBuffer, const uint8 *data,
	uint16 width, uint16 height, uint16 imageWidth, uint16 left, uint16 top)
{
	if (gKernelArgs.frame_buffer.depth == 4) {
		// call platform specific code since it's really platform-specific.
		platform_blit4(frameBuffer, data, width, height,
			imageWidth, left, top);
	} else {
		BlitParameters params;
		params.from = data;
		params.fromWidth = imageWidth;
		params.fromLeft = params.fromTop = 0;
		params.fromRight = width;
		params.fromBottom = height;
		params.to = (uint8*)frameBuffer;
		params.toBytesPerRow = gKernelArgs.frame_buffer.bytes_per_row;
		params.toLeft = left;
		params.toTop = top;
		blit(params, gKernelArgs.frame_buffer.depth);
	}
}


// Beacon: the splash v1 art sits on a flat desktop colour that the splash
// header defines (data/artwork/beacon/splash_v1); a header without one keeps
// Haiku's black screen.
#ifdef BEACON_SPLASH_BACKGROUND_RGB
static const uint32 kBeaconSplashBackground = BEACON_SPLASH_BACKGROUND_RGB;
#else
static const uint32 kBeaconSplashBackground = 0;
#endif


static void
beacon_fill_splash_background(addr_t frameBuffer)
{
	if (kBeaconSplashBackground == 0)
		return;
	uint32 rowBytes = gKernelArgs.frame_buffer.bytes_per_row;
	uint32 width = gKernelArgs.frame_buffer.width;
	uint32 rows = gKernelArgs.frame_buffer.height;
	uint8 r = (kBeaconSplashBackground >> 16) & 0xff;
	uint8 g = (kBeaconSplashBackground >> 8) & 0xff;
	uint8 b = kBeaconSplashBackground & 0xff;
	for (uint32 y = 0; y < rows; y++) {
		uint8* row = (uint8*)(frameBuffer + y * rowBytes);
		switch (gKernelArgs.frame_buffer.depth) {
			case 32:
				for (uint32 x = 0; x < width; x++)
					((uint32*)row)[x] = kBeaconSplashBackground;
				break;
			case 24:
				for (uint32 x = 0; x < width; x++) {
					row[x * 3] = b;
					row[x * 3 + 1] = g;
					row[x * 3 + 2] = r;
				}
				break;
#ifdef BEACON_SPLASH_BACKGROUND_INDEX
			case 8:
				for (uint32 x = 0; x < width; x++)
					row[x] = BEACON_SPLASH_BACKGROUND_INDEX;
				break;
#endif
			default:
				// 15/16 bit: stay black
				return;
		}
	}
}


// #pragma mark - Beacon: cached splash panel


/*!	The cached panel (docs/beacon/SPLASH.md): a "System Starting" window that
	a userland tool rendered with the user's decorator, window tab colour and
	UI font. NULL: draw the built-in panel. Kept as 24-bit B,G,R composited
	over the desktop colour, in the loader heap (never in kernel_args).
*/
static uint8* sBeaconPanel;
static beacon_splash_panel_geometry sBeaconPanelGeometry;


static bool
beacon_read_fully(int fd, void* buffer, size_t size)
{
	uint8* to = (uint8*)buffer;
	while (size > 0) {
		ssize_t bytesRead = read(fd, to, size);
		if (bytesRead <= 0)
			return false;
		to += bytesRead;
		size -= bytesRead;
	}
	return true;
}


static void
beacon_free_panel_cache()
{
	free(sBeaconPanel);
	sBeaconPanel = NULL;
}


/*!	Reads panel.bsp from the boot volume. Any problem (no file, wrong magic,
	version or size, short read, no memory, a frame buffer depth we cannot
	convert to, a panel or icon row that does not fit on the screen) leaves
	sBeaconPanel NULL, and the built-in panel is drawn as before.
*/
static void
beacon_load_panel_cache()
{
	beacon_free_panel_cache();

	switch (gKernelArgs.frame_buffer.depth) {
		case 15:
		case 16:
		case 24:
		case 32:
			break;
		default:
			// 4/8 bit: the built-in palette images only
			return;
	}

	int fd = open(BEACON_SPLASH_PANEL_PATH, O_RDONLY);
	if (fd < 0)
		return;

	uint8 header[BEACON_SPLASH_PANEL_HEADER_SIZE];
	struct stat st;
	beacon_splash_panel_geometry geometry;
	uint8* panel = NULL;
	uint8* chunk = NULL;
	status_t status = B_ERROR;

	if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode)
		&& beacon_read_fully(fd, header, sizeof(header))) {
		status = beacon_splash_panel_check(header, st.st_size,
			gKernelArgs.frame_buffer.width, gKernelArgs.frame_buffer.height,
			kSplashIconsWidth, kSplashIconsHeight / 2, BOOT_SPLASH_STAGE_MAX,
			geometry);
	}

	if (status == B_OK) {
		// convert while reading, a few rows at a time (<= 128 KB)
		uint32 width = geometry.panelWidth;
		uint32 rows = geometry.panelHeight;
		uint32 stride = width * 4;
		uint32 chunkRows = 32;
		panel = (uint8*)malloc((size_t)width * rows * 3);
		chunk = (uint8*)malloc((size_t)stride * chunkRows);
		if (panel == NULL || chunk == NULL)
			status = B_NO_MEMORY;
		for (uint32 y = 0; status == B_OK && y < rows; y += chunkRows) {
			uint32 count = min_c(chunkRows, rows - y);
			if (!beacon_read_fully(fd, chunk, (size_t)stride * count)) {
				status = B_IO_ERROR;
				break;
			}
			for (uint32 i = 0; i < count; i++) {
				beacon_splash_panel_row_to_bgr(chunk + (size_t)stride * i,
					panel + (size_t)(y + i) * width * 3, width,
					kBeaconSplashBackground);
			}
		}
	}

	free(chunk);
	close(fd);

	if (status != B_OK) {
		dprintf("splash: %s not used (0x%" B_PRIx32 "), built-in panel\n",
			BEACON_SPLASH_PANEL_PATH, (uint32)status);
		free(panel);
		return;
	}

	sBeaconPanel = panel;
	sBeaconPanelGeometry = geometry;
	dprintf("splash: cached panel %" B_PRIu32 "x%" B_PRIu32 " at %" B_PRId32
		",%" B_PRId32 ", icons at %" B_PRId32 ",%" B_PRId32 "\n",
		geometry.panelWidth, geometry.panelHeight, geometry.panelLeft,
		geometry.panelTop, geometry.iconsLeft, geometry.iconsTop);
}


/*!	With a cached panel: lets the icon background blend into the panel and
	tells the kernel where the icons are. \a icons is the 24-bit image with
	both bands (gKernelArgs.boot_splash). On failure the cached panel is
	dropped, so the caller draws the built-in splash instead.
*/
static void
beacon_attach_panel_cache(uint8* icons)
{
	if (sBeaconPanel == NULL)
		return;

	boot_splash_panel_info* info = (boot_splash_panel_info*)
		kernel_args_malloc(sizeof(boot_splash_panel_info));
	if (info == NULL) {
		beacon_free_panel_cache();
		return;
	}

	beacon_splash_merge_icons(icons, kSplashIconsWidth, kSplashIconsHeight / 2,
		BOOT_SPLASH_STAGE_MAX, sBeaconPanel, sBeaconPanelGeometry,
		kBeaconSplashBackground);

	info->version = BOOT_SPLASH_PANEL_INFO_VERSION;
	info->panel_left = sBeaconPanelGeometry.panelLeft;
	info->panel_top = sBeaconPanelGeometry.panelTop;
	info->panel_width = sBeaconPanelGeometry.panelWidth;
	info->panel_height = sBeaconPanelGeometry.panelHeight;
	info->icons_left = sBeaconPanelGeometry.iconsLeft;
	info->icons_top = sBeaconPanelGeometry.iconsTop;
	info->icon_spacing = sBeaconPanelGeometry.iconSpacing;
	gKernelArgs.boot_splash_panel = info;
}


/*!	Draws the cached panel and the given icon band (the unlit one) at the
	cached positions. */
static void
beacon_draw_panel_cache(addr_t frameBuffer, const uint8* iconBand)
{
	const beacon_splash_panel_geometry& g = sBeaconPanelGeometry;
	video_blit_image(frameBuffer, sBeaconPanel, g.panelWidth, g.panelHeight,
		g.panelWidth, g.panelLeft, g.panelTop);

	for (uint32 stage = 0; stage < BOOT_SPLASH_STAGE_MAX; stage++) {
		uint32 left = kSplashIconsWidth * stage / BOOT_SPLASH_STAGE_MAX;
		uint32 right = kSplashIconsWidth * (stage + 1) / BOOT_SPLASH_STAGE_MAX;
		BlitParameters params;
		params.from = iconBand;
		params.fromWidth = kSplashIconsWidth;
		params.fromLeft = left;
		params.fromTop = 0;
		params.fromRight = right;
		params.fromBottom = kSplashIconsHeight / 2;
		params.to = (uint8*)frameBuffer;
		params.toBytesPerRow = gKernelArgs.frame_buffer.bytes_per_row;
		params.toLeft = g.iconsLeft + beacon_splash_icon_column_offset(
			g.iconSpacing, kSplashIconsWidth, BOOT_SPLASH_STAGE_MAX, stage);
		params.toTop = g.iconsTop;
		blit(params, gKernelArgs.frame_buffer.depth);
	}
}


// Beacon: deferred splash (see video.h)
static bool gBeaconSplashDeferred;
static uint8* gBeaconDeferredLogo;
static const uint8* gBeaconDeferredIcons;


static status_t
beacon_prepare_deferred_splash()
{
	bool indexed = gKernelArgs.frame_buffer.depth == 8;
	unsigned int bpp = indexed ? 1 : 3;

	unsigned int size = kSplashIconsWidth * kSplashIconsHeight * bpp;
	gKernelArgs.boot_splash = (uint8*)kernel_args_malloc(size);
	if (gKernelArgs.boot_splash == NULL)
		return B_NO_MEMORY;
	if (indexed) {
		platform_set_palette(k8BitPalette);
		uncompress(kSplashIcons8BitCompressedImage,
			sizeof(kSplashIcons8BitCompressedImage), gKernelArgs.boot_splash,
			size);
	} else {
		uncompress(kSplashIcons24BitCompressedImage,
			sizeof(kSplashIcons24BitCompressedImage), gKernelArgs.boot_splash,
			size);
	}
	gBeaconDeferredIcons = gKernelArgs.boot_splash
		+ kSplashIconsWidth * (kSplashIconsHeight / 2) * bpp;

	// Beacon: the user's own panel, if there is a valid cache. With one, the
	// built-in logo is not needed: skip decompressing it, so the loader
	// spends no more time before the splash than it did without the cache
	// (the RISC-V screen stays up meanwhile, see efi/video.cpp).
	if (!indexed) {
		beacon_load_panel_cache();
		beacon_attach_panel_cache(gKernelArgs.boot_splash);
		if (sBeaconPanel != NULL)
			return B_OK;
	}

	size = kSplashLogoWidth * kSplashLogoHeight * bpp;
	gBeaconDeferredLogo = (uint8*)malloc(size);
	if (gBeaconDeferredLogo == NULL)
		return B_NO_MEMORY;
	if (indexed) {
		uncompress(kSplashLogo8BitCompressedImage,
			sizeof(kSplashLogo8BitCompressedImage), gBeaconDeferredLogo, size);
	} else {
		uncompress(kSplashLogo24BitCompressedImage,
			sizeof(kSplashLogo24BitCompressedImage), gBeaconDeferredLogo, size);
	}
	return B_OK;
}


/*!	Fills the screen with the splash desktop colour except inside the two
	given rectangles (left, top, width, height), which are drawn right
	after. Pre-filling them would blank the middle of the screen (the RISC-V
	screen) for a moment before the panel arrives: a visible tear.
*/
static void
beacon_fill_background_except(addr_t frameBuffer, const int32 holes[2][4])
{
	uint32 rowBytes = gKernelArgs.frame_buffer.bytes_per_row;
	uint32 rows = gKernelArgs.frame_buffer.height;
	int32 columns = (int32)(rowBytes / 4);
	for (uint32 y = 0; y < rows; y++) {
		uint32* row = (uint32*)(frameBuffer + y * rowBytes);
		int32 skipFrom[2], skipTo[2];
		for (int i = 0; i < 2; i++) {
			skipFrom[i] = skipTo[i] = 0;
			if ((int32)y >= holes[i][1] && (int32)y < holes[i][1] + holes[i][3]) {
				skipFrom[i] = holes[i][0];
				skipTo[i] = holes[i][0] + holes[i][2];
			}
		}
		for (int32 x = 0; x < columns; x++) {
			if ((x >= skipFrom[0] && x < skipTo[0])
				|| (x >= skipFrom[1] && x < skipTo[1]))
				continue;
			row[x] = kBeaconSplashBackground;
		}
	}
}


extern "C" void
video_set_splash_deferred(bool deferred)
{
	gBeaconSplashDeferred = deferred;
}


extern "C" void
video_draw_deferred_splash(addr_t frameBuffer)
{
	if (gBeaconDeferredIcons == NULL
		|| (gBeaconDeferredLogo == NULL && sBeaconPanel == NULL))
		return;
	int32 holes[2][4];
	if (sBeaconPanel != NULL) {
		const beacon_splash_panel_geometry& g = sBeaconPanelGeometry;
		int32 lastLeft = kSplashIconsWidth * (BOOT_SPLASH_STAGE_MAX - 1)
			/ BOOT_SPLASH_STAGE_MAX;
		holes[0][0] = g.panelLeft;
		holes[0][1] = g.panelTop;
		holes[0][2] = g.panelWidth;
		holes[0][3] = g.panelHeight;
		holes[1][0] = g.iconsLeft;
		holes[1][1] = g.iconsTop;
		holes[1][2] = beacon_splash_icon_column_offset(g.iconSpacing,
			kSplashIconsWidth, BOOT_SPLASH_STAGE_MAX, BOOT_SPLASH_STAGE_MAX - 1)
			+ (kSplashIconsWidth - lastLeft);
		holes[1][3] = kSplashIconsHeight / 2;
		beacon_fill_background_except(frameBuffer, holes);
		beacon_draw_panel_cache(frameBuffer, gBeaconDeferredIcons);
		return;
	}
	int logoWidth, logoHeight, logoX, logoY;
	compute_splash_logo_placement(gKernelArgs.frame_buffer.width,
		gKernelArgs.frame_buffer.height, logoWidth, logoHeight, logoX, logoY);
	int iconsWidth, iconsHeight, iconsX, iconsY;
	compute_splash_icons_placement(gKernelArgs.frame_buffer.width,
		gKernelArgs.frame_buffer.height, iconsWidth, iconsHeight, iconsX,
		iconsY);
	holes[0][0] = logoX;
	holes[0][1] = logoY;
	holes[0][2] = logoWidth;
	holes[0][3] = logoHeight;
	holes[1][0] = iconsX;
	holes[1][1] = iconsY;
	holes[1][2] = iconsWidth;
	holes[1][3] = iconsHeight;
	beacon_fill_background_except(frameBuffer, holes);
	video_blit_image(frameBuffer, gBeaconDeferredLogo, logoWidth, logoHeight,
		kSplashLogoWidth, logoX, logoY);
	video_blit_image(frameBuffer, gBeaconDeferredIcons, iconsWidth,
		iconsHeight, kSplashIconsWidth, iconsX, iconsY);
}


extern "C" status_t
video_display_splash(addr_t frameBuffer)
{
	if (!gKernelArgs.frame_buffer.enabled)
		return B_NO_INIT;
	if (gBeaconSplashDeferred)
		return beacon_prepare_deferred_splash();

	addr_t pos = 0;
	// Limit area to clear to estimated screen area
	// UEFI can happily report a >256M framebuffer
	addr_t size = min_c(gKernelArgs.frame_buffer.width
			* gKernelArgs.frame_buffer.height * 4u,
		gKernelArgs.frame_buffer.physical_buffer.size);

	if (size >= 64) {
		// Align writes
		for (addr_t align = (8 - (frameBuffer & 7)) & 7; pos < align; pos++)
			*(char*)(frameBuffer + pos) = 0;
		// Write eight bytes, many many times, but not too many
		for (addr_t alignSize = size - 8; pos < alignSize; pos +=8) {
			*(uint32*)(frameBuffer + pos) = 0;
			*(uint32*)(frameBuffer + pos + 4) = 0;
		}
	}
	// Write a few bytes more
	for (; pos < size; pos++)
		*(char*)(frameBuffer + pos) = 0;
	beacon_fill_splash_background(frameBuffer);

	// Beacon: the user's own panel, if there is a valid cache
	beacon_load_panel_cache();
	if (sBeaconPanel != NULL) {
		unsigned int size = kSplashIconsWidth * kSplashIconsHeight * 3;
		gKernelArgs.boot_splash = (uint8*)kernel_args_malloc(size);
		if (gKernelArgs.boot_splash != NULL
			&& uncompress(kSplashIcons24BitCompressedImage,
				sizeof(kSplashIcons24BitCompressedImage),
				gKernelArgs.boot_splash, size) == B_OK) {
			beacon_attach_panel_cache(gKernelArgs.boot_splash);
		} else
			beacon_free_panel_cache();
		if (sBeaconPanel != NULL) {
			beacon_draw_panel_cache(frameBuffer, gKernelArgs.boot_splash
				+ kSplashIconsWidth * (kSplashIconsHeight / 2) * 3);
			beacon_free_panel_cache();
			return B_OK;
		}
		if (gKernelArgs.boot_splash != NULL) {
			kernel_args_free(gKernelArgs.boot_splash);
			gKernelArgs.boot_splash = NULL;
		}
	}

	uint8* uncompressedLogo = NULL;
	unsigned int uncompressedSize = kSplashLogoWidth * kSplashLogoHeight;
	switch (gKernelArgs.frame_buffer.depth) {
		case 8:
			platform_set_palette(k8BitPalette);
			uncompressedLogo = (uint8*)malloc(uncompressedSize);
			if (uncompressedLogo == NULL)
				return B_NO_MEMORY;

			uncompress(kSplashLogo8BitCompressedImage,
				sizeof(kSplashLogo8BitCompressedImage), uncompressedLogo,
				uncompressedSize);
		break;
		default: // 24 bits is assumed here
			uncompressedSize *= 3;
			uncompressedLogo = (uint8*)malloc(uncompressedSize);
			if (uncompressedLogo == NULL)
				return B_NO_MEMORY;

			uncompress(kSplashLogo24BitCompressedImage,
				sizeof(kSplashLogo24BitCompressedImage), uncompressedLogo,
				uncompressedSize);
		break;
	}

	// TODO: support 4-bit indexed version of the images!

	// render splash logo
	int width, height, x, y;
	compute_splash_logo_placement(gKernelArgs.frame_buffer.width, gKernelArgs.frame_buffer.height,
		width, height, x, y);
	video_blit_image(frameBuffer, uncompressedLogo, width, height,
		kSplashLogoWidth, x, y);

	free(uncompressedLogo);

	const uint8* lowerHalfIconImage;
	uncompressedSize = kSplashIconsWidth * kSplashIconsHeight;
	const uint16 iconsHalfHeight = kSplashIconsHeight / 2;
	switch (gKernelArgs.frame_buffer.depth) {
		case 8:
			// pointer into the lower half of the icons image data
			gKernelArgs.boot_splash
				= (uint8*)kernel_args_malloc(uncompressedSize);
			if (gKernelArgs.boot_splash == NULL)
				return B_NO_MEMORY;
			uncompress(kSplashIcons8BitCompressedImage,
				sizeof(kSplashIcons8BitCompressedImage),
				gKernelArgs.boot_splash, uncompressedSize);
			lowerHalfIconImage = (uint8 *)gKernelArgs.boot_splash
				+ (kSplashIconsWidth * iconsHalfHeight);
		break;
		default:	// 24bits is assumed here
			uncompressedSize *= 3;
			// pointer into the lower half of the icons image data
			gKernelArgs.boot_splash
				= (uint8*)kernel_args_malloc(uncompressedSize);
			if (gKernelArgs.boot_splash == NULL)
				return B_NO_MEMORY;
			uncompress(kSplashIcons24BitCompressedImage,
				sizeof(kSplashIcons24BitCompressedImage),
				gKernelArgs.boot_splash, uncompressedSize);
			lowerHalfIconImage = (uint8 *)gKernelArgs.boot_splash
				+ (kSplashIconsWidth * iconsHalfHeight) * 3;
		break;
	}

	// render initial (grayed out) icons
	// the grayed out version is the lower half of the icons image
	compute_splash_icons_placement(gKernelArgs.frame_buffer.width, gKernelArgs.frame_buffer.height,
		width, height, x, y);

	video_blit_image(frameBuffer, lowerHalfIconImage, width, height,
		kSplashIconsWidth, x, y);
	return B_OK;
}
