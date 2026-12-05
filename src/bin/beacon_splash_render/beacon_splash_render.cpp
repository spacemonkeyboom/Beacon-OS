/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT License.
 *
 * beacon_splash_render: renders the boot splash panel, a "System Starting"
 * window drawn with the current window decorator, the user's fonts and the
 * user's window colours, around the Beacon splash artwork, and writes it to
 * /boot/system/settings/beacon/splash/panel.bsp for the boot loader (which
 * cannot render fonts or read app_server settings itself).
 *
 * See README.md next to this file and docs/beacon/SPLASH.md.
 */


#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <Application.h>
#include <Bitmap.h>
#include <BitmapStream.h>
#include <Directory.h>
#include <File.h>
#include <FindDirectory.h>
#include <Font.h>
#include <image.h>
#include <InterfaceDefs.h>
#include <MessageRunner.h>
#include <OS.h>
#include <Path.h>
#include <Roster.h>
#include <Screen.h>
#include <String.h>
#include <TranslationUtils.h>
#include <TranslatorFormats.h>
#include <TranslatorRoster.h>
#include <Window.h>

#include <DecoratorPrivate.h>

#include "DecoratorRender.h"


extern status_t get_subpixel_antialiasing(bool* subpix);
extern status_t get_hinting_mode(uint8* hinting);
extern status_t get_average_weight(uint8* averageWeight);


static const char* kSignature = "application/x-vnd.Beacon-splash-render";
static const uint32 kRendererVersion = 1;
	// bump when the layout or drawing changes, so caches are redone

static const char* kDefaultTitle = "System Starting";
static const char* kEmblemFile = "emblem_lighthouse.png";
static const char* kWordmarkFile = "beacon_wordmark_transparent.png";

// contract with the boot loader (docs/beacon/SPLASH.md)
static const uint32 kBSPVersion = 1;
static const int32 kMaxWidth = 1024;
static const int32 kMaxHeight = 768;

// built-in stage icon row of the loader
// (headers/private/kernel/boot/images-beacon-splash.h: 504 x 192, the lit
// and unlit halves stacked, 7 pieces of 72 px)
static const int32 kIconRowWidth = 504;
static const int32 kIconRowHeight = 96;

// desktop colour the loader fills behind the splash
// (BEACON_SPLASH_BACKGROUND_RGB in images-beacon-splash.h)
static const rgb_color kSplashBackground = { 0x4c, 0x65, 0x83, 255 };

static const uint32 kMsgCheck = 'chek';


struct Options {
	Options()
		:
		force(false),
		watch(false),
		buttons(false),
		verbose(false),
		title(kDefaultTitle),
		screenWidth(0),
		screenHeight(0)
	{
	}

	bool		force;
	bool		watch;
	bool		buttons;
	bool		verbose;
	BString		title;
	BString		output;
	BString		preview;
	BString		artDir;
	BString		decorator;
	int32		screenWidth;
	int32		screenHeight;
};


struct Layout {
	float		scale;
	int32		contentWidth;
	int32		contentHeight;
	int32		gap;
};


//	#pragma mark - helpers


static uint64
fnv1a(uint64 hash, const void* data, size_t size)
{
	const uint8* bytes = (const uint8*)data;
	for (size_t i = 0; i < size; i++) {
		hash ^= bytes[i];
		hash *= 0x100000001b3ULL;
	}
	return hash;
}


static void
font_description(const BFont& font, BString& out)
{
	font_family family;
	font_style style;
	font.GetFamilyAndStyle(&family, &style);
	out.SetToFormat("%s/%s/%.2f", family, style, font.Size());
}


static status_t
default_paths(Options& options)
{
	BPath path;
	if (options.output.IsEmpty()) {
		status_t status = find_directory(B_SYSTEM_SETTINGS_DIRECTORY, &path);
		if (status != B_OK)
			return status;
		path.Append("beacon/splash/panel.bsp");
		options.output = path.Path();
	}
	if (options.artDir.IsEmpty()) {
		status_t status = find_directory(B_SYSTEM_DATA_DIRECTORY, &path);
		if (status != B_OK)
			return status;
		path.Append("beacon/splash");
		options.artDir = path.Path();
	}
	return B_OK;
}


/*!	Collects every input that changes the picture into one text block; its
	hash decides whether the cached panel is still valid.
*/
static void
describe_inputs(const Options& options, const BString& decorator,
	BString& text)
{
	text.SetToFormat("renderer %" B_PRIu32 "\nbsp %" B_PRIu32 "\n",
		kRendererVersion, kBSPVersion);
	text << "title " << options.title << "\n";
	text << "buttons " << (options.buttons ? 1 : 0) << "\n";
	text << "decorator " << decorator << "\n";

	BString font;
	font_description(*be_plain_font, font);
	text << "plain " << font << "\n";
	font_description(*be_bold_font, font);
	text << "bold " << font << "\n";

	for (int32 which = 1; which <= 64; which++) {
		rgb_color color = ui_color((color_which)which);
		text << BString().SetToFormat("color %" B_PRId32 " %02x%02x%02x%02x\n",
			which, color.red, color.green, color.blue, color.alpha);
	}

	bool subpixel = false;
	uint8 hinting = 0, weight = 0;
	get_subpixel_antialiasing(&subpixel);
	get_hinting_mode(&hinting);
	get_average_weight(&weight);
	text << BString().SetToFormat("aa %d %u %u\n", subpixel, hinting, weight);

	text << BString().SetToFormat("screen %" B_PRId32 "x%" B_PRId32 "\n",
		options.screenWidth, options.screenHeight);

	const char* files[] = { kEmblemFile, kWordmarkFile };
	for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
		BString path = options.artDir;
		path << "/" << files[i];
		struct stat st;
		if (stat(path.String(), &st) == 0) {
			text << BString().SetToFormat("art %s %lld %lld\n", files[i],
				(long long)st.st_size, (long long)st.st_mtime);
		} else
			text << "art " << files[i] << " missing\n";
	}
}


static BString
inputs_hash(const BString& text)
{
	uint64 hash = fnv1a(0xcbf29ce484222325ULL, text.String(), text.Length());
	BString out;
	out.SetToFormat("%016llx", (unsigned long long)hash);
	return out;
}


static bool
cache_is_current(const Options& options, const BString& hash)
{
	struct stat st;
	if (stat(options.output.String(), &st) != 0)
		return false;

	BString inputsPath = options.output;
	inputsPath << ".inputs";
	FILE* file = fopen(inputsPath.String(), "r");
	if (file == NULL)
		return false;
	char line[64] = "";
	bool current = fgets(line, sizeof(line), file) != NULL
		&& strncmp(line, "hash ", 5) == 0
		&& strncmp(line + 5, hash.String(), hash.Length()) == 0;
	fclose(file);
	return current;
}


static status_t
make_parent_directory(const char* filePath)
{
	BPath path(filePath);
	BPath parent;
	if (path.InitCheck() != B_OK || path.GetParent(&parent) != B_OK)
		return B_BAD_VALUE;
	status_t status = create_directory(parent.Path(), 0755);
	return status == B_FILE_EXISTS ? B_OK : status;
}


static void
sync_parent_directory(const char* filePath)
{
	BPath path(filePath);
	BPath parent;
	if (path.GetParent(&parent) != B_OK)
		return;
	int fd = open(parent.Path(), O_RDONLY);
	if (fd >= 0) {
		fsync(fd);
		close(fd);
	}
}


/*!	Writes \a size bytes to \a path atomically: temp file, fsync, rename. */
static status_t
write_atomically(const char* path, const void* header, size_t headerSize,
	const void* data, size_t dataSize)
{
	BString temp = path;
	temp << ".tmp";

	int fd = open(temp.String(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return errno;

	status_t status = B_OK;
	if (write(fd, header, headerSize) != (ssize_t)headerSize
		|| (dataSize > 0
			&& write(fd, data, dataSize) != (ssize_t)dataSize)) {
		status = errno != 0 ? errno : B_IO_ERROR;
	}
	if (status == B_OK && fsync(fd) != 0)
		status = errno;
	close(fd);

	if (status == B_OK && rename(temp.String(), path) != 0)
		status = errno;
	if (status != B_OK)
		unlink(temp.String());
	else
		sync_parent_directory(path);
	return status;
}


//	#pragma mark - artwork


/*!	Loads a PNG as premultiplied float RGBA (B, G, R, A order, 0..1). */
static float*
load_art(const char* path, int32& width, int32& height)
{
	BBitmap* bitmap = BTranslationUtils::GetBitmapFile(path);
	if (bitmap == NULL)
		return NULL;

	color_space space = bitmap->ColorSpace();
	if (space != B_RGBA32 && space != B_RGB32) {
		BBitmap* converted = new(std::nothrow) BBitmap(bitmap->Bounds(), 0,
			B_RGBA32);
		if (converted == NULL || converted->ImportBits(bitmap) != B_OK) {
			delete converted;
			delete bitmap;
			return NULL;
		}
		delete bitmap;
		bitmap = converted;
		space = B_RGBA32;
	}

	width = bitmap->Bounds().IntegerWidth() + 1;
	height = bitmap->Bounds().IntegerHeight() + 1;
	float* pixels = (float*)malloc(sizeof(float) * 4 * width * height);
	if (pixels == NULL) {
		delete bitmap;
		return NULL;
	}

	const uint8* bits = (const uint8*)bitmap->Bits();
	int32 bpr = bitmap->BytesPerRow();
	for (int32 y = 0; y < height; y++) {
		const uint8* s = bits + y * bpr;
		float* d = pixels + 4 * y * width;
		for (int32 x = 0; x < width; x++, s += 4, d += 4) {
			float a = space == B_RGBA32 ? s[3] / 255.0f : 1.0f;
			d[0] = s[0] / 255.0f * a;
			d[1] = s[1] / 255.0f * a;
			d[2] = s[2] / 255.0f * a;
			d[3] = a;
		}
	}
	delete bitmap;
	return pixels;
}


/*!	Box-filter (exact area average) resampling of premultiplied RGBA, one
	axis at a time. Good for the downscaling the splash needs.
*/
static float*
resample_axis(const float* src, int32 srcW, int32 srcH, int32 dstW,
	int32 dstH, bool horizontal)
{
	float* dst = (float*)calloc((size_t)4 * dstW * dstH, sizeof(float));
	if (dst == NULL)
		return NULL;

	int32 srcLen = horizontal ? srcW : srcH;
	int32 dstLen = horizontal ? dstW : dstH;
	int32 lines = horizontal ? srcH : srcW;
	float ratio = (float)srcLen / dstLen;

	for (int32 line = 0; line < lines; line++) {
		for (int32 i = 0; i < dstLen; i++) {
			float start = i * ratio;
			float end = start + ratio;
			float acc[4] = { 0, 0, 0, 0 };
			float total = 0;
			for (int32 j = (int32)floorf(start); j < end && j < srcLen; j++) {
				float w = fminf(end, j + 1.0f) - fmaxf(start, (float)j);
				if (w <= 0)
					continue;
				const float* s = horizontal
					? src + 4 * (line * srcW + j) : src + 4 * (j * srcW + line);
				for (int c = 0; c < 4; c++)
					acc[c] += s[c] * w;
				total += w;
			}
			float* d = horizontal
				? dst + 4 * (line * dstW + i) : dst + 4 * (i * dstW + line);
			for (int c = 0; c < 4; c++)
				d[c] = total > 0 ? acc[c] / total : 0;
		}
	}
	return dst;
}


static float*
resample(const float* src, int32 srcW, int32 srcH, int32 dstW, int32 dstH)
{
	float* tmp = resample_axis(src, srcW, srcH, dstW, srcH, true);
	if (tmp == NULL)
		return NULL;
	float* dst = resample_axis(tmp, dstW, srcH, dstW, dstH, false);
	free(tmp);
	return dst;
}


/*!	Draws premultiplied \a art over the BGRA panel at (left, top). */
static void
composite(uint8* panel, int32 panelW, int32 panelH, const float* art,
	int32 artW, int32 artH, int32 left, int32 top)
{
	for (int32 y = 0; y < artH; y++) {
		int32 py = top + y;
		if (py < 0 || py >= panelH)
			continue;
		for (int32 x = 0; x < artW; x++) {
			int32 px = left + x;
			if (px < 0 || px >= panelW)
				continue;
			const float* s = art + 4 * (y * artW + x);
			uint8* d = panel + 4 * (py * panelW + px);
			for (int c = 0; c < 3; c++) {
				float v = s[c] * 255.0f + d[c] * (1.0f - s[3]);
				d[c] = (uint8)fminf(255.0f, fmaxf(0.0f, v + 0.5f));
			}
		}
	}
}


struct Art {
	Art() : pixels(NULL), width(0), height(0) {}
	~Art() { free(pixels); }

	float*	pixels;
	int32	width;
	int32	height;
};


static bool
scale_art(Art& art, int32 width, int32 height)
{
	if (width < 1 || height < 1)
		return false;
	float* scaled = resample(art.pixels, art.width, art.height, width, height);
	if (scaled == NULL)
		return false;
	free(art.pixels);
	art.pixels = scaled;
	art.width = width;
	art.height = height;
	return true;
}


//	#pragma mark - layout


/*!	The window body at scale 1 (a 1920x1080 boot screen) is 500 x 250; it
	shrinks with the screen so the window, the gap and the fixed-size stage
	icon row always fit.
*/
static Layout
layout_for_scale(float scale)
{
	Layout layout;
	layout.scale = scale;
	layout.contentWidth = (int32)roundf(500 * scale);
	layout.contentHeight = (int32)roundf(250 * scale);
	layout.gap = (int32)roundf(40 * scale);
	if (layout.gap < 12)
		layout.gap = 12;
	return layout;
}


static float
scale_for_screen(int32 width, int32 height)
{
	float scale = fminf(width / 1440.0f, height / 900.0f);
	return fmaxf(0.4f, fminf(1.0f, scale));
}


//	#pragma mark - rendering


static status_t
write_preview(const char* path, const uint8* panel, int32 width,
	int32 height)
{
	// the panel over the splash desktop colour, with a margin, as it will
	// look at boot (minus the stage icons, which the loader draws)
	const int32 margin = 24;
	BBitmap* bitmap = new(std::nothrow) BBitmap(BRect(0, 0,
		width + 2 * margin - 1, height + 2 * margin - 1), B_RGBA32);
	if (bitmap == NULL || bitmap->InitCheck() != B_OK) {
		delete bitmap;
		return B_NO_MEMORY;
	}

	uint8* bits = (uint8*)bitmap->Bits();
	int32 bpr = bitmap->BytesPerRow();
	for (int32 y = 0; y < height + 2 * margin; y++) {
		uint8* d = bits + y * bpr;
		for (int32 x = 0; x < width + 2 * margin; x++, d += 4) {
			d[0] = kSplashBackground.blue;
			d[1] = kSplashBackground.green;
			d[2] = kSplashBackground.red;
			d[3] = 255;
			int32 px = x - margin, py = y - margin;
			if (px < 0 || py < 0 || px >= width || py >= height)
				continue;
			const uint8* s = panel + 4 * (py * width + px);
			if (s[3] != 0) {
				d[0] = s[0];
				d[1] = s[1];
				d[2] = s[2];
			}
		}
	}

	BBitmapStream stream(bitmap);
	BFile file(path, B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	status_t status = file.InitCheck();
	if (status == B_OK) {
		status = BTranslatorRoster::Default()->Translate(&stream, NULL, NULL,
			&file, B_PNG_FORMAT);
	}
	BBitmap* detached = NULL;
	stream.DetachBitmap(&detached);
	delete detached;
	return status;
}


static status_t
render(const Options& options, const BString& decorator, const BString& hash,
	const BString& inputsText)
{
	// artwork (Grok-made, see data/artwork/beacon/CREDITS.md)
	Art emblem, wordmark;
	BString path = options.artDir;
	path << "/" << kEmblemFile;
	emblem.pixels = load_art(path.String(), emblem.width, emblem.height);
	path = options.artDir;
	path << "/" << kWordmarkFile;
	wordmark.pixels = load_art(path.String(), wordmark.width,
		wordmark.height);
	if (emblem.pixels == NULL || wordmark.pixels == NULL) {
		fprintf(stderr, "beacon_splash_render: artwork missing in %s\n",
			options.artDir.String());
		return B_ENTRY_NOT_FOUND;
	}

	int32 maxWidth = options.screenWidth < kMaxWidth
		? options.screenWidth : kMaxWidth;
	int32 maxHeight = options.screenHeight < kMaxHeight
		? options.screenHeight : kMaxHeight;

	DecorRenderParams params;
	params.decoratorPath = decorator.String();
	params.title = options.title.String();
	params.contentColor = ui_color(B_PANEL_BACKGROUND_COLOR);
	params.backgroundColor = kSplashBackground;
	params.windowFlags = B_NOT_MINIMIZABLE | B_NOT_RESIZABLE;
	if (!options.buttons)
		params.windowFlags |= B_NOT_CLOSABLE | B_NOT_ZOOMABLE;
		// by default a status window: no close / zoom buttons; never a
		// resize thumb
	params.plainFont = *be_plain_font;
	params.boldFont = *be_bold_font;
	params.fixedFont = *be_fixed_font;

	// find the largest scale at which everything fits the boot screen
	DecorRenderResult window;
	Layout layout;
	int32 panelWidth = 0, panelHeight = 0;
	for (float scale = scale_for_screen(options.screenWidth,
			options.screenHeight); ; scale -= 0.05f) {
		layout = layout_for_scale(scale);
		params.contentWidth = layout.contentWidth;
		params.contentHeight = layout.contentHeight;

		DecorRenderResult attempt;
		status_t status = render_decorated_window(params, attempt);
		if (status != B_OK) {
			fprintf(stderr, "beacon_splash_render: decorator: %s\n",
				strerror(status));
			return status;
		}
		panelWidth = attempt.width > kIconRowWidth
			? attempt.width : kIconRowWidth;
		panelHeight = attempt.height + layout.gap + kIconRowHeight;
		if ((panelWidth <= maxWidth && panelHeight <= maxHeight)
			|| scale <= 0.4f) {
			window.bits = attempt.bits;
			attempt.bits = NULL;
			window.width = attempt.width;
			window.height = attempt.height;
			window.bytesPerRow = attempt.bytesPerRow;
			window.contentRect = attempt.contentRect;
			window.decoratorUsed = attempt.decoratorUsed;
			break;
		}
	}
	if (panelWidth > kMaxWidth || panelHeight > kMaxHeight) {
		fprintf(stderr, "beacon_splash_render: panel %" B_PRId32 "x%"
			B_PRId32 " too large\n", panelWidth, panelHeight);
		return B_BAD_VALUE;
	}

	// the panel: window centred at the top, transparent row for the icons
	size_t panelSize = (size_t)panelWidth * 4 * panelHeight;
	uint8* panel = (uint8*)calloc(panelSize, 1);
	if (panel == NULL)
		return B_NO_MEMORY;
	int32 windowLeft = (panelWidth - window.width) / 2;
	for (int32 y = 0; y < window.height; y++) {
		memcpy(panel + 4 * (y * panelWidth + windowLeft),
			window.bits + y * window.bytesPerRow, window.width * 4);
	}

	// artwork in the window body: emblem left, wordmark right, both centred
	// vertically, like splash_v1 (data/artwork/beacon/splash_v1)
	BRect body = window.contentRect.OffsetByCopy(windowLeft, 0);
	int32 bodyW = body.IntegerWidth() + 1;
	int32 bodyH = body.IntegerHeight() + 1;
	int32 emblemH = (int32)roundf(bodyH * 0.80f);
	int32 emblemW = (int32)roundf((float)emblem.width * emblemH
		/ emblem.height);
	int32 margin = (int32)roundf(bodyW * 0.07f);
	int32 gap = (int32)roundf(bodyW * 0.06f);
	int32 wordW = bodyW - 2 * margin - emblemW - gap;
	int32 wordH = (int32)roundf((float)wordmark.height * wordW
		/ wordmark.width);
	if (!scale_art(emblem, emblemW, emblemH)
		|| !scale_art(wordmark, wordW, wordH)) {
		free(panel);
		return B_NO_MEMORY;
	}
	int32 left = (int32)body.left + margin;
	composite(panel, panelWidth, panelHeight, emblem.pixels, emblem.width,
		emblem.height, left, (int32)body.top + (bodyH - emblemH) / 2);
	composite(panel, panelWidth, panelHeight, wordmark.pixels, wordmark.width,
		wordmark.height, left + emblemW + gap,
		(int32)body.top + (bodyH - wordH) / 2);

	// header (little-endian; Beacon's targets are all little-endian)
	struct {
		char	magic[4];
		uint32	version;
		uint32	width;
		uint32	height;
		uint32	stride;
		int32	iconsX;
		int32	iconsY;
		uint32	iconSpacing;
	} _PACKED header;
	memcpy(header.magic, "BSPL", 4);
	header.version = B_HOST_TO_LENDIAN_INT32(kBSPVersion);
	header.width = B_HOST_TO_LENDIAN_INT32(panelWidth);
	header.height = B_HOST_TO_LENDIAN_INT32(panelHeight);
	header.stride = B_HOST_TO_LENDIAN_INT32(panelWidth * 4);
	header.iconsX = B_HOST_TO_LENDIAN_INT32((panelWidth - kIconRowWidth) / 2);
	header.iconsY = B_HOST_TO_LENDIAN_INT32(window.height + layout.gap);
	header.iconSpacing = 0;
	static_assert(sizeof(header) == 32, "BSP header must be 32 bytes");

	status_t status = make_parent_directory(options.output.String());
	if (status == B_OK) {
		status = write_atomically(options.output.String(), &header,
			sizeof(header), panel, panelSize);
	}
	if (status != B_OK) {
		fprintf(stderr, "beacon_splash_render: writing %s: %s\n",
			options.output.String(), strerror(status));
		free(panel);
		return status;
	}

	BString inputsPath = options.output;
	inputsPath << ".inputs";
	BString inputs;
	inputs << "hash " << hash << "\n";
	inputs << "decorator-used " << window.decoratorUsed << "\n";
	inputs << BString().SetToFormat("panel %" B_PRId32 "x%" B_PRId32
		" icons %" B_PRId32 ",%" B_PRId32 " scale %.2f\n", panelWidth,
		panelHeight, (panelWidth - kIconRowWidth) / 2,
		window.height + layout.gap, layout.scale);
	inputs << inputsText;
	write_atomically(inputsPath.String(), inputs.String(), inputs.Length(),
		NULL, 0);

	if (!options.preview.IsEmpty()) {
		status_t previewStatus = write_preview(options.preview.String(),
			panel, panelWidth, panelHeight);
		if (previewStatus != B_OK) {
			fprintf(stderr, "beacon_splash_render: preview %s: %s\n",
				options.preview.String(), strerror(previewStatus));
		}
	}

	if (options.verbose) {
		printf("wrote %s: %" B_PRId32 "x%" B_PRId32 ", icons at %" B_PRId32
			",%" B_PRId32 ", decorator %s\n", options.output.String(),
			panelWidth, panelHeight, (panelWidth - kIconRowWidth) / 2,
			window.height + layout.gap, window.decoratorUsed.String());
	}
	free(panel);
	return B_OK;
}


static int
run_once(Options options)
{
	if (default_paths(options) != B_OK) {
		fprintf(stderr, "beacon_splash_render: no settings directory\n");
		return 1;
	}

	if (options.screenWidth <= 0 || options.screenHeight <= 0) {
		BRect frame = BScreen(B_MAIN_SCREEN_ID).Frame();
		options.screenWidth = frame.IntegerWidth() + 1;
		options.screenHeight = frame.IntegerHeight() + 1;
		if (options.screenWidth <= 1 || options.screenHeight <= 1) {
			options.screenWidth = 1024;
			options.screenHeight = 768;
		}
	}

	BString decorator = options.decorator;
	if (decorator.IsEmpty() && !BPrivate::get_decorator(decorator))
		decorator = "Default";

	BString inputsText;
	describe_inputs(options, decorator, inputsText);
	BString hash = inputs_hash(inputsText);

	if (!options.force && options.preview.IsEmpty()
		&& cache_is_current(options, hash)) {
		if (options.verbose)
			printf("%s is current (%s)\n", options.output.String(),
				hash.String());
		return 0;
	}

	return render(options, decorator, hash, inputsText) == B_OK ? 0 : 1;
}


//	#pragma mark - watcher


/*!	Stays running for the session: re-checks the cache when the window
	colours change (B_COLORS_UPDATED reaches every application) and once a
	minute for fonts, decorator and screen size. Each check runs the tool once
	as a child process, so the font manager is only in memory while a panel is
	being rendered.
*/
class WatchApp : public BApplication {
public:
	WatchApp()
		:
		BApplication(kSignature),
		fChild(-1),
		fRunner(NULL)
	{
	}

	virtual void ReadyToRun()
	{
		_Check();
		SetPulseRate(60 * 1000000LL);
	}

	virtual void Pulse()
	{
		_Check();
	}

	virtual void DispatchMessage(BMessage* message, BHandler* handler)
	{
		if (message->what == B_COLORS_UPDATED) {
			// let Appearance finish (colours arrive one by one while a
			// slider moves), then check once
			delete fRunner;
			BMessage check(kMsgCheck);
			fRunner = new(std::nothrow) BMessageRunner(BMessenger(this),
				&check, 3 * 1000000LL, 1);
		}
		BApplication::DispatchMessage(message, handler);
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what == kMsgCheck) {
			_Check();
			return;
		}
		BApplication::MessageReceived(message);
	}

private:
	void _Check()
	{
		thread_info info;
		if (fChild >= 0 && get_thread_info(fChild, &info) == B_OK)
			return;
				// the previous check is still running

		app_info appInfo;
		if (GetAppInfo(&appInfo) != B_OK)
			return;
		BPath path(&appInfo.ref);
		const char* args[] = { path.Path(), NULL };
		fChild = load_image(1, args, (const char**)environ);
		if (fChild >= 0)
			resume_thread(fChild);
	}

	thread_id		fChild;
	BMessageRunner*	fRunner;
};


//	#pragma mark -


static void
usage(int status)
{
	fprintf(status == 0 ? stdout : stderr,
		"Usage: beacon_splash_render [options]\n"
		"Renders the boot splash window with the current decorator, fonts and\n"
		"colours and writes the boot loader's panel cache (panel.bsp).\n\n"
		"  -f, --force            render even if the cache is current\n"
		"  -w, --watch            stay running and refresh after changes\n"
		"  -o, --output <file>    write here instead of\n"
		"                         /boot/system/settings/beacon/splash/panel.bsp\n"
		"  -p, --preview <png>    also write a PNG preview (implies --force)\n"
		"  -a, --art-dir <dir>    artwork folder (default\n"
		"                         /boot/system/data/beacon/splash)\n"
		"  -t, --title <text>     window title (default \"%s\")\n"
		"  -b, --buttons          draw the close and zoom buttons\n"
		"  -d, --decorator <name> Default, FlatDecorator or BeDecorator\n"
		"                         (default: the one in use)\n"
		"  -s, --screen <WxH>     boot screen size (default: current mode)\n"
		"  -v, --verbose          say what was done\n", kDefaultTitle);
	exit(status);
}


int
main(int argc, char** argv)
{
	static struct option longOptions[] = {
		{ "force", no_argument, 0, 'f' },
		{ "watch", no_argument, 0, 'w' },
		{ "buttons", no_argument, 0, 'b' },
		{ "output", required_argument, 0, 'o' },
		{ "preview", required_argument, 0, 'p' },
		{ "art-dir", required_argument, 0, 'a' },
		{ "title", required_argument, 0, 't' },
		{ "decorator", required_argument, 0, 'd' },
		{ "screen", required_argument, 0, 's' },
		{ "verbose", no_argument, 0, 'v' },
		{ "help", no_argument, 0, 'h' },
		{ 0, 0, 0, 0 }
	};

	Options options;
	int c;
	while ((c = getopt_long(argc, argv, "fwbo:p:a:t:d:s:vh", longOptions,
			NULL)) != -1) {
		switch (c) {
			case 'f':
				options.force = true;
				break;
			case 'w':
				options.watch = true;
				break;
			case 'b':
				options.buttons = true;
				break;
			case 'o':
				options.output = optarg;
				break;
			case 'p':
				options.preview = optarg;
				break;
			case 'a':
				options.artDir = optarg;
				break;
			case 't':
				options.title = optarg;
				break;
			case 'd':
				options.decorator = optarg;
				break;
			case 's':
				if (sscanf(optarg, "%" B_SCNd32 "x%" B_SCNd32,
						&options.screenWidth, &options.screenHeight) != 2)
					usage(1);
				break;
			case 'v':
				options.verbose = true;
				break;
			case 'h':
				usage(0);
				break;
			default:
				usage(1);
		}
	}

	if (options.watch) {
		// The launch job does not "require" Deskbar (see data/launch/user);
		// start after it, so the login's own work comes first.
		system("/boot/system/bin/waitfor -m application/x-vnd.Be-TSKB");
		WatchApp app;
		app.Run();
		return 0;
	}

	// needed for app_server colours, fonts and the screen
	BApplication app(kSignature);
	return run_once(options);
}
