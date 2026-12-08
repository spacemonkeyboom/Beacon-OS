<!-- SPDX-License-Identifier: MIT -->
# Third-party code in FFmpegImageTranslator

No third-party source is copied here; all files are Beacon's (MIT). At run
time the translator links the system FFmpeg shared libraries
(`libavformat`, `libavcodec`, `libavutil`, `libswscale`; LGPL v3 build,
https://ffmpeg.org), which stay separate files under their own licence.
