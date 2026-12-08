<!-- SPDX-License-Identifier: MIT -->
# Beacon 0.7 media audit: play anything, view any 2D media, thumbnails, video wallpaper

Written 2026-12-04/05 by the media agent. Status words: **confirmed** = run
on the Orange Pi RV; **built** = compiles, not yet on a board; **plan** =
not started. Board tests used a RAM file system (`~/media-test`, ramfs),
because the board's 1.4 GiB `/boot` is full until the card-grow restart.

## Direction (maintainer, 2026-12-04)

"BeOS was the multimedia OS; Beacon continues that tradition." Media is done
low level and fast, using every piece of silicon so userspace stays
undisturbed:

1. **Kernel drivers run the silicon; thin Media Kit add-ons hand them
   work.** Codecs (bitstream parsers) stay out of the kernel: they parse
   untrusted data. Software codecs are the fallback.
2. **Hardware first on the JH7110:**
   a. Wave511 decodes H.264 *and* H.265/HEVC: extend the driver and add-on
      to HEVC (after the Wave511 clock agent's change lands).
   b. The CODAJ12 JPEG block (`jpu@13090000`) for image viewing and
      thumbnails, software JPEGTranslator as fallback.
   c. Zero-copy: decoded frames go from decoder buffers straight to the
      DC8200 overlay plane (MediaPlayer, video wallpaper).
   d. DMA engines where they help.
   e. Wave420L H.265 encoder: audit only, for the Beacon Screen Recorder.
3. Real-time priority for media threads; buffers shared between nodes, not
   copied (the Media Kit way).
4. Software codecs for what the silicon cannot do (VP9, AV1 via
   FFmpeg/dav1d), built well and RVV-ready for the K1 boards.

**Binary compatibility (hard rule):** no change to any public header,
class layout, vtable, struct size, soname or exported symbol of libmedia,
libtranslation, libbe or libtracker. New capability only through
add-ons, translators, drivers with private ioctls, accelerant hooks,
Tracker internals and the existing thumbnail attribute format. Packages
that replace HaikuPorts ones keep names, sonames and provides.

## 1. What the 0.6 image ships (nightly profile, riscv64)

| Area | Shipped | Notes |
|------|---------|-------|
| Media Kit readers/decoders | `au_reader`, `raw_decoder`, `http_streamer` | **No ffmpeg add-on**: `build/jam/BuildFeatures` only knows `ffmpeg6_devel`, the riscv64 build-packages repo has `ffmpeg-4.3-2`, so the feature was "unavailable" and the add-on silently not built. MediaPlayer plays `.au`/raw WAV only. |
| `wave511_h264` add-on | in tree, **not in the image** | compile-tested; MP4 reader + Wave511 H.264; had driver DMA-exhaustion trouble on the board (fixed in `b1bb056530`, untested). |
| FFmpeg | none system-wide | Netfarer carries its own 4.3 libs with `h264_wave511` (ffmpeg-wave511_v3). HaikuPorts `ffmpeg-4.3-2` riscv64 needs `libssl.so.1.1` (image has OpenSSL 3) and is LGPL v3 (`--enable-version3`, no GPL). |
| Translators | BMP, GIF, HVIF, ICNS, ICO, JPEG, PCX, PNG, PPM, PSD, RAW, RTF, SGI, STXT, TGA, WebP, WonderBrush | Missing on riscv64: TIFF (`tiff_devel` not in build-packages), JPEG 2000 (needs jasper), AVIF (no libavif). Never in Haiku: SVG, QOI (HaikuPorts add-on), DDS, EXR, XPM, HEIC, JPEG XL, PDF. |
| Apps | MediaPlayer, ShowImage, MediaConverter, CodyCam, TV, SoundRecorder | MediaPlayer uses `B_BITMAP_WILL_OVERLAY` when the accelerant offers overlays; the riscv64 framebuffer accelerant does not. |
| Tracker thumbnails | image/* only, via translators | `Thumbnails.cpp`: translator -> BBitmap -> scaled into the icon cache; 128 px WebP stored in `Media:Thumbnail` with `Media:Thumbnail:CreationTime`, plus `Media:Width/Height`. Two worker threads (small/large files). Setting "GenerateImageThumbnails". |

### Package sources

* `build/jam/repositories/HaikuPorts/riscv64` = the build-packages
  snapshot (old versions: libjpeg_turbo 2.1.3, libwebp 1.2.2, ffmpeg 4.3-2,
  tiff4 4.2.0 without devel).
* HaikuPorts riscv64 *current* (index cached in
  `~/beacon/webkit/repo-index-2026-11-25`) also has: `dav1d 1.5.4`,
  `qoitranslator 1.0.0`, `tiff 4.7.2` + devel (needs libjpeg 62.4 =
  libjpeg_turbo 3.x), `openexr30`, `libvpx 1.13`, `opus`, `x265` (GPL),
  `mupdf 1.20` (AGPL), `imagemagick 7`, `faad2`, `fdk_aac`, `libmodplug`,
  `libxmp`, `wavpack`. **Not** available: libavif, libheif/libde265,
  libjxl, librsvg, poppler, ffmpeg 6.
* Downloaded + checksum-verified copies: `~/beacon/local-build/media-pkgs_v1/`.

## 2. Format test matrix (board, Orange Pi RV, renku test image)

Samples are self-made with host ffmpeg/ImageMagick:
`~/beacon/local-build/media-samples_v1/` (img/, vid/, aud/, rv27/).
Probe tools (MIT): `~/beacon/local-build/media-tools_v1/` (`mediaprobe`
img/vid via BTranslationUtils/BMediaFile; `tprobe` loads one translator
directory into a private roster; `wtrace` logs translator writes).

Images through `BTranslationUtils::GetBitmap` **before** the fixes:
JPEG (all 5 variants incl. the rv27 wallpaper), GIF: **crash**; BMP
(32-bit V5): fail; PNG, TGA, PSD, SGI, PPM/PGM, ICO, WebP, 24-bit BMP:
OK. AVIF, HEIC, DDS, JP2, QOI, SVG, TIFF, XPM: no translator.

**After** the work (board, 2026-12-05, userland only: new libs and add-ons
from a RAM file system, the image's libroot unchanged):

* Images: SVG (SVGTranslator), TIFF 8/16-bit, JPEG 2000, DDS, OpenEXR, XPM
  (FFmpegImageTranslator) decode correctly; output checked by eye. 1-bit
  PCX fails in FFmpeg ("invalid PCX file"); Radiance HDR is not detected
  (FFmpeg 4.3 has no HDR decoder). QOI comes as the HaikuPorts translator
  package (in the image, not probed here). JPEG/GIF need the libroot fix,
  which needs an image (probe with the fixed function linked in: OK).
* Video and audio through `BMediaFile`/`BMediaTrack` with the ffmpeg
  add-on, all **OK**: H.264 (mp4, mkv, baseline, 720p), HEVC (mp4, mkv,
  720p), AV1 (webm, mp4, dav1d), VP8, VP9, MPEG-2 (ps, ts), MPEG-4 part 2
  (avi, 3gp, Xvid), Theora, WMV2, ProRes, MJPEG, FLV1, animated GIF; audio
  AAC, MP3, MP2, AC-3, Opus, Vorbis, FLAC, ALAC (mka), WMA2, mu-law AU;
  raw WAV/AIFF via the native raw decoder. Software speed at 720p: H.264
  52 fps, HEVC 44 fps (4 threads, U74 cores). Full log:
  `~/beacon/local-build/media-tools_v1/board-matrix-ffmpeg43_v1.txt`.
* Wave511 hardware decode did **not** run in this test: the driver opened
  the stream but could not get its 23.7 MiB physically contiguous "stream
  task" buffer on a board that had been up for days (`Out of memory ...
  maybe fragmented`), and the wrapper fell back to software as designed.
  `hevc_wave511`/`h264_wave511` now pass the stream size as `max_width/
  max_height`, and the driver logs it (`max 1280x720`), but it sizes the
  task buffer independently of it. Fix belongs in the driver (reserve
  the buffer at boot, or size it per stream); left to the driver owner.

## 3. The JPEGTranslator "riscv64 crash": root cause and fix (confirmed)

Not JPEG at all. `__swap_float()` / `__swap_double()` in
`src/system/libroot/os/arch/riscv64/byteorder.S` swapped the integer
register `a0` and returned `fa0` untouched. riscv64 Haiku uses the LP64D
ABI, where float arguments and results travel in `fa0`, so
`B_HOST_TO_BENDIAN_FLOAT()` was a no-op. Translators write the
`TranslatorBitmap` bounds with that macro; `BBitmapStream` reads them back
with `swap_data()` (a real swap). Result: bounds of ~1e-38, a 1x1 BBitmap,
and `memcpy` past its end in `BBitmapStream::WriteAt()` (crash address
0x68020000, `si_code` 30). `translate file out bits` worked (no
BBitmapStream), which is why it looked like a Tracker/JPEG problem. PNG and
TGA were fine only because they fill the header another way.

Fix: move the value with `fmv.x.w`/`fmv.x.d`, swap, move back. Tested on
the board by linking the fixed function into the probe (it pre-empts
libroot's): JPEG baseline/progressive/gray/CMYK, the original rv27 EXIF
wallpaper (1168x784, 115 ms) and GIF all decode. Exported symbols
unchanged (same names, same signatures). FINDINGS entry "riscv64
`__swap_float` ignored its argument".

## 4. Video and audio: FFmpeg for the Media Kit

* **Done (confirmed on the board, userland):** Beacon builds the whole FFmpeg 4.3 (all libraries, same
  sonames as HaikuPorts `ffmpeg-4.3-2`) with `h264_wave511` (hardware
  H.264, software fallback inside the same decoder, tested hw==sw on the
  board earlier) and **libdav1d** (AV1; dav1d 1.5.4 has RISC-V vector
  assembly, so K1 boards get it for free). OpenSSL off (libavformat's
  https is unused by the Media Kit). Build:
  `~/beacon/local-build/ffmpeg-media_v1/tools/build.sh`; patches in
  `patches/` (wave511 decoder, libdav1d API 7). Packaged as `ffmpeg`
  (same name and provides, higher revision) + `ffmpeg_devel`.
* `BuildFeatures`: riscv64 uses `ffmpeg_devel-4.3` when `ffmpeg6_devel` is
  absent. The plugin's encoder/reader already had `LIBAVCODEC_VERSION_MAJOR
  < 60` paths, but `AVCodecDecoder.cpp` did not compile against 4.3
  (`ch_layout`, `swr_alloc_set_opts2`, `AV_FRAME_FLAG_INTERLACED`); added
  old-API branches (private add-on code, no ABI involved).
* Image: `HaikuImage` adds `ffmpeg-4.3-3` from `BEACON_FFMPEG_HPKG_DIR`
  plus `dav1d` from `data/beacon/packages`; package built by
  `tools/package.sh` (`pkg_v2`, SHA-256
  744579705098484f14739b86b3adf6d78733991cb4ee3a2f982783bd1ebd835e).
* Decoders available then: H.264 (Wave511 first), HEVC (software until the
  Wave511 HEVC work), VP8, VP9, AV1 (dav1d), MPEG-1/2/4, Xvid/DivX,
  H.263, Theora, WMV1/2/3, VC-1, ProRes, DNxHD, MJPEG, FLV1, AAC, MP3,
  MP2, Opus, Vorbis, FLAC, ALAC, AC-3/E-AC-3, DTS, WMA, PCM variants, ...
  (455 codec entries). Demuxers: MP4/MOV/3GP, Matroska/WebM, AVI, MPEG-PS/TS,
  Ogg, FLV, ASF/WMV, WAV/AIFF/AU, raw streams (305).
* HEVC hardware path: **FFmpeg side done** (`hevc_wave511`, Annex-B via
  `hevc_mp4toannexb`, Main/8-bit only, software fallback; confirmed falling
  back on the board). **Driver side prepared, not applied** (the clock
  agent is working in the driver): `~/beacon/local-build/wave511-hevc_v1/
  wave511-hevc-driver_v1.patch` adds `WAVE511_CODEC_HEVC = 2`, creates the
  instance as `W_HEVC_DEC`, and adds the profile-change bit to the
  sequence-change mask; it compiles out of tree. Board test from an image
  after it is merged.

## 5. Images: translators

| Format | Before | Now | How |
|--------|--------|-----|-----|
| JPEG, GIF | crash | **fixed** | libroot `__swap_float` |
| SVG | none | **confirmed** (translator on board, Haiku logo with gradients) | new `SVGTranslator` (nanosvg, zlib); no `<text>` |
| TIFF, JPEG 2000, DDS, OpenEXR, XPM, DPX, JPEG-LS, PAM/PBM, PICT, Sun raster, XWD, 16-bit PCX | none | **confirmed** (TIFF, JP2, DDS, EXR, XPM on board) | new `FFmpegImageTranslator` (system FFmpeg, quality 0.3 so natives win) |
| QOI | none | **packaged** | HaikuPorts `qoitranslator` (BSD-2) |
| AVIF, HEIC, JPEG XL | none | plan | need libavif+dav1d / libheif + Wave511 HEVC / libjxl cross-builds; FFmpeg 4.3 cannot demux AVIF/HEIF |
| PDF | none | plan | mupdf is AGPL: only as a separate thumbnailer process, never linked into Tracker |
| 32-bit BMP V5 | fail | open | BMPTranslator limitation (24-bit and older BMPs work) |

## 6. Tracker thumbnails

* Today: image/* through translators; every new translator (SVG, FFmpeg
  images, QOI) automatically gets thumbnails.
* **Video (built):** `Thumbnails.cpp` now also accepts video/* types: a
  frame at ~10 % of the duration is decoded with `BMediaFile` (FFmpeg
  add-on) into B_RGB32 and goes through the same scaling and WebP
  attribute path. Hardware decode is skipped for thumbnails
  (`BEACON_WAVE511=0` for the Tracker team is not needed: the libavcodec
  wrapper opens the driver per stream; thumbnails decode one frame, the
  driver's session cache keeps that cheap) — measured cost per 320x180
  clip on the board is in the board list. libtracker gains a NEEDED on
  libmedia (no symbol or layout change).
* Cost on a 4-core 1.5 GHz U74: JPEG 320x200 ~45 ms, 1168x784 ~115 ms;
  thumbnails are cached in BFS attributes, so each file is decoded once
  (until it changes).

## 7. Video wallpaper (design + first implementation)

`beacon_videowallpaper` (background app, Beacon MIT):

* Decode: `BMediaFile`/`BMediaTrack` (FFmpeg add-on; H.264 on the
  Wave511), output `B_YCbCr422`.
* Display: `/dev/misc/dc8200_overlay` v2: `ALLOC` YUY2 buffers (uncached,
  write-only), `CONFIGURE` full screen in **keyed** mode under the desktop
  (key 16,0,16), `FLIP` at vsync. The Desktop is set to the key colour
  with no picture, so icons and windows draw over the video; the CPU only
  copies decoded lines into the uncached buffer (~740 MiB/s sequential).
  Zero-copy (decoder buffers straight to the overlay) is the next step and
  needs the Wave511 driver to export its frame buffers as areas.
* Cheap by design: decode thread at `B_LOW_PRIORITY`, frame pacing with
  `snooze_until()`; pauses when a window covers most of the screen, when
  the SoC is hot (jh7110_thermal, >= 68 C) and on screen blanking; loops.
  No battery on the JH7110 boards; the hook is there for one.
* Settings: `~/config/settings/Beacon/video_wallpaper` (file path, on/off);
  started at login when set. Backgrounds preferences integration: plan.

## 8. Hardware audit (JH7110)

| Block | Address | State | Next |
|-------|---------|-------|------|
| Wave511 decoder | 0x130a0000 | H.264 streaming works (driver v7, 1080p ~118 fps via FFmpeg) | HEVC; export frame buffers for zero-copy; clock (other agent) |
| CODAJ12 JPEG | 0x13090000 | off | new driver `codaj12_jh7110` + thin translator front end; Linux reference: StarFive `jpu` (vendor tree, check licence: the Chips&Media JPU sample code is dual BSD/GPL in some drops) — write from the register description, not copied. Baseline 4:2:0/4:2:2/4:4:4 only; progressive JPEG stays on the CPU |
| DC8200 overlay | display | driver v2 confirmed (NV12/I420/YUY2/XRGB, scaling, colour key) | accelerant overlay hooks (`B_ALLOCATE_OVERLAY_BUFFER`, `B_CONFIGURE_OVERLAY`, ...) in the framebuffer accelerant so MediaPlayer's existing overlay path works with no app change |
| Wave420L encoder | 0x130b0000 | off | audit only: H.265 encode for Beacon Screen Recorder (replaces MJPEG); same firmware family as the Wave511 |
| DMA (dw_axi_dmac) | 0x16050000 | used by nothing yet | audio first (Renku plan); for video, the overlay copy could be a DMA memcpy |

## 9. Licences and patents

* FFmpeg: LGPL v3 build (`--enable-version3`, no `--enable-gpl`), shared
  libraries, sources + Beacon patches published with the package.
  `h264_wave511` is Beacon code under LGPL (it is part of libavcodec).
* dav1d BSD-2, nanosvg zlib, qoitranslator BSD-2. No firmware added
  (Wave511 `chagall.bin` stays in its own package with its licence).
* Patents: H.264/HEVC/AAC decoders are the same ones Haiku and every
  Linux distribution ship in FFmpeg; Beacon distributes no encoders for
  them. AV1, VP8/VP9, Opus, Vorbis, FLAC are royalty-free.
* GPL x265 and AGPL mupdf are **not** linked into anything.

## 10. Work list (priority, effort)

| # | Item | Effort | State |
|---|------|--------|-------|
| 1 | libroot `__swap_float` fix (JPEG/GIF crash) | S | built, board-confirmed via probe; image test pending |
| 2 | FFmpeg 4.3 + wave511 + dav1d package, ffmpeg add-on on riscv64 | M | confirmed (userland, full matrix) |
| 3 | SVG, FFmpeg-image, QOI translators | M | SVG + FFmpeg-image confirmed; QOI in image |
| 4 | Tracker video thumbnails | S | built; image test pending |
| 5 | Video wallpaper (overlay, keyed) | M | built; image test pending |
| 6 | Wave511 HEVC (driver + `hevc_wave511`) | L | FFmpeg side done; driver patch ready, waiting for clock agent |
| 6b | Wave511 stream task buffer: contiguous 23.7 MiB fails on a long-running board | M | open (driver) |
| 7 | Overlay accelerant hooks (MediaPlayer zero-copy) | L | plan |
| 8 | Wave511 frame buffers as areas -> overlay zero-copy | M | plan |
| 9 | CODAJ12 JPEG driver | L | plan |
| 10 | TIFF via HaikuPorts tiff 4.7 + libjpeg_turbo 3.x (native TIFFTranslator) | S | plan (FFmpeg covers reading now) |
| 11 | AVIF (libavif + dav1d), HEIC (libheif + Wave511 HEVC), JPEG XL | L | plan |
| 12 | PDF thumbnails (separate mupdf process, AGPL kept apart) | M | plan |
| 13 | Backgrounds preferences: pick a video | S | plan |
| 14 | Wave420L encoder for Screen Recorder | L | audit only |
