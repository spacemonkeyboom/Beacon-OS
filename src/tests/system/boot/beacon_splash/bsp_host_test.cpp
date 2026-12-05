/*
 * Copyright 2026, Beacon project. Distributed under the terms of the MIT License.
 *
 * Host test for the cached boot splash panel (docs/beacon/SPLASH.md).
 * Runs the loader's checks and pixel steps (boot/beacon_splash_panel.h), the
 * real blitters (video_blitter.h) and the real built-in icons
 * (images-beacon-splash.h) against an in-memory frame buffer, then lights
 * stages the way the kernel's boot_splash_set_stage() does.
 *
 *   bsp_host_test --selftest
 *   bsp_host_test panel.bsp|- WIDTH HEIGHT DEPTH STAGES out.ppm
 *     ("-" = no cache: built-in placement only for the icons)
 */
#include <SupportDefs.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

#include <zlib.h>

#include <boot/images.h>
#include <boot/beacon_splash_panel.h>
#include <boot/platform/generic/video_blitter.h>

static const uint32 kStages = 7;	// BOOT_SPLASH_STAGE_MAX
static const uint32 kBackground = BEACON_SPLASH_BACKGROUND_RGB;


static std::vector<uint8>
icons24()
{
	std::vector<uint8> out(kSplashIconsWidth * kSplashIconsHeight * 3);
	uLongf size = out.size();
	if (uncompress(out.data(), &size, kSplashIcons24BitCompressedImage,
			sizeof(kSplashIcons24BitCompressedImage)) != Z_OK
		|| size != out.size()) {
		fprintf(stderr, "icon uncompress failed\n");
		exit(2);
	}
	return out;
}


static bool
read_file(const char* path, std::vector<uint8>& data)
{
	FILE* file = fopen(path, "rb");
	if (file == NULL)
		return false;
	uint8 buffer[65536];
	size_t n;
	while ((n = fread(buffer, 1, sizeof(buffer), file)) > 0)
		data.insert(data.end(), buffer, buffer + n);
	fclose(file);
	return true;
}


struct Screen {
	uint32 width, height, depth, bytesPerRow;
	std::vector<uint8> bits;

	Screen(uint32 w, uint32 h, uint32 d)
		: width(w), height(h), depth(d)
	{
		bytesPerRow = w * ((d + 7) / 8);
		bits.resize((size_t)bytesPerRow * h);
		for (uint32 y = 0; y < h; y++) {
			for (uint32 x = 0; x < w; x++)
				Put(x, y, kBackground);
		}
	}

	void Put(uint32 x, uint32 y, uint32 rgb)
	{
		uint8* p = bits.data() + (size_t)y * bytesPerRow;
		uint8 r = rgb >> 16, g = rgb >> 8, b = rgb;
		switch (depth) {
			case 32: ((uint32*)p)[x] = rgb; break;
			case 24: p[x * 3] = b; p[x * 3 + 1] = g; p[x * 3 + 2] = r; break;
			case 16: ((uint16*)p)[x] = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3); break;
			case 15: ((uint16*)p)[x] = ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3); break;
		}
	}

	void Get(uint32 x, uint32 y, uint8 rgb[3]) const
	{
		const uint8* p = bits.data() + (size_t)y * bytesPerRow;
		switch (depth) {
			case 32: { uint32 v = ((const uint32*)p)[x];
				rgb[0] = v >> 16; rgb[1] = v >> 8; rgb[2] = v; break; }
			case 24: rgb[0] = p[x * 3 + 2]; rgb[1] = p[x * 3 + 1]; rgb[2] = p[x * 3]; break;
			case 16: { uint16 v = ((const uint16*)p)[x];
				rgb[0] = (v >> 11) << 3; rgb[1] = ((v >> 5) & 63) << 2; rgb[2] = (v & 31) << 3; break; }
			case 15: { uint16 v = ((const uint16*)p)[x];
				rgb[0] = ((v >> 10) & 31) << 3; rgb[1] = ((v >> 5) & 31) << 3; rgb[2] = (v & 31) << 3; break; }
		}
	}

	void Blit(const uint8* from, uint32 fromWidth, uint32 left, uint32 top,
		uint32 right, uint32 bottom, uint32 toLeft, uint32 toTop)
	{
		BlitParameters params;
		params.from = from;
		params.fromWidth = fromWidth;
		params.fromLeft = left;
		params.fromTop = top;
		params.fromRight = right;
		params.fromBottom = bottom;
		params.to = bits.data();
		params.toBytesPerRow = bytesPerRow;
		params.toLeft = toLeft;
		params.toTop = toTop;
		blit(params, depth);
	}

	bool WritePPM(const char* path) const
	{
		FILE* file = fopen(path, "wb");
		if (file == NULL)
			return false;
		fprintf(file, "P6\n%u %u\n255\n", width, height);
		for (uint32 y = 0; y < height; y++) {
			for (uint32 x = 0; x < width; x++) {
				uint8 rgb[3];
				Get(x, y, rgb);
				fwrite(rgb, 1, 3, file);
			}
		}
		fclose(file);
		return true;
	}
};


/*!	The loader + kernel path. Returns true if the cached panel was used. */
static bool
run(const std::vector<uint8>* file, Screen& screen, uint32 litStages)
{
	std::vector<uint8> icons = icons24();
	const uint32 band = kSplashIconsHeight / 2;
	beacon_splash_panel_geometry g;
	std::vector<uint8> panel;
	bool cached = false;

	if (file != NULL && file->size() >= BEACON_SPLASH_PANEL_HEADER_SIZE
		&& beacon_splash_panel_check(file->data(), file->size(), screen.width,
			screen.height, kSplashIconsWidth, band, kStages, g) == B_OK) {
		panel.resize((size_t)g.panelWidth * g.panelHeight * 3);
		for (uint32 y = 0; y < g.panelHeight; y++) {
			beacon_splash_panel_row_to_bgr(file->data()
					+ BEACON_SPLASH_PANEL_HEADER_SIZE
					+ (size_t)y * g.panelWidth * 4,
				panel.data() + (size_t)y * g.panelWidth * 3, g.panelWidth,
				kBackground);
		}
		beacon_splash_merge_icons(icons.data(), kSplashIconsWidth, band,
			kStages, panel.data(), g, kBackground);
		cached = true;
	}

	const uint8* lit = icons.data();
	const uint8* unlit = icons.data() + (size_t)kSplashIconsWidth * band * 3;
	if (cached) {
		screen.Blit(panel.data(), g.panelWidth, 0, 0, g.panelWidth,
			g.panelHeight, g.panelLeft, g.panelTop);
		for (uint32 stage = 0; stage < kStages; stage++) {
			uint32 l = kSplashIconsWidth * stage / kStages;
			uint32 r = kSplashIconsWidth * (stage + 1) / kStages;
			screen.Blit(unlit, kSplashIconsWidth, l, 0, r, band,
				g.iconsLeft + beacon_splash_icon_column_offset(g.iconSpacing,
					kSplashIconsWidth, kStages, stage), g.iconsTop);
		}
		// kernel: boot_splash_set_stage()
		for (uint32 stage = 0; stage < litStages && stage < kStages; stage++) {
			uint32 l = kSplashIconsWidth * stage / kStages;
			uint32 r = kSplashIconsWidth * (stage + 1) / kStages;
			screen.Blit(lit, kSplashIconsWidth, l, 0, r, band,
				g.iconsLeft + beacon_splash_icon_column_offset(g.iconSpacing,
					kSplashIconsWidth, kStages, stage), g.iconsTop);
		}
		return true;
	}

	// built-in: only the icon row (the logo is checked by make_splash.py)
	uint32 x = (screen.width - kSplashIconsWidth) * kSplashIconsPlacementX / 100;
	uint32 h = min_c((uint32)kSplashLogoHeight + band, screen.height);
	uint32 y = kSplashLogoHeight + (screen.height - h) * kSplashIconsPlacementY / 100;
	screen.Blit(unlit, kSplashIconsWidth, 0, 0, kSplashIconsWidth, band, x, y);
	for (uint32 stage = 0; stage < litStages && stage < kStages; stage++) {
		uint32 l = kSplashIconsWidth * stage / kStages;
		uint32 r = kSplashIconsWidth * (stage + 1) / kStages;
		screen.Blit(lit, kSplashIconsWidth, l, 0, r, band, x + l, y);
	}
	return false;
}


// #pragma mark - self test


static std::vector<uint8>
make_panel(uint32 w, uint32 h, int32 ix, int32 iy, uint32 spacing)
{
	std::vector<uint8> f(32 + (size_t)w * h * 4);
	auto put = [&](size_t at, uint32 v) {
		f[at] = v; f[at + 1] = v >> 8; f[at + 2] = v >> 16; f[at + 3] = v >> 24;
	};
	memcpy(f.data(), "BSPL", 4);
	put(4, 1); put(8, w); put(12, h); put(16, w * 4);
	put(20, (uint32)ix); put(24, (uint32)iy); put(28, spacing);
	for (size_t i = 32; i < f.size(); i += 4) {
		f[i] = 200; f[i + 1] = 210; f[i + 2] = 220; f[i + 3] = 255;
	}
	return f;
}


static int sFailures;

static void
expect(bool ok, const char* what)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok)
		sFailures++;
}


static status_t
check(const std::vector<uint8>& f, uint32 sw = 1920, uint32 sh = 1080)
{
	beacon_splash_panel_geometry g;
	return beacon_splash_panel_check(f.data(), f.size(), sw, sh,
		kSplashIconsWidth, kSplashIconsHeight / 2, kStages, g);
}


static int
selftest()
{
	std::vector<uint8> good = make_panel(534, 400, 15, 290, 0);
	expect(check(good) == B_OK, "valid panel accepted");

	beacon_splash_panel_geometry g;
	beacon_splash_panel_check(good.data(), good.size(), 1920, 1080,
		kSplashIconsWidth, kSplashIconsHeight / 2, kStages, g);
	expect(g.panelLeft == (1920 - 534) / 2
		&& g.panelTop == (1080 - (400 + 96)) / 2, "centred like the built-in panel");
	expect(g.iconsLeft == g.panelLeft + 15 && g.iconsTop == g.panelTop + 290,
		"icon row relative to the panel");

	std::vector<uint8> f = good; f[0] = 'X';
	expect(check(f) != B_OK, "bad magic refused");
	f = good; f[4] = 2;
	expect(check(f) != B_OK, "version 2 refused");
	f = good; f[16]++;
	expect(check(f) != B_OK, "stride != width*4 refused");
	f = good; f.pop_back();
	expect(check(f) != B_OK, "truncated file refused");
	f = good; f.push_back(0);
	expect(check(f) != B_OK, "trailing bytes refused");
	f = good; f.resize(31);
	expect(check(f) != B_OK, "short header refused");
	expect(check(make_panel(1025, 10, 0, 0, 0), 2000, 2000) != B_OK, "width > 1024 refused");
	expect(check(make_panel(10, 769, 0, 0, 0), 2000, 2000) != B_OK, "height > 768 refused");
	expect(check(make_panel(0, 10, 0, 0, 0)) != B_OK, "width 0 refused");
	expect(check(make_panel(800, 600, 0, 0, 0), 640, 480) != B_OK, "panel larger than screen refused");
	expect(check(make_panel(534, 400, -2000, 0, 0)) != B_OK, "icon row off the left refused");
	expect(check(make_panel(534, 400, 0, 2000, 0)) != B_OK, "icon row off the bottom refused");
	expect(check(make_panel(534, 400, 15, 290, 400)) != B_OK, "spacing pushing the row off screen refused");
	expect(check(make_panel(534, 400, 15, 290, 80)) == B_OK, "custom spacing accepted");
	expect(check(make_panel(534, 400, 0, 0, 0x7fffffff)) != B_OK, "huge spacing refused");
	expect(check(make_panel(534, 400, (int32)0x80000000, 0, 0)) != B_OK, "INT32_MIN offset refused");
	// width*4 overflow: 0x40000001 * 4 == 4 in 32 bits
	f = make_panel(4, 1, 0, 0, 0);
	f[8] = 1; f[9] = 0; f[10] = 0; f[11] = 0x40;
	expect(check(f) != B_OK, "width*4 overflow refused");

	// random garbage never crashes and is never accepted without "BSPL"
	srand(1);
	bool accepted = false;
	for (int i = 0; i < 20000; i++) {
		std::vector<uint8> r(32 + rand() % 64);
		for (auto& b : r)
			b = rand();
		if (i % 2)
			memcpy(r.data(), "BSPL\1\0\0\0", 8);
		if (check(r) == B_OK)
			accepted = true;
	}
	expect(!accepted, "20000 random headers refused");

	// pixel steps: alpha compositing
	uint8 px[8] = { 255, 0, 0, 0,  10, 20, 30, 255 };
	uint8 out[6];
	beacon_splash_panel_row_to_bgr(px, out, 2, 0x112233);
	expect(out[0] == 0x33 && out[1] == 0x22 && out[2] == 0x11
		&& out[3] == 10 && out[4] == 20 && out[5] == 30, "alpha 0 = desktop, 255 = pixel");

	// rendering at every depth with a cached panel and without one
	const uint32 depths[] = { 32, 24, 16, 15 };
	for (uint32 d : depths) {
		Screen s(1280, 720, d);
		expect(run(&good, s, 3), "cached panel drawn");
		Screen s2(1280, 720, d);
		expect(!run(NULL, s2, 3), "no cache: built-in");
	}
	printf("%d failure(s)\n", sFailures);
	return sFailures ? 1 : 0;
}


int
main(int argc, char** argv)
{
	if (argc == 2 && strcmp(argv[1], "--selftest") == 0)
		return selftest();
	if (argc != 7) {
		fprintf(stderr, "usage: %s --selftest\n"
			"       %s panel.bsp|- WIDTH HEIGHT DEPTH STAGES out.ppm\n",
			argv[0], argv[0]);
		return 2;
	}
	std::vector<uint8> file;
	bool haveFile = strcmp(argv[1], "-") != 0;
	if (haveFile && !read_file(argv[1], file)) {
		fprintf(stderr, "cannot read %s\n", argv[1]);
		return 1;
	}
	Screen screen(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]));
	bool cached = run(haveFile ? &file : NULL, screen, atoi(argv[5]));
	printf("%s\n", cached ? "cached panel used" : "built-in placement (no valid cache)");
	return screen.WritePPM(argv[6]) ? 0 : 1;
}
