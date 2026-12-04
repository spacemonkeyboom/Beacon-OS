<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# wave511_h264: hardware H.264 for the Media Kit (JH7110 Wave511)

A media-kit add-on (`add-ons/media/plugins/wave511_h264`) that decodes
H.264 on the Chips&Media Wave511 block of the StarFive JH7110 (Orange Pi
RV, VisionFive 2) through Beacon's driver `/dev/video/wave511/<n>`
(`src/add-ons/kernel/drivers/video/wave511_jh7110`, ioctl contract
`wave511_ioctl.h`, streaming API in `docs/beacon/WAVE511-DECODE.md`). Any
program that plays video through `BMediaFile`/`BMediaTrack` gets it;
MediaPlayer opened from Tracker is the target.

Status: **compile-tested only** (2026-12-04). The MP4 reader and the colour
conversion were checked on the laptop against ffmpeg; the decoder path has
not run on a board yet.

## What is in the add-on

| Part | File | Does |
|------|------|------|
| Plug-in | `Wave511Plugin.cpp` | `instantiate_plugin()`; a `DecoderPlugin` and a `ReaderPlugin`. Lists H.264 only where the hardware answers (see "Who gets H.264"). |
| Decoder | `Wave511Decoder.cpp` | avcC -> Annex-B, feeds one access unit per `STREAM_FEED` with its PTS, `STREAM_DECODE`, `STREAM_GET_FRAME_PLANES` (v7) or `GET_FRAME` (v6), colour conversion into the caller's buffer, `SeekedTo()` -> `STREAM_FLUSH`, end-of-stream drain, software fallback. |
| Reader | `Mp4Reader.cpp` | Minimal MP4/MOV reader: the first `avc1`/`avc3` video track of a non-fragmented file (sample tables, `ctts`, edit list, sync samples, `co64`/`stz2`). Video only. |
| Conversion | `YuvConvert.cpp` | Limited-range BT.601/BT.709 I420 -> `B_RGB32` (or -> `B_YCbCr422`), table driven, row bands on up to 3 helper threads plus the caller. |

### Why it carries its own MP4 reader

Haiku's only MP4/MKV reader is the ffmpeg add-on, and Beacon's riscv64
images do not build it (no ffmpeg package for riscv64 in HaikuPorts; the
minimum image lists only `au_reader` and `raw_decoder`). Without a reader
MediaPlayer cannot open an `.mp4` at all. The reader here steps aside
(`Sniff()` fails) when the ffmpeg add-on is installed, so with ffmpeg
present the ffmpeg reader (with audio) is used and only the H.264 decoding
comes here. Without ffmpeg the video plays silently (no AAC decoder on the
image).

## Who gets H.264 (plug-in priority)

How the Media Kit picks a decoder (`src/kits/media/AddOnManager.cpp`):

* `GetDecoderForFormat()` walks the add-on directories in `find_paths`
  order — `~/config/non-packaged/add-ons/media/plugins`, `~/config/add-ons/…`,
  `/boot/system/non-packaged/add-ons/…`, `/boot/system/add-ons/…` — and in
  each directory takes the **first** registered decoder whose format
  matches. There is no priority field.
* Inside one directory the order is the order the add-ons were registered,
  i.e. directory order. On packagefs that is package/insertion order
  (`packagefs` `Directory::AddChild()` appends), not alphabetical, so two
  decoders for one format in `/boot/system/add-ons/media/plugins` cannot be
  ordered reliably.
* Add-ons with the same file name are registered once: the first directory
  wins (`_RegisterDecoder()` compares `ref.name`).
* `MediaExtractor::CreateDecoder()` does not try a second decoder when
  `Setup()` fails ("TODO" in the source).
* Readers: every reader is tried in the same directory order; the first
  whose `Sniff()` succeeds wins.

What this add-on does about it:

1. `GetSupportedFormats()` lists H.264 (B_MISC_FORMAT_FAMILY, `'ffmp'`,
   codec 27 — the same description the ffmpeg add-on uses, so the encoding
   matches its reader and its decoder) **only** when a node under
   `/dev/video/wave511` accepts ioctl version 6/7 and the firmware runs (it
   is loaded on the first probe, ~110 ms once per boot) or the node is busy
   (another process decodes). Otherwise it lists nothing and H.264 stays
   with the ffmpeg add-on: other boards are unaffected. `BEACON_WAVE511=0`
   in the environment forces "no hardware".
2. The decoder never fails a stream the ffmpeg add-on could play: if the
   hardware cannot be used (busy for more than 1.5 s, larger than
   1920x1920, profile above High, a hardware error or a sequence change mid
   stream), it loads the ffmpeg add-on's decoder itself, replays the chunks
   since the last key frame into it and drops pictures it already showed.
   Without the ffmpeg add-on such a stream fails, as it does today.
3. Placement: where the ffmpeg add-on is also installed, put this add-on in
   a directory that is searched earlier (`/boot/system/non-packaged/…` on an
   image, `~/config/non-packaged/…` for tests). On Beacon's riscv64 image
   there is no ffmpeg add-on, so the system add-on directory is enough.
4. Formats: `FormatManager::MakeFormatFor()` gives a new encoding on every
   call and the add-on is unloaded after registration, so the add-on looks
   the description up (`GetFormatFor()`) before making it; otherwise the
   reader's chunks get an encoding no decoder matches (seen on the board).
   Where the ffmpeg add-on registers the same description, two encodings
   can exist and the ffmpeg reader may get the ffmpeg one (then ffmpeg
   decodes in software) — fixing that needs `MakeFormatFor()` to reuse an
   existing description in libmedia.
5. The device is opened lazily on the first `Decode()`, not in `Setup()`:
   every `BMediaTrack` creates a decoder when a file is opened (also for
   probes such as playlist durations), and the driver allows one open
   descriptor at a time.

## Output format

MediaPlayer asks for the reader's preferred colour space, else
`B_YCbCr422`, and falls back to `B_RGB32` when the overlay connection fails
(`NodeManager::_SetUpVideoNodes()`). BViews cannot draw Y'CbCr bitmaps
(`bitmaps_support_space()` gives no `B_VIEWS_SUPPORT_DRAW_BITMAP`), and the
board's app_server has no overlay, so in practice the output is `B_RGB32`.
The add-on always answers `B_RGB32` (and its MP4 reader names `B_RGB32` as
the preferred space): on the board MediaPlayer's first try, `B_YCbCr422`
bitmaps, failed with "Out of memory". `BEACON_WAVE511_YUV422=1` gives
`B_YCbCr422` (Y0 Cb Y1 Cr) when asked for, for overlay hardware. Be's `B_YCbCr420` is a
packed format (6 bytes per 4 pixels), not planar I420, so the driver's
planes cannot be written into a MediaPlayer bitmap directly: the driver
copies into this decoder's own 64-byte-aligned I420 planes
(`GET_FRAME_PLANES`) and the conversion writes the caller's buffer once.

Matrix: BT.709 for pictures 720 lines and taller, BT.601 below (the SPS VUI
is not parsed yet). Chroma is not interpolated (nearest sample). On the
laptop the integer conversion matches the floating-point BT.709 formula
within ±1 on every channel; versus ffmpeg's swscale (which interpolates
chroma) PSNR is 34 dB on testsrc2.

## Timestamps

Each access unit is fed with `WAVE511_FEED_PTS` and the chunk's
`start_time`; the driver pops one value per decoded picture and returns it
with the displayed picture, so B-frame reordering keeps the right times.
Pictures without a PTS get the previous one plus one frame time.
`field_sequence` counts from the frame `SeekedTo()` was given.

## Test on the board (no image rebuild)

```
mkdir -p ~/config/non-packaged/add-ons/media/plugins
cp wave511_h264 ~/config/non-packaged/add-ons/media/plugins/
```

Then quit MediaPlayer (add-ons are registered once per process), open a clip
from Tracker. Debug output: start MediaPlayer from Terminal with
`BEACON_WAVE511_DEBUG=1 /boot/system/apps/MediaPlayer /boot/home/vid2/clip.mp4`.
To compare with software: `BEACON_WAVE511=0` (needs the ffmpeg add-on).

## Limits

* H.264 only, 8-bit 4:2:0, up to High profile, at most 1920x1920.
* One stream at a time (one driver descriptor); a second player falls back
  to software or fails without the ffmpeg add-on.
* The MP4 reader: no fragmented MP4 (`moof`), no MKV, video only, first
  H.264 track only, first edit only.
* Mid-stream failover replays at most 600 chunks / 32 MiB since the last
  key frame; beyond that software restarts at the next chunk (artefacts
  until the next key frame).

## Licence

MIT, Beacon's own code. See `THIRD_PARTY.md`.
