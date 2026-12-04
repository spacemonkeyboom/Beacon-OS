/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * Media-kit add-on: H.264 decoding on the StarFive JH7110 Wave511 block
 * through /dev/video/wave511/<n> (docs/beacon/WAVE511-DECODE.md), plus a
 * minimal MP4 reader for systems without the ffmpeg add-on.
 */
#ifndef WAVE511_PLUGIN_H
#define WAVE511_PLUGIN_H


#include <MediaFormats.h>

#include "DecoderPlugin.h"
#include "ReaderPlugin.h"


#define WAVE511_DEVICE_DIR		"/dev/video/wave511"
// libavcodec's AV_CODEC_ID_H264 (stable since 2003). The ffmpeg add-on
// describes H.264 as B_MISC_FORMAT_FAMILY / 'ffmp' / codec id, so using the
// same description gives the same media_format encoding: chunks from the
// ffmpeg reader match this decoder, and chunks from our reader match the
// ffmpeg decoder (the software fallback).
#define WAVE511_FFMPEG_CODEC_H264	27


class Wave511Plugin : public DecoderPlugin, public ReaderPlugin {
public:
	virtual	Decoder*			NewDecoder(uint index);
	virtual	status_t			GetSupportedFormats(media_format** formats,
									size_t* count);
	virtual	Reader*				NewReader();
};


// The encoded H.264 format (cached after the first call).
status_t	wave511_h264_format(media_format* format);

// True when the decoder can run in this process: a node under
// /dev/video/wave511 accepts the version-6/7 ioctls and the firmware runs
// (it is loaded on the first probe). Busy nodes count as present. The
// answer is computed once per process. BEACON_WAVE511=0 forces false.
bool		wave511_hardware_present();

// True when Haiku's ffmpeg add-on is installed (any add-on directory).
bool		wave511_ffmpeg_addon_present();

// Debug output, enabled with BEACON_WAVE511_DEBUG=1.
void		wave511_log(const char* format, ...)
				__attribute__((format(printf, 1, 2)));


#endif	// WAVE511_PLUGIN_H
