/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, The Beacon Project.
 *
 * video_overlay_test: drives any Beacon hardware video layer through the
 * SoC-neutral contract (video_overlay_ioctl.h): saturn_overlay on the K1
 * (Orange Pi RV2, Milk-V Jupiter), dc8200_overlay on the JH7110. Derived
 * from dc8200_overlay_test (Beacon, MIT).
 *
 *   video_overlay_test info
 *   video_overlay_test show [options]
 *   video_overlay_test stream [options]
 *   video_overlay_test capture             (reads the capture device)
 *   video_overlay_test regs OFFSET [COUNT]  saturn_overlay: read DPU registers
 *   video_overlay_test regs OFFSET = V...   saturn_overlay: write (needs
 *                                          "debug_writes true" in its
 *                                          settings; commit: regs 0x56c = 1)
 *   (regs uses the capture device, so it works while show/stream runs)
 *
 * show options:
 *   --format nv12|i420|yuy2|xrgb   (default nv12)
 *   --size WxH                     source size (default 640x360)
 *   --pos X,Y                      on-screen top left (default 100,100)
 *   --dst WxH                      on-screen size (default = source; else
 *                                  the hardware scaler is used)
 *   --file PATH                    raw picture in the driver layout
 *                                  (NV12: Y then CbCr; I420: Y, Cb, Cr;
 *                                  stride --bpr) instead of colour bars
 *   --bpr N                        luma stride (default: width rounded
 *                                  up to 64, x2 for yuy2, x4 for xrgb)
 *   --bt601                        BT.601 matrix (default BT.709)
 *   --keyed                        overlay under the desktop, shown
 *                                  through a key-coloured window
 *   --seconds N                    how long to show it (default 10)
 *
 * stream options (moving picture through ALLOC / CONFIGURE / FLIP, the
 * path a video player uses; prints copy and flip cost):
 *   --size WxH  --pos X,Y  --dst WxH  --keyed  --seconds N  --bt601
 *   --format i420|nv12             buffer format (default i420)
 *   --crop1088                     decoder layout: ALLOC height + 8 lines
 *                                  of magenta padding, CONFIGURE crops it
 *                                  away (1920x1080 -> 1920x1088 buffers);
 *                                  any magenta line at the bottom = fail
 *   --wait                         WAIT_FLIP after every FLIP (prints the
 *                                  latch method and frame period)
 *   --fps N                        frames per second (default 30)
 *   --buffers N                    1..4 (default 3)
 *   --file PATH                    raw I420 frames, tightly packed
 *                                  (ffmpeg -pix_fmt yuv420p -f rawvideo),
 *                                  looped; default: scrolling bars
 *   --moving                       also move the rectangle every frame
 *
 * The overlay disappears when this program exits (the driver ties it
 * to the open file descriptor), so Ctrl+C is always a way out.
 */


#include <Application.h>
#include <View.h>
#include <Window.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <OS.h>

#include <video_overlay_ioctl.h>

#include "saturn_overlay_debug.h"


static const uint32 kKeyColor = 0x005000;	// app_server Overlay default
											// (0, 80, 0)


static int
open_device()
{
	int fd = open(VIDEO_OVERLAY_DEVICE, O_RDWR);
	if (fd < 0 && errno == ENOENT) {
		// images before the generic name (JH7110 only)
		fd = open(VIDEO_OVERLAY_DC8200_DEVICE, O_RDWR);
		if (fd >= 0)
			printf("(using %s)\n", VIDEO_OVERLAY_DC8200_DEVICE);
	}
	if (fd < 0) {
		fprintf(stderr, "open %s: %s\n", VIDEO_OVERLAY_DEVICE,
			strerror(errno));
	}
	return fd;
}


static int
do_info()
{
	int fd = open_device();
	if (fd < 0)
		return 1;
	video_overlay_info info;
	memset(&info, 0, sizeof(info));
	if (ioctl(fd, VIDEO_OVERLAY_GET_INFO, &info, sizeof(info)) != 0) {
		fprintf(stderr, "GET_INFO: %s\n", strerror(errno));
		close(fd);
		return 1;
	}
	const char* driver = info.driver == VIDEO_OVERLAY_DRIVER_SATURN
		? "saturn_overlay (SpacemiT K1 Saturn DPU)"
		: info.driver == VIDEO_OVERLAY_DRIVER_DC8200 || info.driver == 0
		? "dc8200_overlay (JH7110 DC8200)" : "unknown";
	printf("driver %s, contract version %u\n", driver,
		(unsigned)info.version);
	if (info.driver == 0) {
		// 0.7 dc8200 driver: capability block not filled in
		info.max_width = 1920;
		info.max_height = 1088;
		info.max_downscale = 3;
		info.max_upscale = 10;
		info.src_x_align_yuv420 = 128;
		info.src_x_align_packed = 32;
		info.caps = VIDEO_OVERLAY_CAP_SCANOUT | VIDEO_OVERLAY_CAP_KEY_RANGE
			| VIDEO_OVERLAY_CAP_CAPTURE | VIDEO_OVERLAY_CAP_WAIT_FLIP;
	}
	printf("limits: %ux%u, scale 1/%ux..%ux, src_x align %u (4:2:0) / %u "
		"(packed); caps%s%s%s%s\n", info.max_width, info.max_height,
		info.max_downscale, info.max_upscale, info.src_x_align_yuv420,
		info.src_x_align_packed,
		(info.caps & VIDEO_OVERLAY_CAP_SCANOUT) ? " scanout" : "",
		(info.caps & VIDEO_OVERLAY_CAP_KEY_RANGE) ? " key-range" : "",
		(info.caps & VIDEO_OVERLAY_CAP_CAPTURE) ? " capture" : "",
		(info.caps & VIDEO_OVERLAY_CAP_WAIT_FLIP) ? " wait-flip" : "");
	printf("display %u x %u (total %u x %u), frame period %u us\n",
		(unsigned)(info.display_h & 0xffff), (unsigned)(info.display_v & 0xffff),
		(unsigned)(info.display_h >> 16), (unsigned)(info.display_v >> 16),
		(unsigned)info.frame_period);
	printf("boot frame buffer %#llx; desktop layer address %#x stride %#x "
		"config %#x %#x\n", (unsigned long long)info.boot_frame_buffer,
		(unsigned)info.hw_primary_address, (unsigned)info.hw_primary_stride,
		(unsigned)info.hw_primary_config,
		(unsigned)info.hw_primary_config_ex);
	printf("video layer config %#x %#x, crop %#x..%#x, address %#x\n",
		(unsigned)info.hw_overlay_config, (unsigned)info.hw_overlay_config_ex,
		(unsigned)info.hw_overlay_top_left,
		(unsigned)info.hw_overlay_bottom_right,
		(unsigned)info.hw_overlay_address);
	printf("hw: revision %#x chip %#x power %#x panel/commit %#x, underflow "
		"%#x\n", (unsigned)info.hw_revision, (unsigned)info.hw_chip_id,
		(unsigned)info.hw_power, (unsigned)info.hw_panel_config_ex,
		(unsigned)info.hw_underflow);
	if (info.driver == VIDEO_OVERLAY_DRIVER_SATURN)
		printf("vsync interrupts so far: %u\n", (unsigned)info.reserved[0]);
	printf("overlay visible: %s\n", info.overlay_visible ? "yes" : "no");
	close(fd);
	return 0;
}


// #pragma mark - picture


struct ycc {
	uint8 y, cb, cr;
};


static ycc
to_ycc(uint8 r, uint8 g, uint8 b, bool bt601)
{
	double kr = bt601 ? 0.299 : 0.2126;
	double kb = bt601 ? 0.114 : 0.0722;
	double kg = 1.0 - kr - kb;
	double y = kr * r + kg * g + kb * b;
	double cb = (b - y) / (2.0 * (1.0 - kb));
	double cr = (r - y) / (2.0 * (1.0 - kr));
	ycc out;
	out.y = (uint8)(16.5 + y * 219.0 / 255.0);
	out.cb = (uint8)(128.5 + cb * 224.0 / 255.0);
	out.cr = (uint8)(128.5 + cr * 224.0 / 255.0);
	return out;
}


// Eight colour bars over the top 3/4, a grey ramp at the bottom.
static void
pattern_rgb(uint32 x, uint32 y, uint32 w, uint32 h, uint8& r, uint8& g,
	uint8& b)
{
	if (y >= h * 3 / 4) {
		r = g = b = (uint8)(x * 255 / (w - 1));
		return;
	}
	static const uint8 kBars[8][3] = {
		{ 255, 255, 255 }, { 255, 255, 0 }, { 0, 255, 255 }, { 0, 255, 0 },
		{ 255, 0, 255 }, { 255, 0, 0 }, { 0, 0, 255 }, { 0, 0, 0 },
	};
	uint32 bar = x * 8 / w;
	r = kBars[bar][0];
	g = kBars[bar][1];
	b = kBars[bar][2];
}


static size_t
picture_size(uint32 format, uint32 bpr, uint32 h)
{
	switch (format) {
		case VIDEO_OVERLAY_FMT_NV12:
		case VIDEO_OVERLAY_FMT_I420:
			return (size_t)bpr * h + (size_t)bpr * (h / 2);
		default:
			return (size_t)bpr * h;
	}
}


static void
fill_pattern(uint8* p, uint32 format, uint32 w, uint32 h, uint32 bpr,
	bool bt601)
{
	uint8 r, g, b;
	switch (format) {
		case VIDEO_OVERLAY_FMT_XRGB:
			for (uint32 y = 0; y < h; y++) {
				uint8* row = p + (size_t)y * bpr;
				for (uint32 x = 0; x < w; x++) {
					pattern_rgb(x, y, w, h, r, g, b);
					row[x * 4 + 0] = b;
					row[x * 4 + 1] = g;
					row[x * 4 + 2] = r;
					row[x * 4 + 3] = 255;
				}
			}
			break;
		case VIDEO_OVERLAY_FMT_YUY2:
			for (uint32 y = 0; y < h; y++) {
				uint8* row = p + (size_t)y * bpr;
				for (uint32 x = 0; x < w; x += 2) {
					pattern_rgb(x, y, w, h, r, g, b);
					ycc a = to_ycc(r, g, b, bt601);
					pattern_rgb(x + 1, y, w, h, r, g, b);
					ycc c = to_ycc(r, g, b, bt601);
					row[x * 2 + 0] = a.y;
					row[x * 2 + 1] = a.cb;
					row[x * 2 + 2] = c.y;
					row[x * 2 + 3] = a.cr;
				}
			}
			break;
		case VIDEO_OVERLAY_FMT_NV12:
		case VIDEO_OVERLAY_FMT_I420:
		{
			uint8* luma = p;
			uint8* chroma = p + (size_t)bpr * h;
			uint8* cr = chroma + (size_t)(bpr / 2) * (h / 2);
			for (uint32 y = 0; y < h; y++) {
				for (uint32 x = 0; x < w; x++) {
					pattern_rgb(x, y, w, h, r, g, b);
					ycc v = to_ycc(r, g, b, bt601);
					luma[(size_t)y * bpr + x] = v.y;
					if ((x & 1) || (y & 1))
						continue;
					if (format == VIDEO_OVERLAY_FMT_NV12) {
						uint8* c = chroma + (size_t)(y / 2) * bpr + x;
						c[0] = v.cb;
						c[1] = v.cr;
					} else {
						size_t at = (size_t)(y / 2) * (bpr / 2) + x / 2;
						chroma[at] = v.cb;
						cr[at] = v.cr;
					}
				}
			}
			break;
		}
	}
}


static bool
parse_pair(const char* s, char sep, int32& a, int32& b)
{
	char* end;
	a = strtol(s, &end, 10);
	if (*end != sep)
		return false;
	b = strtol(end + 1, &end, 10);
	return *end == '\0';
}


static int
usage()
{
	fprintf(stderr, "usage: video_overlay_test info | capture |\n"
		"  regs OFFSET [COUNT] | regs OFFSET = VALUE... (saturn_overlay) |\n"
		"  show [--format nv12|i420|yuy2|xrgb] [--size WxH] [--pos X,Y]\n"
		"       [--dst WxH] [--file PATH] [--bpr N] [--bt601] [--keyed]\n"
		"       [--seconds N] |\n"
		"  stream [--size WxH] [--pos X,Y] [--dst WxH] [--fps N] [--buffers N]\n"
		"       [--file I420] [--keyed] [--moving] [--bt601] [--seconds N]\n"
		"       [--format i420|nv12] [--crop1088] [--wait]\n");
	return 2;
}


static int
do_show(int argc, char** argv)
{
	uint32 format = VIDEO_OVERLAY_FMT_NV12;
	int32 w = 640, h = 360, x = 100, y = 100, dw = 0, dh = 0;
	uint32 bpr = 0;
	const char* file = NULL;
	bool bt601 = false, keyed = false;
	int seconds = 10;

	for (int i = 0; i < argc; i++) {
		const char* a = argv[i];
		const char* v = i + 1 < argc ? argv[i + 1] : NULL;
		if (strcmp(a, "--bt601") == 0)
			bt601 = true;
		else if (strcmp(a, "--keyed") == 0)
			keyed = true;
		else if (v == NULL)
			return usage();
		else if (strcmp(a, "--format") == 0) {
			if (strcmp(v, "nv12") == 0)
				format = VIDEO_OVERLAY_FMT_NV12;
			else if (strcmp(v, "i420") == 0)
				format = VIDEO_OVERLAY_FMT_I420;
			else if (strcmp(v, "yuy2") == 0)
				format = VIDEO_OVERLAY_FMT_YUY2;
			else if (strcmp(v, "xrgb") == 0)
				format = VIDEO_OVERLAY_FMT_XRGB;
			else
				return usage();
			i++;
		} else if (strcmp(a, "--size") == 0) {
			if (!parse_pair(v, 'x', w, h))
				return usage();
			i++;
		} else if (strcmp(a, "--dst") == 0) {
			if (!parse_pair(v, 'x', dw, dh))
				return usage();
			i++;
		} else if (strcmp(a, "--pos") == 0) {
			if (!parse_pair(v, ',', x, y))
				return usage();
			i++;
		} else if (strcmp(a, "--file") == 0) {
			file = v;
			i++;
		} else if (strcmp(a, "--bpr") == 0) {
			bpr = strtoul(v, NULL, 0);
			i++;
		} else if (strcmp(a, "--seconds") == 0) {
			seconds = atoi(v);
			i++;
		} else
			return usage();
	}
	if (w <= 0 || h <= 0 || w > 1920 || h > 1088)
		return usage();
	if (dw == 0 || dh == 0) {
		dw = w;
		dh = h;
	}
	if (bpr == 0) {
		uint32 bytesPerPixel = format == VIDEO_OVERLAY_FMT_XRGB ? 4
			: format == VIDEO_OVERLAY_FMT_YUY2 ? 2 : 1;
		bpr = ((uint32)w * bytesPerPixel + 63) & ~63u;
	}

	size_t size = picture_size(format, bpr, h);
	uint8* picture = (uint8*)calloc(1, size);
	if (picture == NULL)
		return 1;
	if (file != NULL) {
		FILE* f = fopen(file, "rb");
		if (f == NULL || fread(picture, 1, size, f) != size) {
			fprintf(stderr, "%s: need %zu bytes (%s)\n", file, size,
				f == NULL ? strerror(errno) : "short file");
			if (f != NULL)
				fclose(f);
			free(picture);
			return 1;
		}
		fclose(f);
	} else
		fill_pattern(picture, format, w, h, bpr, bt601);

	int fd = open_device();
	if (fd < 0) {
		free(picture);
		return 1;
	}

	// Keyed mode: a borderless window filled with the key colour marks
	// where the video may show; anything on top of it hides the video.
	BApplication* app = NULL;
	BWindow* window = NULL;
	if (keyed) {
		app = new BApplication("application/x-vnd.Beacon-video-overlay-test");
		BRect frame(x, y, x + dw - 1, y + dh - 1);
		window = new BWindow(frame, "video overlay key",
			B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
			B_NOT_MOVABLE | B_NOT_RESIZABLE | B_AVOID_FOCUS);
		BView* view = new BView(window->Bounds(), "key", B_FOLLOW_ALL,
			B_WILL_DRAW);
		view->SetViewColor((kKeyColor >> 16) & 0xff, (kKeyColor >> 8) & 0xff,
			kKeyColor & 0xff);
		window->AddChild(view);
		window->Show();
		snooze(300000);
	}

	video_overlay_show s;
	memset(&s, 0, sizeof(s));
	s.format = format;
	s.flags = (bt601 ? VIDEO_OVERLAY_SHOW_BT601 : 0) | (keyed ? VIDEO_OVERLAY_SHOW_KEYED : 0);
	s.width = w;
	s.height = h;
	s.bytes_per_row = bpr;
	s.dst_x = x;
	s.dst_y = y;
	s.dst_width = dw;
	s.dst_height = dh;
	s.key_color = kKeyColor;
	s.data = picture;
	s.data_size = size;

	int result = 0;
	if (ioctl(fd, VIDEO_OVERLAY_SHOW, &s, sizeof(s)) != 0) {
		fprintf(stderr, "SHOW: %s\n", strerror(errno));
		result = 1;
	} else {
		printf("overlay shown from %#llx for %d s (Ctrl+C hides it)\n",
			(unsigned long long)s.buffer_physical, seconds);
		sleep(seconds);
		ioctl(fd, VIDEO_OVERLAY_HIDE, NULL, 0);
		printf("overlay hidden\n");
	}
	close(fd);

	if (window != NULL && window->Lock())
		window->Quit();
	delete app;
	free(picture);
	return result;
}


// #pragma mark - stream (driver version 2)


// Netfarer-style colour key: the key window is (16, 0, 16); the desktop is
// transparent for (1..16, 0, 1..16), which also covers the key darkened by
// a translucent black on top (video player control gradients).
static const uint32 kStreamKey = 0x100010;
static const uint32 kStreamKeyLow = 0x010001;
static const uint32 kStreamKeyHigh = 0x100010;


// Row copy into the uncached overlay buffer with 64-bit stores only: a
// byte or halfword store through the alias is a whole bus transaction.
// dst is 8-byte aligned (64-byte aligned rows).
static void
copy_row_uncached(uint8* dst, const uint8* src, size_t n)
{
	volatile uint64* d = (volatile uint64*)dst;
	size_t words = n / 8;
	if (((addr_t)src & 7) == 0) {
		const uint64* s = (const uint64*)src;
		size_t i = 0;
		for (; i + 4 <= words; i += 4) {
			uint64 a = s[i], b = s[i + 1], c = s[i + 2], e = s[i + 3];
			d[i] = a;
			d[i + 1] = b;
			d[i + 2] = c;
			d[i + 3] = e;
		}
		for (; i < words; i++)
			d[i] = s[i];
	} else {
		for (size_t i = 0; i < words; i++) {
			uint64 v = 0;
			for (int k = 7; k >= 0; k--)
				v = (v << 8) | src[i * 8 + k];
			d[i] = v;
		}
	}
	size_t rest = n & 7;
	if (rest != 0) {
		uint64 v = 0;
		for (int k = (int)rest - 1; k >= 0; k--)
			v = (v << 8) | src[words * 8 + k];
		d[words] = v;
	}
}


static int
do_stream(int argc, char** argv)
{
	int32 w = 1280, h = 720, x = 100, y = 100, dw = 0, dh = 0;
	int32 fps = 30, buffers = 3, seconds = 10;
	const char* file = NULL;
	bool bt601 = false, keyed = false, moving = false;
	bool crop = false, waitFlip = false;
	uint32 format = VIDEO_OVERLAY_FMT_I420;

	for (int i = 0; i < argc; i++) {
		const char* a = argv[i];
		const char* v = i + 1 < argc ? argv[i + 1] : NULL;
		if (strcmp(a, "--bt601") == 0)
			bt601 = true;
		else if (strcmp(a, "--crop1088") == 0)
			crop = true;
		else if (strcmp(a, "--wait") == 0)
			waitFlip = true;
		else if (strcmp(a, "--format") == 0 && v != NULL
			&& (strcmp(v, "i420") == 0 || strcmp(v, "nv12") == 0)) {
			format = strcmp(v, "nv12") == 0
				? VIDEO_OVERLAY_FMT_NV12 : VIDEO_OVERLAY_FMT_I420;
			i++;
		}
		else if (strcmp(a, "--keyed") == 0)
			keyed = true;
		else if (strcmp(a, "--moving") == 0)
			moving = true;
		else if (v == NULL)
			return usage();
		else if (strcmp(a, "--size") == 0 && parse_pair(v, 'x', w, h))
			i++;
		else if (strcmp(a, "--dst") == 0 && parse_pair(v, 'x', dw, dh))
			i++;
		else if (strcmp(a, "--pos") == 0 && parse_pair(v, ',', x, y))
			i++;
		else if (strcmp(a, "--file") == 0) {
			file = v;
			i++;
		} else if (strcmp(a, "--fps") == 0) {
			fps = atoi(v);
			i++;
		} else if (strcmp(a, "--buffers") == 0) {
			buffers = atoi(v);
			i++;
		} else if (strcmp(a, "--seconds") == 0) {
			seconds = atoi(v);
			i++;
		} else
			return usage();
	}
	if (w < 16 || h < 16 || w > 1920 || h > (crop ? 1080 : 1088) || (w & 1)
		|| (h & 1) || fps < 1 || fps > 240)
		return usage();
	// --crop1088: buffers are 8 lines taller, the picture is cropped back
	int32 allocH = crop ? h + 8 : h;
	if (dw == 0 || dh == 0) {
		dw = w;
		dh = h;
	}

	// Source frames: tightly packed I420 (Firefox / libavcodec layout with
	// stride == width), either from a file or two pattern frames.
	size_t frameSize = (size_t)w * h * 3 / 2;
	FILE* f = NULL;
	if (file != NULL) {
		f = fopen(file, "rb");
		if (f == NULL) {
			fprintf(stderr, "%s: %s\n", file, strerror(errno));
			return 1;
		}
	}
	// Pattern: bars twice as wide as the picture, scrolled per frame.
	uint32 patW = (uint32)w * 2;
	uint8* src = (uint8*)malloc(file != NULL ? frameSize
		: picture_size(VIDEO_OVERLAY_FMT_I420, patW, h));
	if (src == NULL)
		return 1;
	if (file == NULL)
		fill_pattern(src, VIDEO_OVERLAY_FMT_I420, patW, h, patW, bt601);

	int fd = open_device();
	if (fd < 0)
		return 1;

	video_overlay_alloc alloc;
	memset(&alloc, 0, sizeof(alloc));
	alloc.format = format;
	alloc.width = w;
	alloc.height = allocH;
	alloc.count = buffers;
	if (ioctl(fd, VIDEO_OVERLAY_ALLOC, &alloc, sizeof(alloc)) != 0) {
		fprintf(stderr, "ALLOC: %s (driver version 2 needed)\n",
			strerror(errno));
		close(fd);
		return 1;
	}
	uint8* pool = NULL;
	area_id clone = clone_area("video overlay buffers (test)",
		(void**)&pool, B_ANY_ADDRESS, B_READ_AREA | B_WRITE_AREA, alloc.area);
	if (clone < 0) {
		fprintf(stderr, "clone_area: %s\n", strerror(clone));
		close(fd);
		return 1;
	}
	printf("%u buffers of %u bytes, bpr %u, chroma at %u (bpr %u), cr at %u\n",
		(unsigned)alloc.count, (unsigned)alloc.buffer_size,
		(unsigned)alloc.bytes_per_row, (unsigned)alloc.chroma_offset,
		(unsigned)alloc.chroma_bytes_per_row, (unsigned)alloc.cr_offset);
	if (crop) {
		// padding lines magenta (Y 0x6a, Cb 0xca, Cr 0xde for BT.709):
		// they must never reach the screen
		for (uint32 b = 0; b < alloc.count; b++) {
			uint8* buf = pool + (size_t)b * alloc.buffer_size;
			uint8 row[1920];
			memset(row, 0x6a, sizeof(row));
			for (int32 r = h; r < allocH; r++)
				copy_row_uncached(buf + (size_t)r * alloc.bytes_per_row, row, w);
			for (int32 r = h / 2; r < allocH / 2; r++) {
				if (format == VIDEO_OVERLAY_FMT_NV12) {
					for (int32 k = 0; k < w; k += 2) {
						row[k] = 0xca;
						row[k + 1] = 0xde;
					}
					copy_row_uncached(buf + alloc.chroma_offset
						+ (size_t)r * alloc.chroma_bytes_per_row, row, w);
				} else {
					memset(row, 0xca, w / 2);
					copy_row_uncached(buf + alloc.chroma_offset
						+ (size_t)r * alloc.chroma_bytes_per_row, row, w / 2);
					memset(row, 0xde, w / 2);
					copy_row_uncached(buf + alloc.cr_offset
						+ (size_t)r * alloc.chroma_bytes_per_row, row, w / 2);
				}
			}
		}
	}

	BApplication* app = NULL;
	BWindow* window = NULL;
	if (keyed) {
		app = new BApplication("application/x-vnd.Beacon-video-overlay-test");
		BRect frame(x, y, x + dw - 1, y + dh - 1);
		window = new BWindow(frame, "video overlay key",
			B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
			B_NOT_MOVABLE | B_NOT_RESIZABLE | B_AVOID_FOCUS);
		BView* view = new BView(window->Bounds(), "key", B_FOLLOW_ALL,
			B_WILL_DRAW);
		view->SetViewColor((kStreamKey >> 16) & 0xff,
			(kStreamKey >> 8) & 0xff, kStreamKey & 0xff);
		window->AddChild(view);
		window->Show();
		snooze(300000);
	}

	video_overlay_config config;
	memset(&config, 0, sizeof(config));
	config.flags = VIDEO_OVERLAY_CONFIG_VISIBLE | (keyed ? VIDEO_OVERLAY_CONFIG_KEYED : 0)
		| (bt601 ? VIDEO_OVERLAY_CONFIG_BT601 : 0);
	config.dst_x = x;
	config.dst_y = y;
	config.dst_width = dw;
	config.dst_height = dh;
	if (crop) {
		config.src_width = w;
		config.src_height = h;
	}
	config.key_low = kStreamKeyLow;
	config.key_high = kStreamKeyHigh;
	config.background = 0;

	uint32 bpr = alloc.bytes_per_row, cbpr = alloc.chroma_bytes_per_row;
	int frames = seconds * fps;
	bigtime_t period = 1000000 / fps;
	bigtime_t copyUs = 0, flipUs = 0, maxCopy = 0, configUs = 0, waitUs = 0;
	int latchedScanline = 0;
	int result = 0, shown = 0;
	bigtime_t start = system_time();
	bigtime_t cpuStart;
	{
		thread_info ti;
		get_thread_info(find_thread(NULL), &ti);
		cpuStart = ti.user_time + ti.kernel_time;
	}
	for (int n = 0; n < frames; n++) {
		uint32 index = n % alloc.count;
		uint8* buf = pool + (size_t)index * alloc.buffer_size;
		const uint8 *sy, *su, *sv;
		size_t sStride, cStride;
		if (f != NULL) {
			if (fread(src, 1, frameSize, f) != frameSize) {
				rewind(f);
				if (fread(src, 1, frameSize, f) != frameSize) {
					fprintf(stderr, "%s: short file\n", file);
					result = 1;
					break;
				}
			}
			sy = src;
			su = src + (size_t)w * h;
			sv = su + (size_t)(w / 2) * (h / 2);
			sStride = w;
			cStride = w / 2;
		} else {
			uint32 shift = (uint32)(n * 8) % (uint32)w & ~1u;
			sy = src + shift;
			su = src + (size_t)patW * h + shift / 2;
			sv = src + (size_t)patW * h + (size_t)(patW / 2) * (h / 2)
				+ shift / 2;
			sStride = patW;
			cStride = patW / 2;
		}
		bigtime_t t0 = system_time();
		for (int32 r = 0; r < h; r++)
			copy_row_uncached(buf + (size_t)r * bpr, sy + r * sStride, w);
		for (int32 r = 0; r < h / 2; r++) {
			if (format == VIDEO_OVERLAY_FMT_NV12) {
				uint8 row[1920];
				for (int32 k = 0; k < w / 2; k++) {
					row[k * 2] = su[r * cStride + k];
					row[k * 2 + 1] = sv[r * cStride + k];
				}
				copy_row_uncached(buf + alloc.chroma_offset
					+ (size_t)r * cbpr, row, w);
				continue;
			}
			copy_row_uncached(buf + alloc.chroma_offset + (size_t)r * cbpr,
				su + r * cStride, w / 2);
			copy_row_uncached(buf + alloc.cr_offset + (size_t)r * cbpr,
				sv + r * cStride, w / 2);
		}
		bigtime_t t1 = system_time();
		copyUs += t1 - t0;
		if (t1 - t0 > maxCopy)
			maxCopy = t1 - t0;

		if (n == 0 || moving) {
			config.buffer = index;
			if (moving) {
				int32 maxX = 1920 - dw, maxY = 1080 - dh;
				config.dst_x = maxX > 0 ? (x + n * 4) % maxX : 0;
				config.dst_y = maxY > 0 ? (y + n * 2) % maxY : 0;
			}
			if (ioctl(fd, VIDEO_OVERLAY_CONFIGURE, &config,
					sizeof(config)) != 0) {
				fprintf(stderr, "CONFIGURE: %s\n", strerror(errno));
				result = 1;
				break;
			}
			configUs += system_time() - t1;
			if (n == 0) {
				shown++;
				goto pace;
			}
		}
		{
			video_overlay_flip flip;
			memset(&flip, 0, sizeof(flip));
			flip.buffer = index;
			bigtime_t t2 = system_time();
			if (ioctl(fd, VIDEO_OVERLAY_FLIP, &flip, sizeof(flip)) != 0) {
				fprintf(stderr, "FLIP: %s\n", strerror(errno));
				result = 1;
				break;
			}
			flipUs += system_time() - t2;
			shown++;
			if (waitFlip) {
				video_overlay_wait_flip wait;
				memset(&wait, 0, sizeof(wait));
				wait.timeout = 100000;
				status_t st = ioctl(fd, VIDEO_OVERLAY_WAIT_FLIP, &wait,
					sizeof(wait)) == 0 ? B_OK : errno;
				bigtime_t waited = wait.latched - t2;
				waitUs += waited;
				if (wait.method == VIDEO_OVERLAY_LATCH_SCANLINE)
					latchedScanline++;
				if (n < 4 || st != B_OK) {
					printf("flip %d: WAIT_FLIP %s, method %s, %lld us after "
						"FLIP, frame period %lld us\n", n, strerror(st),
						wait.method == VIDEO_OVERLAY_LATCH_SCANLINE
							? "scanline" : "timed",
						(long long)waited, (long long)wait.frame_period);
				}
			}
		}
pace:
		bigtime_t next = start + (bigtime_t)(n + 1) * period;
		bigtime_t now = system_time();
		if (next > now)
			snooze(next - now);
	}
	bigtime_t elapsed = system_time() - start;
	thread_info ti;
	get_thread_info(find_thread(NULL), &ti);
	bigtime_t cpu = ti.user_time + ti.kernel_time - cpuStart;

	if (shown > 0) {
		double mb = (double)frameSize / (1024.0 * 1024.0);
		printf("%d frames in %.2f s = %.1f fps; copy %.2f ms avg (max %.2f, "
			"%.0f MiB/s), flip %.0f us avg, configure %.0f us total; "
			"CPU %.1f%% of one core\n", shown, elapsed / 1e6,
			shown / (elapsed / 1e6), copyUs / 1000.0 / shown,
			maxCopy / 1000.0, mb * shown / (copyUs / 1e6),
			shown > 1 ? (double)flipUs / (shown - 1) : 0.0,
			(double)configUs, 100.0 * cpu / elapsed);
	}
	if (waitFlip && shown > 1) {
		printf("WAIT_FLIP: %.0f us avg after FLIP, %d of %d seen by the "
			"display\n", (double)waitUs / (shown - 1), latchedScanline,
			shown - 1);
	}
	ioctl(fd, VIDEO_OVERLAY_HIDE, NULL, 0);
	delete_area(clone);
	close(fd);
	if (f != NULL)
		fclose(f);
	if (window != NULL && window->Lock())
		window->Quit();
	delete app;
	free(src);
	return result;
}


// #pragma mark - capture (version 4)


static int
do_capture()
{
	int fd = open(VIDEO_OVERLAY_CAPTURE_DEVICE, O_RDONLY);
	if (fd < 0 && errno == ENOENT)
		fd = open(VIDEO_OVERLAY_DC8200_CAPTURE_DEVICE, O_RDONLY);
	if (fd < 0) {
		fprintf(stderr, "open %s: %s\n", VIDEO_OVERLAY_CAPTURE_DEVICE,
			strerror(errno));
		return 1;
	}
	video_overlay_capture c;
	memset(&c, 0, sizeof(c));
	if (ioctl(fd, VIDEO_OVERLAY_GET_CAPTURE, &c, sizeof(c)) != 0) {
		fprintf(stderr, "GET_CAPTURE: %s\n", strerror(errno));
		close(fd);
		return 1;
	}
	close(fd);
	if ((c.flags & VIDEO_OVERLAY_CAPTURE_VISIBLE) == 0) {
		printf("no video layer shown\n");
		return 0;
	}
	printf("shown: fmt %u %ux%u, crop %u,%u %ux%u -> %d,%d %ux%u%s%s, "
		"flips %u\n", (unsigned)c.format, c.width, c.height, c.src_x,
		c.src_y, c.src_width, c.src_height, (int)c.dst_x, (int)c.dst_y,
		c.dst_width, c.dst_height,
		(c.flags & VIDEO_OVERLAY_CAPTURE_KEYED) ? " keyed" : " on top",
		(c.flags & VIDEO_OVERLAY_CAPTURE_BT601) ? " BT.601" : " BT.709",
		(unsigned)c.flip_count);
	uint8* pool = NULL;
	area_id clone = clone_area("video overlay capture (test)", (void**)&pool,
		B_ANY_ADDRESS, B_READ_AREA, c.area);
	if (clone < 0) {
		fprintf(stderr, "clone_area: %s\n", strerror(clone));
		return 1;
	}
	const uint8* buf = pool + c.buffer_offset;
	uint32 cx = c.src_x + c.src_width / 2, cy = c.src_y + c.src_height / 2;
	if (c.format == VIDEO_OVERLAY_FMT_XRGB) {
		const uint8* px = buf + (size_t)cy * c.bytes_per_row + cx * 4;
		printf("centre pixel B,G,R = %u,%u,%u\n", px[0], px[1], px[2]);
	} else if (c.format == VIDEO_OVERLAY_FMT_YUY2) {
		const uint8* px = buf + (size_t)cy * c.bytes_per_row + (cx & ~1u) * 2;
		printf("centre Y,Cb,Y,Cr = %u,%u,%u,%u\n", px[0], px[1], px[2], px[3]);
	} else {
		printf("centre Y = %u\n", buf[(size_t)cy * c.bytes_per_row + cx]);
	}
	delete_area(clone);
	return 0;
}


// #pragma mark - regs (saturn_overlay developer interface)


static int
do_regs(int argc, char** argv)
{
	if (argc < 1)
		return usage();
	saturn_overlay_regs regs;
	memset(&regs, 0, sizeof(regs));
	regs.magic = SATURN_OVERLAY_REGS_MAGIC;
	regs.offset = strtoul(argv[0], NULL, 0);
	regs.count = 1;
	if (argc >= 2 && strcmp(argv[1], "=") == 0) {
		regs.op = SATURN_OVERLAY_REGS_WRITE;
		regs.count = 0;
		for (int i = 2; i < argc && regs.count < SATURN_OVERLAY_REGS_MAX; i++)
			regs.values[regs.count++] = strtoul(argv[i], NULL, 0);
		if (regs.count == 0)
			return usage();
	} else if (argc >= 2)
		regs.count = strtoul(argv[1], NULL, 0);
	if (regs.count < 1)
		regs.count = 1;
	if (regs.count > SATURN_OVERLAY_REGS_MAX)
		regs.count = SATURN_OVERLAY_REGS_MAX;

	int fd = open(VIDEO_OVERLAY_CAPTURE_DEVICE, O_RDONLY);
	if (fd < 0) {
		fprintf(stderr, "open %s: %s\n", VIDEO_OVERLAY_CAPTURE_DEVICE,
			strerror(errno));
		return 1;
	}
	if (ioctl(fd, VIDEO_OVERLAY_DRIVER_PRIVATE, &regs, sizeof(regs)) != 0) {
		fprintf(stderr, "regs: %s%s\n", strerror(errno),
			errno == B_NOT_ALLOWED ? " (set \"debug_writes true\" in "
				"~/config/settings/kernel/drivers/saturn_overlay)" : "");
		close(fd);
		return 1;
	}
	close(fd);
	if (regs.op == SATURN_OVERLAY_REGS_WRITE) {
		printf("wrote %u word(s) at %#x\n", (unsigned)regs.count,
			(unsigned)regs.offset);
		return 0;
	}
	for (uint32 i = 0; i < regs.count; i++) {
		if (i % 4 == 0)
			printf("%s%05x:", i ? "\n" : "", (unsigned)(regs.offset + i * 4));
		printf(" %08x", (unsigned)regs.values[i]);
	}
	printf("\n");
	return 0;
}


int
main(int argc, char** argv)
{
	if (argc < 2)
		return usage();
	if (strcmp(argv[1], "info") == 0)
		return do_info();
	if (strcmp(argv[1], "capture") == 0)
		return do_capture();
	if (strcmp(argv[1], "regs") == 0)
		return do_regs(argc - 2, argv + 2);
	if (strcmp(argv[1], "show") == 0)
		return do_show(argc - 2, argv + 2);
	if (strcmp(argv[1], "stream") == 0)
		return do_stream(argc - 2, argv + 2);
	return usage();
}
