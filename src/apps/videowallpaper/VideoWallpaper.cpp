/*
 * Copyright 2026, The Beacon Project.
 * Distributed under the terms of the MIT License.
 *
 * VideoWallpaper: plays a video under the desktop on the hardware video
 * layer (video_overlay_ioctl.h: JH7110 DC8200, K1 Saturn).
 *
 * How it stays cheap:
 *  - decoding is the Media Kit's (FFmpeg add-on; H.264 on the Wave511
 *    hardware decoder), output B_YCbCr422, which the overlay scans out
 *    as is (no colour conversion on the CPU);
 *  - the picture goes into the overlay's uncached buffers (write-only,
 *    sequential), the DC8200 scales it to the screen and shows it UNDER
 *    the desktop in colour-key mode. The Desktop is painted the key colour
 *    with no picture, so icons and windows are drawn over the video by
 *    app_server as usual and nobody redraws anything per frame;
 *  - the decode thread runs at B_LOW_PRIORITY and sleeps until each
 *    frame's time;
 *  - it pauses while a window covers most of the screen, while the screen
 *    saver runs, and while the SoC is hot (jh7110_thermal, 68 C, resumes
 *    below 63 C).
 *
 * Usage:
 *   VideoWallpaper <file>   play <file> (and remember it)
 *   VideoWallpaper --login  play the remembered file if enabled
 *   VideoWallpaper --stop   stop and turn it off
 * Settings: ~/config/settings/Beacon/video_wallpaper (driver_settings:
 *   enabled true|false, file "<path>").
 */


#include <Application.h>
#include <Directory.h>
#include <Window.h>
#include <fs_attr.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <MediaFile.h>
#include <MediaTrack.h>
#include <Message.h>
#include <MessageRunner.h>
#include <Messenger.h>
#include <Node.h>
#include <OS.h>
#include <Path.h>
#include <Roster.h>
#include <Screen.h>
#include <String.h>
#include <be_apps/Tracker/Background.h>
#include <driver_settings.h>

#include <WindowInfo.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <video_overlay_ioctl.h>


static const char* kSignature = "application/x-vnd.Beacon-VideoWallpaper";
static const char* kTrackerSignature = "application/x-vnd.Be-TRAK";
static const rgb_color kKeyColor = { 16, 0, 16, 255 };
static const uint32 kKeyRGB = 0x100010;
static const float kHotC = 68.0f;
static const float kCoolC = 63.0f;
static const float kCoverFraction = 0.85f;
static const int kBufferCount = 3;


// #pragma mark - settings


static BPath
settings_path(const char* leaf)
{
	BPath path;
	find_directory(B_USER_SETTINGS_DIRECTORY, &path, true);
	path.Append("Beacon");
	create_directory(path.Path(), 0755);
	path.Append(leaf);
	return path;
}


static void
write_settings(bool enabled, const char* file)
{
	BPath path = settings_path("video_wallpaper");
	FILE* out = fopen(path.Path(), "w");
	if (out == NULL)
		return;
	fprintf(out, "# Beacon video wallpaper (VideoWallpaper)\n");
	fprintf(out, "enabled %s\n", enabled ? "true" : "false");
	if (file != NULL && file[0] != '\0') {
		BString escaped(file);
		escaped.CharacterEscape("\"\\", '\\');
		fprintf(out, "file \"%s\"\n", escaped.String());
	}
	fclose(out);
}


static bool
read_settings(BString& file)
{
	BPath path = settings_path("video_wallpaper");
	void* handle = load_driver_settings(path.Path());
	if (handle == NULL)
		return false;
	bool enabled = get_driver_boolean_parameter(handle, "enabled", false,
		false);
	const char* value = get_driver_parameter(handle, "file", NULL, NULL);
	if (value != NULL)
		file = value;
	unload_driver_settings(handle);
	return enabled && file.Length() > 0;
}


// #pragma mark - desktop


/*!	Paints every workspace the key colour and takes the picture off the
	Desktop, remembering both so they come back on exit (also after a
	crash: the saved state is a file, restored by the next start).
*/
class DesktopState {
public:
	DesktopState()
		:
		fSaved(false)
	{
	}

	status_t Take()
	{
		RestoreLeftovers();

		BPath desktop;
		if (find_directory(B_DESKTOP_DIRECTORY, &desktop) != B_OK)
			return B_ERROR;
		BNode node(desktop.Path());
		attr_info info;
		BMessage state;
		if (node.GetAttrInfo(B_BACKGROUND_INFO, &info) == B_OK
			&& info.size > 0 && info.size < 1024 * 1024) {
			char* buffer = new char[info.size];
			if (node.ReadAttr(B_BACKGROUND_INFO, info.type, 0, buffer,
					info.size) == info.size)
				state.AddData("bgndimginfo", B_RAW_TYPE, buffer, info.size);
			delete[] buffer;
		}
		BScreen screen;
		for (int32 i = 0; i < count_workspaces(); i++) {
			rgb_color color = screen.DesktopColor(i);
			state.AddData("color", B_RGB_COLOR_TYPE, &color, sizeof(color));
		}
		if (!Save(state))
			return B_ERROR;
		fSaved = true;

		BMessage plain;
		plain.AddString(B_BACKGROUND_IMAGE, "");
		plain.AddInt32(B_BACKGROUND_WORKSPACES, (int32)0xffffffff);
		plain.AddPoint(B_BACKGROUND_ORIGIN, BPoint(0, 0));
		plain.AddInt32(B_BACKGROUND_MODE, B_BACKGROUND_MODE_SCALED);
		plain.AddBool(B_BACKGROUND_ERASE_TEXT, true);
		WriteBackground(node, plain);
		for (int32 i = 0; i < count_workspaces(); i++)
			screen.SetDesktopColor(kKeyColor, i, false);
		NotifyTracker();
		return B_OK;
	}

	void Give()
	{
		if (fSaved)
			RestoreLeftovers();
		fSaved = false;
	}

private:
	static bool Save(const BMessage& state)
	{
		BPath path = settings_path("video_wallpaper.desktop");
		BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
		return file.InitCheck() == B_OK && state.Flatten(&file) == B_OK;
	}

	static void RestoreLeftovers()
	{
		BPath path = settings_path("video_wallpaper.desktop");
		BFile file(path.Path(), B_READ_ONLY);
		BMessage state;
		if (file.InitCheck() != B_OK || state.Unflatten(&file) != B_OK)
			return;

		BPath desktop;
		if (find_directory(B_DESKTOP_DIRECTORY, &desktop) == B_OK) {
			BNode node(desktop.Path());
			const void* data;
			ssize_t size;
			if (state.FindData("bgndimginfo", B_RAW_TYPE, &data, &size)
					== B_OK)
				node.WriteAttr(B_BACKGROUND_INFO, B_MESSAGE_TYPE, 0, data,
					size);
			else
				node.RemoveAttr(B_BACKGROUND_INFO);
		}
		BScreen screen;
		const void* data;
		ssize_t size;
		for (int32 i = 0; state.FindData("color", B_RGB_COLOR_TYPE, i, &data,
				&size) == B_OK && size == sizeof(rgb_color); i++)
			screen.SetDesktopColor(*(const rgb_color*)data, i, false);
		NotifyTracker();
		BEntry(path.Path()).Remove();
	}

	static void WriteBackground(BNode& node, const BMessage& message)
	{
		ssize_t size = message.FlattenedSize();
		char* buffer = new char[size];
		if (message.Flatten(buffer, size) == B_OK)
			node.WriteAttr(B_BACKGROUND_INFO, B_MESSAGE_TYPE, 0, buffer, size);
		delete[] buffer;
	}

	static void NotifyTracker()
	{
		BMessenger tracker(kTrackerSignature);
		BMessage restore(B_RESTORE_BACKGROUND_IMAGE);
		tracker.SendMessage(&restore);
	}

	bool fSaved;
};


// #pragma mark - pause conditions


static float
soc_temperature()
{
	int fd = open("/dev/power/jh7110_thermal/0", O_RDONLY);
	if (fd < 0)
		return 0;
	char buffer[512];
	ssize_t bytes = read(fd, buffer, sizeof(buffer) - 1);
	close(fd);
	buffer[bytes > 0 ? bytes : 0] = '\0';
	const char* current = strstr(buffer, "Current Temperature: ");
	float value = 0;
	if (current != NULL)
		sscanf(current + strlen("Current Temperature: "), "%f", &value);
	return value;
}


/*!	True when one ordinary window covers most of the screen on the current
	workspace (the video would not be seen).
*/
static bool
desktop_covered(BRect screenFrame)
{
	int32* tokens = NULL;
	int32 count = 0;
	if (BPrivate::get_window_order(current_workspace(), &tokens, &count)
			!= B_OK)
		return false;
	const float screenArea = screenFrame.Width() * screenFrame.Height();
	bool covered = false;
	for (int32 i = 0; i < count && !covered; i++) {
		client_window_info* info = get_window_info(tokens[i]);
		if (info == NULL)
			continue;
		if (info->show_hide_level <= 0 && !info->is_mini
			&& info->feel == B_NORMAL_WINDOW_FEEL) {
			BRect frame(info->window_left, info->window_top,
				info->window_right, info->window_bottom);
			frame = frame & screenFrame;
			if (frame.IsValid()
				&& frame.Width() * frame.Height()
					>= kCoverFraction * screenArea
				&& frame != screenFrame)
				covered = true;
			else if (frame == screenFrame) {
				// A full-screen window that is not the Desktop (the
				// Desktop is Tracker's and not B_NORMAL_WINDOW_FEEL).
				covered = true;
			}
		}
		free(info);
	}
	free(tokens);
	return covered;
}


// #pragma mark - player


class Player {
public:
	Player(const char* path)
		:
		fConvertRGB(false),
		fPath(path),
		fFile(NULL),
		fTrack(NULL),
		fOverlay(-1),
		fArea(-1),
		fBuffers(NULL),
		fScratch(NULL),
		fThread(-1),
		fQuit(false),
		fPaused(false)
	{
	}

	~Player()
	{
		Stop();
	}

	status_t Start()
	{
		entry_ref ref;
		status_t status = get_ref_for_path(fPath.String(), &ref);
		if (status != B_OK)
			return status;
		fFile = new BMediaFile(&ref);
		if ((status = fFile->InitCheck()) != B_OK)
			return status;

		for (int32 i = 0; i < fFile->CountTracks(); i++) {
			BMediaTrack* track = fFile->TrackAt(i);
			media_format format;
			if (track != NULL && track->EncodedFormat(&format) == B_OK
				&& format.type == B_MEDIA_ENCODED_VIDEO) {
				fTrack = track;
				break;
			}
			fFile->ReleaseTrack(track);
		}
		if (fTrack == NULL)
			return B_MEDIA_BAD_FORMAT;

		media_format format;
		format.type = B_MEDIA_RAW_VIDEO;
		format.u.raw_video = media_raw_video_format::wildcard;
		format.u.raw_video.display.format = B_YCbCr422;
		// Beacon: the FFmpeg add-on answers a YCbCr422 request with the
		// format it really gives (B_RGB32 on both the Wave511 and the
		// software path) and fails any second DecodedFormat() call on the
		// same file (B_ERROR, board test 2026-12-06). So take an RGB answer
		// as it is, and only ask again for RGB32 when the first call failed.
		status = fTrack->DecodedFormat(&format);
		if (status != B_OK) {
			format.type = B_MEDIA_RAW_VIDEO;
			format.u.raw_video = media_raw_video_format::wildcard;
			format.u.raw_video.display.format = B_RGB32;
			if ((status = fTrack->DecodedFormat(&format)) != B_OK)
				return status;
		}
		if (format.u.raw_video.display.format != B_YCbCr422) {
			// Some decoders only offer RGB: convert to YUY2 here.
			if (format.u.raw_video.display.format != B_RGB32
				&& format.u.raw_video.display.format != B_RGBA32) {
				fprintf(stderr, "VideoWallpaper: decoder gives neither "
					"YCbCr422 nor RGB32 (0x%x)\n",
					(unsigned)format.u.raw_video.display.format);
				return B_MEDIA_BAD_FORMAT;
			}
			fConvertRGB = true;
		}
		fWidth = format.u.raw_video.display.line_width;
		fHeight = format.u.raw_video.display.line_count;
		fDecodedRowBytes = format.u.raw_video.display.bytes_per_row;
		fFrameTime = format.u.raw_video.field_rate > 0
			? (bigtime_t)(1000000 / format.u.raw_video.field_rate) : 33333;

		fOverlay = open(VIDEO_OVERLAY_DEVICE, O_RDWR);
		if (fOverlay < 0 && errno == ENOENT) {
			// older JH7110 images publish only the dc8200 name
			fOverlay = open(VIDEO_OVERLAY_DC8200_DEVICE, O_RDWR);
		}
		if (fOverlay < 0) {
			fprintf(stderr, "VideoWallpaper: no overlay plane (%s)\n",
				strerror(errno));
			return B_DEV_NOT_READY;
		}
		video_overlay_alloc alloc = {};
		// RGB32 frames go to the overlay as XRGB as they are: no colour
		// conversion and, when the strides match, no copy either (the
		// decoder writes straight into the overlay buffer).
		alloc.format = fConvertRGB ? VIDEO_OVERLAY_FMT_XRGB : VIDEO_OVERLAY_FMT_YUY2;
		alloc.width = (fWidth + 1) & ~1;
		alloc.height = (fHeight + 1) & ~1;
		alloc.count = kBufferCount;
		if (ioctl(fOverlay, VIDEO_OVERLAY_ALLOC, &alloc, sizeof(alloc)) != 0
			|| alloc.count < 2) {
			fprintf(stderr, "VideoWallpaper: overlay ALLOC failed (%s)\n",
				strerror(errno));
			return B_NO_MEMORY;
		}
		fBufferCount = alloc.count;
		fBufferSize = alloc.buffer_size;
		fOverlayRowBytes = alloc.bytes_per_row;
		fArea = clone_area("video wallpaper", (void**)&fBuffers,
			B_ANY_ADDRESS, B_READ_AREA | B_WRITE_AREA, alloc.area);
		if (fArea < 0)
			return fArea;

		if (fDecodedRowBytes != fOverlayRowBytes) {
			fScratch = (uint8*)malloc(fDecodedRowBytes * fHeight);
			if (fScratch == NULL)
				return B_NO_MEMORY;

		}

		fThread = spawn_thread(&_PlayThread, "video wallpaper",
			B_LOW_PRIORITY, this);
		if (fThread < 0)
			return fThread;
		return resume_thread(fThread);
	}

	void Stop()
	{
		fQuit = true;
		if (fThread >= 0) {
			status_t result;
			wait_for_thread(fThread, &result);
			fThread = -1;
		}
		if (fArea >= 0)
			delete_area(fArea);
		fArea = -1;
		if (fOverlay >= 0)
			close(fOverlay);	// hides the overlay, restores registers
		fOverlay = -1;
		free(fScratch);
		fScratch = NULL;
		if (fFile != NULL && fTrack != NULL)
			fFile->ReleaseTrack(fTrack);
		fTrack = NULL;
		delete fFile;
		fFile = NULL;
	}

	void SetPaused(bool paused)
	{
		fPaused = paused;
	}

private:
	static status_t _PlayThread(void* self)
	{
		((Player*)self)->_Play();
		return B_OK;
	}

	bool _Configure(uint32 buffer)
	{
		BScreen screen;
		BRect frame = screen.Frame();
		video_overlay_config config = {};
		config.flags = VIDEO_OVERLAY_CONFIG_VISIBLE | VIDEO_OVERLAY_CONFIG_KEYED;
		config.buffer = buffer;
		config.src_width = fWidth & ~1;
		config.src_height = fHeight & ~1;
		config.dst_x = 0;
		config.dst_y = 0;
		config.dst_width = frame.IntegerWidth() + 1;
		config.dst_height = frame.IntegerHeight() + 1;
		config.key_low = kKeyRGB;
		config.key_high = kKeyRGB;
		config.background = 0;
		fScreenFrame = frame;
		return ioctl(fOverlay, VIDEO_OVERLAY_CONFIGURE, &config,
			sizeof(config)) == 0;
	}

	void _Play()
	{
		uint32 next = 0;
		bool configured = false;
		bigtime_t start = system_time();
		bigtime_t firstFrameTime = -1;

		while (!fQuit) {
			if (fPaused) {
				snooze(250000);
				firstFrameTime = -1;
				continue;
			}

			uint8* target = fBuffers + next * fBufferSize;
			uint8* decodeTo = fScratch != NULL ? fScratch : target;
			int64 frames = 1;
			media_header header;
			status_t status = fTrack->ReadFrames(decodeTo, &frames, &header);
			if (status != B_OK || frames < 1) {
				// end of the clip: loop
				bigtime_t when = 0;
				fTrack->SeekToTime(&when);
				firstFrameTime = -1;
				if (status != B_LAST_BUFFER_ERROR && status != B_OK)
					snooze(100000);
				continue;
			}
			if (fScratch != NULL) {
				// Sequential row copies into the uncached buffer.
				const uint32 rowBytes = min_c(fDecodedRowBytes,
					fOverlayRowBytes);
				for (uint32 y = 0; y < fHeight; y++) {
					memcpy(target + y * fOverlayRowBytes,
						fScratch + y * fDecodedRowBytes, rowBytes);
				}
			}

			// Pace by the stream's own time stamps.
			bigtime_t frameTime = header.start_time;
			if (firstFrameTime < 0) {
				firstFrameTime = frameTime;
				start = system_time();
			}
			bigtime_t due = start + (frameTime - firstFrameTime);
			if (due > system_time())
				snooze_until(due, B_SYSTEM_TIMEBASE);

			if (!configured || BScreen().Frame() != fScreenFrame)
				configured = _Configure(next);
			video_overlay_flip flip = {};
			flip.buffer = next;
			ioctl(fOverlay, VIDEO_OVERLAY_FLIP, &flip, sizeof(flip));
			next = (next + 1) % fBufferCount;
		}
	}

	bool			fConvertRGB;
	BString			fPath;
	BMediaFile*		fFile;
	BMediaTrack*	fTrack;
	uint32			fWidth;
	uint32			fHeight;
	uint32			fDecodedRowBytes;
	bigtime_t		fFrameTime;
	int				fOverlay;
	area_id			fArea;
	uint8*			fBuffers;
	uint8*			fScratch;
	uint32			fBufferCount;
	uint32			fBufferSize;
	uint32			fOverlayRowBytes;
	BRect			fScreenFrame;
	thread_id		fThread;
	volatile bool	fQuit;
	volatile bool	fPaused;
};


// #pragma mark - application


enum {
	kMsgCheck = 'chck'
};


class VideoWallpaperApp : public BApplication {
public:
	VideoWallpaperApp()
		:
		BApplication(kSignature),
		fPlayer(NULL),
		fPulse(NULL),
		fHot(false),
		fStopRequested(false)
	{
	}

	virtual void ArgvReceived(int32 argc, char** argv)
	{
		BString file;
		for (int32 i = 1; i < argc; i++) {
			if (strcmp(argv[i], "--stop") == 0) {
				BString remembered;
				read_settings(remembered);
				write_settings(false, remembered.String());
				fStopRequested = true;
				PostMessage(B_QUIT_REQUESTED);
				return;
			}
			if (strcmp(argv[i], "--login") == 0)
				continue;
			BPath path(argv[i]);
			if (path.InitCheck() == B_OK)
				file = path.Path();
		}
		if (file.Length() == 0)
			return;
		fFile = file;
		write_settings(true, fFile.String());
		if (fPlayer != NULL) {
			// Already playing (single launch): switch to the new file.
			fPlayer->Stop();
			delete fPlayer;
			fPlayer = NULL;
			_StartPlayer();
		}
	}

	virtual void ReadyToRun()
	{
		if (fStopRequested)
			return;
		if (fFile.Length() == 0 && !read_settings(fFile)) {
			PostMessage(B_QUIT_REQUESTED);
			return;
		}
		if (_StartPlayer() != B_OK) {
			PostMessage(B_QUIT_REQUESTED);
			return;
		}
		fDesktop.Take();
		BMessage check(kMsgCheck);
		fPulse = new BMessageRunner(be_app_messenger, &check, 500000);
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what != kMsgCheck) {
			BApplication::MessageReceived(message);
			return;
		}
		float temperature = soc_temperature();
		if (temperature >= kHotC)
			fHot = true;
		else if (temperature < kCoolC)
			fHot = false;
		// SCREEN_BLANKER_SIG (headers/private/screen_saver): a dot, not a
		// hyphen, after "Haiku" - the hyphenated name never matched.
		bool blanked = be_roster->IsRunning(
			"application/x-vnd.Haiku.screenblanker");
		if (fPlayer == NULL)
			return;
		fPlayer->SetPaused(fHot || blanked
			|| desktop_covered(BScreen().Frame()));
	}

	virtual bool QuitRequested()
	{
		delete fPulse;
		fPulse = NULL;
		if (fPlayer != NULL)
			fPlayer->Stop();
		delete fPlayer;
		fPlayer = NULL;
		fDesktop.Give();
		return true;
	}

private:
	status_t _StartPlayer()
	{
		fPlayer = new Player(fFile.String());
		status_t status = fPlayer->Start();
		if (status != B_OK) {
			fprintf(stderr, "VideoWallpaper: %s: %s\n", fFile.String(),
				strerror(status));
			delete fPlayer;
			fPlayer = NULL;
		}
		return status;
	}

	BString			fFile;
	Player*			fPlayer;
	BMessageRunner*	fPulse;
	DesktopState	fDesktop;
	bool			fHot;
	bool			fStopRequested;
};


int
main()
{
	VideoWallpaperApp app;
	app.Run();
	return 0;
}
