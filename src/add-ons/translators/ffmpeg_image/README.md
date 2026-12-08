<!-- SPDX-License-Identifier: MIT -->
# FFmpegImageTranslator (Beacon)

One translator for the still-image formats Haiku has no translator for on
Beacon's images, decoded by the system FFmpeg 4.3 libraries (LGPL v3,
linked dynamically): TIFF, JPEG 2000 (codestream and JP2), DDS, OpenEXR,
XPM, DPX, JPEG-LS, PAM/PBM, Pictor, QuickDraw PICT, Sun raster, XWD, and
every PCX variant. Read only; output is B_RGBA32.

* Only FFmpeg's image "pipe" demuxers are accepted, so video and audio
  files are never claimed (Tracker's video thumbnails use the Media Kit).
* Quality/capability 0.3, below every native translator: when a native
  translator reads a file (JPEG, PNG, GIF, PSD, ...), it wins.
* Probe: at most 64 KiB is read to identify a file.
* Needs: `libavformat.so.58`, `libavcodec.so.58`, `libavutil.so.56`,
  `libswscale.so.5`.
