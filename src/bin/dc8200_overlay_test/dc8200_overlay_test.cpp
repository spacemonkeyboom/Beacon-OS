/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, The Beacon Project.
 *
 * dc8200_overlay_test: drives the stage-1 dc8200_overlay driver.
 *
 *   dc8200_overlay_test info
 *   dc8200_overlay_test show [options]
 *   dc8200_overlay_test bench [bytes]
 *   dc8200_overlay_test stream [options]     (driver version 2)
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

#include "dc8200_overlay_ioctl.h"


static const uint32 kKeyColor = 0x005000;	// app_server Overlay default
											// (0, 80, 0)


static int
open_device()
{
	int fd = open(DC8200_OVERLAY_DEVICE, O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "open %s: %s\n", DC8200_OVERLAY_DEVICE,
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
	dc8200_overlay_info info;
	memset(&info, 0, sizeof(info));
	if (ioctl(fd, DC8200_OVERLAY_GET_INFO, &info, sizeof(info)) != 0) {
		fprintf(stderr, "GET_INFO: %s\n", strerror(errno));
		close(fd);
		return 1;
	}
	printf("driver version %u\n", (unsigned)info.version);
	printf("DC revision %#x chip %#x, PMU power mode %#x (VOUT %s)\n",
		(unsigned)info.hw_revision, (unsigned)info.hw_chip_id,
		(unsigned)info.pmu_power_mode,
		(info.pmu_power_mode & 0x10) ? "on" : "off");
	printf("boot frame buffer %#llx, primary %#x stride %#x\n",
		(unsigned long long)info.boot_frame_buffer,
		(unsigned)info.primary_address, (unsigned)info.primary_stride);
	printf("display H %u (total %u)  V %u (total %u)\n",
		(unsigned)(info.display_h & 0xffff), (unsigned)(info.display_h >> 16),
		(unsigned)(info.display_v & 0xffff), (unsigned)(info.display_v >> 16));
	printf("0x1518 primary config    %#010x%s\n",
		(unsigned)info.primary_config,
		info.frame_buffer_config_check ? "  (UNDERFLOW bit set)" : "");
	printf("0x1cc0 primary config ex %#010x\n",
		(unsigned)info.primary_config_ex);
	printf("0x1540 overlay0 config   %#010x\n", (unsigned)info.overlay_config);
	printf("0x2540 overlay0 cfg ex   %#010x\n",
		(unsigned)info.overlay_config_ex);
	printf("0x15c0 overlay0 address  %#010x\n",
		(unsigned)info.overlay_address);
	printf("0x1640/0x1680 position   %#010x %#010x\n",
		(unsigned)info.overlay_top_left, (unsigned)info.overlay_bottom_right);
	printf("0x2518 panel config ex   %#010x\n",
		(unsigned)info.panel_config_ex);
	printf("overlay visible: %s\n", info.overlay_visible ? "yes" : "no");
	close(fd);
	return 0;
}


static int
do_bench(size_t bytes)
{
	int fd = open_device();
	if (fd < 0)
		return 1;
	dc8200_overlay_bench b;
	memset(&b, 0, sizeof(b));
	b.bytes = bytes;
	if (ioctl(fd, DC8200_OVERLAY_BENCH, &b, sizeof(b)) != 0) {
		fprintf(stderr, "BENCH: %s\n", strerror(errno));
		close(fd);
		return 1;
	}
	close(fd);

	double mib = b.bytes / (1024.0 * 1024.0);
	struct { const char* name; uint32 us; } rows[] = {
		{ "cached 64-bit writes", b.cached_write_us },
		{ "Flush64 of the range", b.flush64_us },
		{ "uncached alias 64-bit writes", b.uncached_write_us },
		{ "uncached alias memcpy (7680 B rows)", b.uncached_memcpy_us },
		{ "uncached alias 64-bit reads", b.uncached_read_us },
	};
	printf("bench over %.2f MiB:\n", mib);
	for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
		double rate = rows[i].us ? mib / (rows[i].us / 1e6) : 0;
		printf("  %-38s %8u us  %8.1f MiB/s\n", rows[i].name,
			(unsigned)rows[i].us, rate);
	}
	const double kFrame = 1920.0 * 1080 * 4;
	double lines = b.bytes / 64.0;
	if (b.flush64_us != 0) {
		printf("Flush64: %.1f ns per line; whole 1080p frame %.1f ms\n",
			b.flush64_us * 1000.0 / lines,
			b.flush64_us / 1000.0 * kFrame / b.bytes);
	}
	if (b.uncached_memcpy_us != 0) {
		double frameMs = b.uncached_memcpy_us / 1000.0 * kFrame / b.bytes;
		printf("CopyBackToFront of a full 1080p frame: %.1f ms (max %.0f fps)"
			"\n", frameMs, 1000.0 / frameMs);
	}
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
		case DC8200_FMT_NV12:
		case DC8200_FMT_I420:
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
		case DC8200_FMT_XRGB:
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
		case DC8200_FMT_YUY2:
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
		case DC8200_FMT_NV12:
		case DC8200_FMT_I420:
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
					if (format == DC8200_FMT_NV12) {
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
	fprintf(stderr, "usage: dc8200_overlay_test info | bench [bytes] |\n"
		"  show [--format nv12|i420|yuy2|xrgb] [--size WxH] [--pos X,Y]\n"
		"       [--dst WxH] [--file PATH] [--bpr N] [--bt601] [--keyed]\n"
		"       [--seconds N] |\n"
		"  stream [--size WxH] [--pos X,Y] [--dst WxH] [--fps N] [--buffers N]\n"
		"       [--file I420] [--keyed] [--moving] [--bt601] [--seconds N]\n");
	return 2;
}


static int
do_show(int argc, char** argv)
{
	uint32 format = DC8200_FMT_NV12;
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
				format = DC8200_FMT_NV12;
			else if (strcmp(v, "i420") == 0)
				format = DC8200_FMT_I420;
			else if (strcmp(v, "yuy2") == 0)
				format = DC8200_FMT_YUY2;
			else if (strcmp(v, "xrgb") == 0)
				format = DC8200_FMT_XRGB;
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
		uint32 bytesPerPixel = format == DC8200_FMT_XRGB ? 4
			: format == DC8200_FMT_YUY2 ? 2 : 1;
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
		app = new BApplication("application/x-vnd.Beacon-dc8200-overlay-test");
		BRect frame(x, y, x + dw - 1, y + dh - 1);
		window = new BWindow(frame, "dc8200 overlay key",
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

	dc8200_overlay_show s;
	memset(&s, 0, sizeof(s));
	s.format = format;
	s.flags = (bt601 ? DC8200_SHOW_BT601 : 0) | (keyed ? DC8200_SHOW_KEYED : 0);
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
	if (ioctl(fd, DC8200_OVERLAY_SHOW, &s, sizeof(s)) != 0) {
		fprintf(stderr, "SHOW: %s\n", strerror(errno));
		result = 1;
	} else {
		printf("overlay shown from %#llx for %d s (Ctrl+C hides it)\n",
			(unsigned long long)s.buffer_physical, seconds);
		sleep(seconds);
		ioctl(fd, DC8200_OVERLAY_HIDE, NULL, 0);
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

	for (int i = 0; i < argc; i++) {
		const char* a = argv[i];
		const char* v = i + 1 < argc ? argv[i + 1] : NULL;
		if (strcmp(a, "--bt601") == 0)
			bt601 = true;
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
	if (w < 16 || h < 16 || w > 1920 || h > 1088 || (w & 1) || (h & 1)
		|| fps < 1 || fps > 240)
		return usage();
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
		: picture_size(DC8200_FMT_I420, patW, h));
	if (src == NULL)
		return 1;
	if (file == NULL)
		fill_pattern(src, DC8200_FMT_I420, patW, h, patW, bt601);

	int fd = open_device();
	if (fd < 0)
		return 1;

	dc8200_overlay_alloc alloc;
	memset(&alloc, 0, sizeof(alloc));
	alloc.format = DC8200_FMT_I420;
	alloc.width = w;
	alloc.height = h;
	alloc.count = buffers;
	if (ioctl(fd, DC8200_OVERLAY_ALLOC, &alloc, sizeof(alloc)) != 0) {
		fprintf(stderr, "ALLOC: %s (driver version 2 needed)\n",
			strerror(errno));
		close(fd);
		return 1;
	}
	uint8* pool = NULL;
	area_id clone = clone_area("dc8200 overlay buffers (test)",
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

	BApplication* app = NULL;
	BWindow* window = NULL;
	if (keyed) {
		app = new BApplication("application/x-vnd.Beacon-dc8200-overlay-test");
		BRect frame(x, y, x + dw - 1, y + dh - 1);
		window = new BWindow(frame, "dc8200 overlay key",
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

	dc8200_overlay_config config;
	memset(&config, 0, sizeof(config));
	config.flags = DC8200_CONFIG_VISIBLE | (keyed ? DC8200_CONFIG_KEYED : 0)
		| (bt601 ? DC8200_CONFIG_BT601 : 0);
	config.dst_x = x;
	config.dst_y = y;
	config.dst_width = dw;
	config.dst_height = dh;
	config.key_low = kStreamKeyLow;
	config.key_high = kStreamKeyHigh;
	config.background = 0;

	uint32 bpr = alloc.bytes_per_row, cbpr = alloc.chroma_bytes_per_row;
	int frames = seconds * fps;
	bigtime_t period = 1000000 / fps;
	bigtime_t copyUs = 0, flipUs = 0, maxCopy = 0, configUs = 0;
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
			if (ioctl(fd, DC8200_OVERLAY_CONFIGURE, &config,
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
			dc8200_overlay_flip flip;
			memset(&flip, 0, sizeof(flip));
			flip.buffer = index;
			bigtime_t t2 = system_time();
			if (ioctl(fd, DC8200_OVERLAY_FLIP, &flip, sizeof(flip)) != 0) {
				fprintf(stderr, "FLIP: %s\n", strerror(errno));
				result = 1;
				break;
			}
			flipUs += system_time() - t2;
			shown++;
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
	ioctl(fd, DC8200_OVERLAY_HIDE, NULL, 0);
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


int
main(int argc, char** argv)
{
	if (argc < 2)
		return usage();
	if (strcmp(argv[1], "info") == 0)
		return do_info();
	if (strcmp(argv[1], "bench") == 0)
		return do_bench(argc > 2 ? strtoul(argv[2], NULL, 0) : 0);
	if (strcmp(argv[1], "show") == 0)
		return do_show(argc - 2, argv + 2);
	if (strcmp(argv[1], "stream") == 0)
		return do_stream(argc - 2, argv + 2);
	return usage();
}
