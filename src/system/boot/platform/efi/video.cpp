/*
 * Copyright 2016, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "video.h"

#include <stdlib.h>

#include <boot/kernel_args.h>
#include <boot/menu.h>
#include <boot/platform.h>
#include <boot/platform/generic/video.h>
#include <boot/stage2.h>
#include <boot/stdio.h>
#include <drivers/driver_settings.h>
#include <edid.h>
#include <util/list.h>

#include "efi_platform.h"
#include <efi/protocol/edid.h>
#include <efi/protocol/graphics-output.h>


//#define TRACE_VIDEO
#ifdef TRACE_VIDEO
#	define TRACE(x) dprintf x
#else
#	define TRACE(x) ;
#endif


struct video_mode {
	list_link	link;
	size_t		mode;
	size_t		width, height, bits_per_pixel, bytes_per_row;
};


static efi_guid sGraphicsOutputGuid = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
static efi_guid sEdidActiveGuid = EFI_EDID_ACTIVE_PROTOCOL_GUID;
static efi_graphics_output_protocol *sGraphicsOutput;
static efi_edid_protocol *sEdidActiveProtocol;
static size_t sGraphicsMode;
static struct list sModeList;
static uint32 sModeCount;
static bool sModeChosen;
static bool sSettingsLoaded;


static int
compare_video_modes(video_mode *a, video_mode *b)
{
	int compare = a->width - b->width;
	if (compare != 0)
		return compare;

	compare = a->height - b->height;
	if (compare != 0)
		return compare;

	return a->bits_per_pixel - b->bits_per_pixel;
}


static void
add_video_mode(video_mode *videoMode)
{
	video_mode *mode = NULL;
	while ((mode = (video_mode*)list_get_next_item(&sModeList, mode))
			!= NULL) {
		int compare = compare_video_modes(videoMode, mode);
		if (compare == 0) {
			// mode already exists
			return;
		}

		if (compare > 0)
			break;
	}

	list_insert_item_before(&sModeList, mode, videoMode);
	sModeCount++;
}


static video_mode*
closest_video_mode(uint32 width, uint32 height, uint32 depth)
{
	video_mode *bestMode = NULL;
	int64 bestDiff = 0;

	video_mode *mode = NULL;
	while ((mode = (video_mode*)list_get_next_item(&sModeList, mode)) != NULL) {
		if (mode->width > width) {
			// Only choose modes with a width less or equal than the searched
			// one; or else it might well be that the monitor cannot keep up.
			continue;
		}

		int64 diff = 2 * abs((int64)mode->width - width)
			+ abs((int64)mode->height - height)
			+ abs((int64)mode->bits_per_pixel - depth);

		if (bestMode == NULL || bestDiff > diff) {
			bestMode = mode;
			bestDiff = diff;
		}
	}

	return bestMode;
}


static void
get_mode_from_settings(void)
{
	if (sSettingsLoaded)
		return;

	void *handle = load_driver_settings("vesa");
	if (handle == NULL)
		return;

	const driver_settings *settings = get_driver_settings(handle);
	if (settings == NULL)
		goto out;

	sSettingsLoaded = true;

	for (int32 i = 0; i < settings->parameter_count; i++) {
		driver_parameter &parameter = settings->parameters[i];

		if (parameter.value_count < 3 || strcmp(parameter.name, "mode") != 0) continue;
		uint32 width = strtoul(parameter.values[0], NULL, 0);
		uint32 height = strtoul(parameter.values[1], NULL, 0);
		uint32 depth = strtoul(parameter.values[2], NULL, 0);

		// search mode that fits
		video_mode *mode = closest_video_mode(width, height, depth);
		if (mode != NULL) {
			sGraphicsMode = mode->mode;
			break;
		}
	}

out:
	unload_driver_settings(handle);
}


static int
depth_from_mode_info(efi_graphics_output_mode_information* info)
{
	if (info->PixelFormat == PixelRedGreenBlueReserved8BitPerColor) {
		return 32;
	} else if (info->PixelFormat == PixelBlueGreenRedReserved8BitPerColor) {
		// seen this in the wild, but acts like RGB, go figure...
		return 32;
	} else if (info->PixelFormat == PixelBitMask
		&& info->PixelInformation.RedMask == 0x3FF00000
		&& info->PixelInformation.GreenMask == 0x000FFC00
		&& info->PixelInformation.BlueMask == 0x000003FF
		&& info->PixelInformation.ReservedMask == 0xC0000000) {
		return 30;
	} else if (info->PixelFormat == PixelBitMask
		&& info->PixelInformation.RedMask == 0xFF0000
		&& info->PixelInformation.GreenMask == 0x00FF00
		&& info->PixelInformation.BlueMask == 0x0000FF
		&& info->PixelInformation.ReservedMask == 0) {
		return 24;
	} else if (info->PixelFormat == PixelBitMask
		&& info->PixelInformation.RedMask == 0xF800
		&& info->PixelInformation.GreenMask == 0x07E0
		&& info->PixelInformation.BlueMask == 0x001F
		&& info->PixelInformation.ReservedMask == 0) {
		return 16;
	}

	return -1;
}


#ifdef __riscv
#include "arch/riscv64/riscv_boot_logo.h"

extern "C" void beacon_flush_display_range(addr_t start, size_t size);


// Beacon: replace the firmware's boot logo with RISC-V International's
// official logo on Berkeley Blue as soon as the loader has video. Draws into
// the mode the firmware left active; the Beacon splash follows later.
static void
beacon_draw_riscv_screen(void)
{
	if (sGraphicsOutput == NULL || sGraphicsOutput->Mode == NULL
		|| sGraphicsOutput->Mode->Info == NULL)
		return;
	efi_graphics_output_mode_information* info = sGraphicsOutput->Mode->Info;
	bool bgr;
	if (info->PixelFormat == PixelBlueGreenRedReserved8BitPerColor)
		bgr = true;
	else if (info->PixelFormat == PixelRedGreenBlueReserved8BitPerColor)
		bgr = false;
	else
		return;

	uint32 width = info->HorizontalResolution;
	uint32 height = info->VerticalResolution;
	uint32 stride = info->PixelsPerScanLine;
	uint32* frameBuffer = (uint32*)(addr_t)(sGraphicsOutput->Mode->FrameBufferBase
		+ gFrameBufferAliasOffset);
	if (frameBuffer == NULL || width < kRiscvLogoWidth
		|| height < kRiscvLogoHeight)
		return;

	// U-Boot drew its logo through the cached memory port, so the L2 cache
	// may still hold dirty lines of the frame buffer. Drawing through the
	// uncached alias goes straight to DDR, and a later eviction of those
	// lines would write U-Boot's old pixels over ours (static during the
	// boot splash). Push them out first.
	beacon_flush_display_range((addr_t)sGraphicsOutput->Mode->FrameBufferBase,
		(size_t)stride * height * sizeof(uint32));

	auto pack = [bgr](const uint8* rgb) -> uint32 {
		return bgr ? ((uint32)rgb[0] << 16 | (uint32)rgb[1] << 8 | rgb[2])
			: ((uint32)rgb[2] << 16 | (uint32)rgb[1] << 8 | rgb[0]);
	};

	uint32 left = (width - kRiscvLogoWidth) / 2;
	uint32 top = (height - kRiscvLogoHeight) / 2;

	// Fill around the logo rectangle only: the runs below cover every pixel
	// of it. Painting it with the background first blanked the logo for a
	// moment whenever the screen was drawn again (a tear in the centre).
	uint32 background = pack(kRiscvLogoBackground);
	for (uint32 y = 0; y < height; y++) {
		uint32* row = frameBuffer + y * stride;
		bool logoRow = y >= top && y < top + kRiscvLogoHeight;
		for (uint32 x = 0; x < width; x++) {
			if (logoRow && x == left) {
				x += kRiscvLogoWidth - 1;
				continue;
			}
			row[x] = background;
		}
	}

	uint32 x = 0, y = 0;
	for (size_t i = 0; i + 1 < sizeof(kRiscvLogoRuns); i += 2) {
		uint32 color = pack(&kRiscvLogoPalette[kRiscvLogoRuns[i + 1] * 3]);
		for (uint32 n = kRiscvLogoRuns[i]; n > 0; n--) {
			frameBuffer[(top + y) * stride + left + x] = color;
			if (++x == kRiscvLogoWidth) {
				x = 0;
				if (++y == kRiscvLogoHeight)
					goto done;
			}
		}
	}
done:
	beacon_flush_display_range((addr_t)frameBuffer,
		(size_t)stride * height * sizeof(uint32));
}
#endif


extern "C" status_t
platform_init_video(void)
{
	list_init(&sModeList);

	// we don't support VESA modes
	gKernelArgs.vesa_modes = NULL;
	gKernelArgs.vesa_modes_size = 0;

	gKernelArgs.edid_info = NULL;

	// make a guess at the best video mode to use, and save the mode ID for switching to graphics
	// mode
	efi_status status = kBootServices->LocateProtocol(&sGraphicsOutputGuid, NULL,
		(void **)&sGraphicsOutput);
	if (sGraphicsOutput == NULL || status != EFI_SUCCESS) {
		dprintf("GOP protocol not found\n");
		gKernelArgs.frame_buffer.enabled = false;
		sGraphicsOutput = NULL;
		return B_ERROR;
	}

	size_t bestArea = 0;
	size_t bestDepth = 0;

	TRACE(("looking for best graphics mode...\n"));
	for (size_t mode = 0; mode < sGraphicsOutput->Mode->MaxMode; ++mode) {
		efi_graphics_output_mode_information *info = NULL;
		size_t size;
		sGraphicsOutput->QueryMode(sGraphicsOutput, mode, &size, &info);
		size_t area = info->HorizontalResolution * info->VerticalResolution;
		TRACE(("  mode: %lu\n", mode));
		TRACE(("  width: %u\n", info->HorizontalResolution));
		TRACE(("  height: %u\n", info->VerticalResolution));
		TRACE(("  area: %lu\n", area));

		int depth = depth_from_mode_info(info);
		if (depth == -1) {
			TRACE(("  pixel format: %x unsupported\n",
				info->PixelFormat));
			continue;
		}
		TRACE(("  depth: %lu\n", depth));

		video_mode *videoMode = (video_mode*)malloc(sizeof(struct video_mode));
		if (videoMode != NULL) {
			videoMode->mode = mode;
			videoMode->width = info->HorizontalResolution;
			videoMode->height = info->VerticalResolution;
			videoMode->bits_per_pixel = depth;
			videoMode->bytes_per_row = info->PixelsPerScanLine * ((depth + 7) / 8);
			add_video_mode(videoMode);
		}

		area *= depth;
		TRACE(("  area (w/depth): %lu\n", area));
		if (area >= bestArea) {
			TRACE(("selected new best mode: %lu\n", mode));
			bestArea = area;
			bestDepth = depth;
			sGraphicsMode = mode;
		}
	}

	if (bestArea == 0 || bestDepth == 0) {
		sGraphicsOutput = NULL;
		gKernelArgs.frame_buffer.enabled = false;
		return B_ERROR;
	}

	gKernelArgs.frame_buffer.enabled = true;
	sModeChosen = false;
	sSettingsLoaded = false;

#ifdef __riscv
	beacon_draw_riscv_screen();
#endif

	status = kBootServices->LocateProtocol(&sEdidActiveGuid, NULL, (void **)&sEdidActiveProtocol);
	if ((sEdidActiveProtocol != NULL) && (status == EFI_SUCCESS)
		&& (sEdidActiveProtocol->SizeOfEdid) != 0) {
		edid1_info* edid_info = (edid1_info*)kernel_args_malloc(sizeof(edid1_info));
		if (edid_info != NULL) {
			edid_decode(edid_info, (edid1_raw*)sEdidActiveProtocol->Edid);
			gKernelArgs.edid_info = edid_info;
		}
	}

	return B_OK;
}


uint64_t gFrameBufferAliasOffset = 0;


extern "C" void
platform_switch_to_logo(void)
{
	if (sGraphicsOutput == NULL || !gKernelArgs.frame_buffer.enabled)
		return;

	if (!sModeChosen)
		get_mode_from_settings();

#ifdef __riscv
	// Beacon: U-Boot's GOP SetMode() always clears the screen to black
	// through the cached port (gop_set_mode -> gop_blt_video_fill), even
	// when the mode does not change; U-Boot only has mode 0. That black
	// went over the RISC-V screen until it was drawn again, after the
	// splash images were decompressed: with splash v1 (865 KB of pixels,
	// was 181 KB) the gap became long enough to see as a tear. Only set
	// the mode when it really changes.
	bool modeChanged = sGraphicsOutput->Mode == NULL
		|| sGraphicsOutput->Mode->Mode != (uint32_t)sGraphicsMode;
	if (modeChanged)
		sGraphicsOutput->SetMode(sGraphicsOutput, sGraphicsMode);
#else
	sGraphicsOutput->SetMode(sGraphicsOutput, sGraphicsMode);
#endif
	gKernelArgs.frame_buffer.physical_buffer.start =
		sGraphicsOutput->Mode->FrameBufferBase + gFrameBufferAliasOffset;
	gKernelArgs.frame_buffer.physical_buffer.size =
		sGraphicsOutput->Mode->FrameBufferSize;
	gKernelArgs.frame_buffer.width = sGraphicsOutput->Mode->Info->HorizontalResolution;
	gKernelArgs.frame_buffer.height = sGraphicsOutput->Mode->Info->VerticalResolution;
	int depth = depth_from_mode_info(sGraphicsOutput->Mode->Info);
	gKernelArgs.frame_buffer.depth = depth;
	gKernelArgs.frame_buffer.bytes_per_row = sGraphicsOutput->Mode->Info->PixelsPerScanLine
			* ((depth + 7) / 8);

#ifdef __riscv
	// See beacon_draw_riscv_screen(): no dirty cached lines may linger over
	// the frame buffer once we draw through the uncached alias.
	beacon_flush_display_range(gKernelArgs.frame_buffer.physical_buffer.start,
		gKernelArgs.frame_buffer.physical_buffer.size);
#endif
#ifdef __riscv
	// Beacon: the firmware powers the display off at ExitBootServices and
	// arch_start turns it back on, which blanked the splash for seconds and
	// showed it twice. Keep the RISC-V screen up while the loader works and
	// draw the splash once, after the display is back (arch_start.cpp).
	// If the mode did change, the RISC-V screen is drawn again at once,
	// before the slow part (decompressing the splash images).
	if (modeChanged)
		beacon_draw_riscv_screen();
	video_set_splash_deferred(true);
	video_display_splash(gKernelArgs.frame_buffer.physical_buffer.start);
#else
	video_display_splash(gKernelArgs.frame_buffer.physical_buffer.start);
#endif
#ifdef __riscv
	beacon_flush_display_range(gKernelArgs.frame_buffer.physical_buffer.start,
		gKernelArgs.frame_buffer.physical_buffer.size);
#endif
}


bool
video_mode_hook(Menu *menu, MenuItem *item)
{
	Menu* submenu = item->Submenu();
	MenuItem* subitem = submenu->FindMarked();
	if (subitem != NULL) {
		sGraphicsMode = (size_t)subitem->Data();
		sModeChosen = true;
	}

	return true;
}


Menu*
video_mode_menu()
{
	Menu *menu = new(std::nothrow)Menu(CHOICE_MENU, "Select Video Mode");
	MenuItem *item;

	video_mode *mode = NULL;
	while ((mode = (video_mode*)list_get_next_item(&sModeList, mode)) != NULL) {
		char label[64];
		snprintf(label, sizeof(label), "%lux%lu %lu bit", mode->width,
			mode->height, mode->bits_per_pixel);

		menu->AddItem(item = new (std::nothrow)MenuItem(label));
		item->SetData((const void*)mode->mode);
		if (mode->mode == sGraphicsMode) {
			item->SetMarked(true);
			item->Select(true);
		}
	}

	menu->AddSeparatorItem();
	menu->AddItem(item = new(std::nothrow)MenuItem("Return to main menu"));
	item->SetType(MENU_ITEM_NO_CHOICE);

	return menu;
}


extern "C" void
platform_blit4(addr_t frameBuffer, const uint8 *data,
	uint16 width, uint16 height, uint16 imageWidth,
	uint16 left, uint16 top)
{
	panic("platform_blit4 unsupported");
	return;
}


extern "C" void
platform_set_palette(const uint8 *palette)
{
	panic("platform_set_palette unsupported");
	return;
}
