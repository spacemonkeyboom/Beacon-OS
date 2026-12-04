/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * Plug-in entry and decoder selection. Haiku hands a format to the first
 * decoder that lists it (AddOnManager::_FindDecoder, add-on directories
 * in find_paths order, first match wins) and never falls back when that
 * decoder's Setup() fails. So this add-on lists H.264 only where the
 * hardware answers, and its decoder carries its own software fallback (it
 * loads the ffmpeg add-on's decoder when the hardware cannot be used).
 *
 * Written from Haiku's media plug-in headers and the Beacon driver header.
 * The "claim nothing without the device" idea is the one air/OS's nvdec and
 * sunxi_cedar add-ons use (MIT); no code from them is copied.
 */


#include "Wave511Plugin.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <new>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <Architecture.h>
#include <FindDirectory.h>
#include <OS.h>
#include <image.h>

#include "Mp4Reader.h"
#include "Wave511Decoder.h"
#include "wave511_ioctl.h"


static pthread_once_t sProbeOnce = PTHREAD_ONCE_INIT;
static bool sHardwarePresent = false;
static pthread_once_t sFormatOnce = PTHREAD_ONCE_INIT;
static media_format sFormat;
static status_t sFormatStatus = B_ERROR;


void
wave511_log(const char* format, ...)
{
	static int sEnabled = -1;
	if (sEnabled < 0) {
		const char* env = getenv("BEACON_WAVE511_DEBUG");
		sEnabled = env != NULL && env[0] != '\0' && env[0] != '0';
	}
	if (!sEnabled)
		return;

	va_list args;
	va_start(args, format);
	fprintf(stderr, "wave511_h264: ");
	vfprintf(stderr, format, args);
	fputc('\n', stderr);
	va_end(args);
}


static void
make_format()
{
	media_format_description description;
	memset((void*)&description, 0, sizeof(description));
	description.family = B_MISC_FORMAT_FAMILY;
	description.u.misc.file_format = 'ffmp';
	description.u.misc.codec = WAVE511_FFMPEG_CODEC_H264;

	media_format format;
	format.Clear();
	format.type = B_MEDIA_ENCODED_VIDEO;
	format.require_flags = 0;
	format.deny_flags = B_MEDIA_MAUI_UNDEFINED_FLAGS;

	BMediaFormats formats;
	sFormatStatus = formats.InitCheck();
	if (sFormatStatus != B_OK)
		return;

	// Look the description up first. FormatManager::MakeFormatFor() hands
	// out a NEW encoding on every call (no de-duplication), and the
	// AddOnManager unloads this add-on after registering it, so our static
	// cache is gone when the add-on is loaded again for reading: a second
	// MakeFormatFor() would give the reader's chunks an encoding no
	// registered decoder matches ("no decoder installed", board
	// 2026-12-04). The lookup also reuses the ffmpeg add-on's encoding when
	// it registered H.264 before us.
	media_format existing;
	if (formats.GetFormatFor(description, &existing) == B_OK
		&& existing.type == B_MEDIA_ENCODED_VIDEO
		&& existing.u.encoded_video.encoding != 0) {
		sFormat = existing;
		wave511_log("format: reusing encoding %d",
			(int)existing.u.encoded_video.encoding);
		return;
	}

	sFormatStatus = formats.MakeFormatFor(&description, 1, &format);
	if (sFormatStatus == B_OK) {
		sFormat = format;
		wave511_log("format: registered encoding %d",
			(int)format.u.encoded_video.encoding);
	}
}


status_t
wave511_h264_format(media_format* format)
{
	pthread_once(&sFormatOnce, make_format);
	if (sFormatStatus == B_OK)
		*format = sFormat;
	return sFormatStatus;
}


// One node: true if it speaks our ioctls and the firmware runs (or the
// node is busy, i.e. another decoder in some process already uses it).
static bool
probe_node(const char* path)
{
	int fd = open(path, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		status_t error = errno;
		wave511_log("probe %s: open: %s", path, strerror(error));
		return error == B_BUSY;
	}

	bool usable = false;
	wave511_info info;
	memset(&info, 0, sizeof(info));
	if (ioctl(fd, WAVE511_GET_INFO, &info, sizeof(info)) == 0
		&& info.version >= WAVE511_IOCTL_MIN_VERSION
		&& (info.version == 6 || info.min_version <= WAVE511_IOCTL_VERSION)) {
		if (info.firmware_running)
			usable = true;
		else {
			// ~110 ms once per boot. After a failed init the driver keeps
			// the block in reset and answers B_BUSY until reboot.
			usable = ioctl(fd, WAVE511_LOAD_FIRMWARE, NULL, 0) == 0;
			if (!usable) {
				wave511_log("probe %s: LOAD_FIRMWARE: %s", path,
					strerror(errno));
			}
		}
	} else
		wave511_log("probe %s: GET_INFO refused or old version", path);

	close(fd);
	return usable;
}


static void
probe_hardware()
{
	const char* env = getenv("BEACON_WAVE511");
	if (env != NULL && strcmp(env, "0") == 0) {
		wave511_log("disabled by BEACON_WAVE511=0");
		return;
	}

	DIR* dir = opendir(WAVE511_DEVICE_DIR);
	if (dir == NULL)
		return;
	struct dirent* entry;
	while ((entry = readdir(dir)) != NULL) {
		if (entry->d_name[0] == '.')
			continue;
		char path[B_PATH_NAME_LENGTH];
		snprintf(path, sizeof(path), WAVE511_DEVICE_DIR "/%s",
			entry->d_name);
		if (probe_node(path)) {
			sHardwarePresent = true;
			break;
		}
	}
	closedir(dir);
	wave511_log("hardware %s", sHardwarePresent ? "present" : "absent");
}


bool
wave511_hardware_present()
{
	pthread_once(&sProbeOnce, probe_hardware);
	return sHardwarePresent;
}


bool
wave511_ffmpeg_addon_present()
{
	char** paths = NULL;
	size_t count = 0;
	if (find_paths_etc(get_architecture(), B_FIND_PATH_ADD_ONS_DIRECTORY,
			"media/plugins/ffmpeg", B_FIND_PATH_EXISTING_ONLY, &paths,
			&count) != B_OK) {
		return false;
	}
	free(paths);
	return count > 0;
}


// #pragma mark - Wave511Plugin


Decoder*
Wave511Plugin::NewDecoder(uint index)
{
	return new(std::nothrow) Wave511Decoder();
}


status_t
Wave511Plugin::GetSupportedFormats(media_format** _formats, size_t* _count)
{
	static media_format sFormats[1];
	*_formats = sFormats;
	*_count = 0;

	// Claim nothing without working hardware, so H.264 stays with the
	// ffmpeg add-on on every other board (and when the firmware failed).
	if (!wave511_hardware_present())
		return B_OK;
	if (wave511_h264_format(&sFormats[0]) != B_OK)
		return B_OK;
	*_count = 1;
	return B_OK;
}


Reader*
Wave511Plugin::NewReader()
{
	return new(std::nothrow) Mp4Reader();
}


MediaPlugin*
instantiate_plugin()
{
	return new(std::nothrow) Wave511Plugin();
}
