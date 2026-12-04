# Wave511 proof: one local H.264 file, moving, on HDMI

Search this file for: `Wave511`, `0x130a0000`, `starfive,vdec`, `Decoder`, `GetNextChunk`, `avc1.42C01E`, `h264.mp4`, `wrong proof`.

This file records the proof to run later on the Orange Pi RV. A probe driver now exists and compiles. It does not decode. The Haiku decoder add-on stays unwritten. Netfarer stays as it is. Read `VIDEO.md` for the block, the clocks, DMA, and the VisionFive notes. Leave the running Netfarer alone. Do not reboot the RV for this. Do not build Firefox for this.

## The proof

A local H.264 file is decoded by the Chips&Media Wave511 and the decoded frames paint on the HDMI display. The block is `starfive,vdec` at `0x130a0000`, interrupt 13. Two HDMI shots of that playback, a few seconds apart, show two different frames of that file. The driver log for those frames names the Wave511 path.

YouTube comes after that file moves. The YouTube check is one video whose played codec is `avc1`, with the picture changing on HDMI. A true result from `isTypeSupported` leaves that check still open.

Netfarer learns about the decoder only after the local H.264 frame moves. Firefox on Haiku has no VA-API and no V4L2. The later integration is a Haiku decoder add-on or a small buffer handoff, chosen after the kernel driver paints. This proof does not rebuild Netfarer.

Netfarer stays out of a Beacon image, package set, and release screenshot until playback on this hardware path is watchable. The slow software YouTube release of 2026-11-30 does not qualify. Passing this file proof does not put Netfarer into an image. Beacon always ships WebPositive. Once Netfarer is integrated, Netfarer is the default browser and WebPositive stays installed. Integration is after this proof is watchable, not when the file merely decodes once.

## Decoder class

A hardware decoder add-on implements `BPrivate::media::Decoder`.

The class is declared in `headers/private/media/DecoderPlugin.h`. The method bodies that are already in the tree live in `src/kits/media/DecoderPlugin.cpp`. The add-on image also subclasses `DecoderPlugin` (`NewDecoder`, `GetSupportedFormats`) and exports `instantiate_plugin()` from `headers/private/media/MediaPlugin.h`. Existing software examples are `AVCodecDecoder` and `FFmpegPlugin` under `src/add-ons/media/plugins/ffmpeg/`, and `RawDecoder` under `src/add-ons/media/plugins/raw_decoder/`.

The method that receives the compressed input is:

```text
Decoder::GetNextChunk(const void** chunkBuffer, size_t* chunkSize,
                       media_header* mediaHeader)
```

`GetNextChunk` is concrete. It pulls the next compressed chunk from the `ChunkProvider` set on the decoder. The add-on calls it from inside `Decode`. The virtual methods the subclass fills in are `GetCodecInfo`, `Setup`, `NegotiateOutputFormat`, `SeekedTo`, and `Decode`.

`Decode(void* buffer, int64* frameCount, media_header* mediaHeader, media_decode_info* info)` writes one raw frame into `buffer`. That pointer is the decoded picture. `AVCodecDecoder::Decode` shows the split: it calls `GetNextChunk`, then hands those bytes to libavcodec, then writes the raw frame to the output buffer.

`BMediaDecoder::GetNextChunk` in `headers/os/media/MediaDecoder.h` is the supplying side of the same pull. The caller of `BMediaDecoder` implements it. The add-on does not.

## The file

A local H.264 sample already exists. Nothing in this note created a media file. Checked on 2026-11-30 with `ffprobe` and the `avcC` bytes inside each MP4. Every decoded picture in each file below differs from the other pictures in that file.

| Path | What it is | Role |
|---|---|---|
| `/tmp/nf-vid/h264.mp4` | 53095 bytes. 4.00 s, 40 frames, 320x180, 10 fps, `yuv420p`, no B frames. H.264 Constrained Baseline, tag `avc1`. `avcC`: version 1, profile `0x42`, constraints `0xC0`, level `0x1E`, so the codec string is `avc1.42C01E`. AVCC, `nal_length_size` 4. Second track is AAC-LC, 44100 Hz, mono. | The proof file. VisionFive 2 and Lite use this same file. |
| `/tmp/nf-vid/h264-silent.mp4` | 18741 bytes. 4.00 s, 40 frames, 320x180. The 40 decoded pictures match `h264.mp4`. Codec string `avc1.42C00B` (Constrained Baseline, level 1.1). Video only. Encoded from `testsrc`, recorded in `/tmp/nf-vid/enc.log`. | The silent file software playback already painted on the RV. |
| `/tmp/nf-vid/h264-frag.mp4` | 150166 bytes. 16.00 s, 480 frames, 320x180, 30 fps. Same `avc1.42C01E`. Fragmented MP4 (`iso5`). | The MSE clip appended on the RV on 2026-11-30. Same codec family. It is not a second proof. |
| `/tmp/nf-vid/h264-aac.mp4` | 101074 bytes. 6.00 s, 60 frames. `avc1.42C00B` plus AAC. | Extra host clip. It is not the proof file. |

`~/beacon/firefox/test` has screenshots, bundles, and libraries. It has no `.mp4`, no `.h264`, and no `.264`. `/tmp/nf-vid/vp9.webm` and `/tmp/nf-vid/vp9-silent.webm` are VP9. No H.264 elementary file is in either directory. The proof sample is the MP4. A later Annex-B extract of this same `h264.mp4` is still this proof. The audio track is outside the Wave511 check. Silence on the AAC track leaves a good video proof intact.

`/tmp/nf-vid/` is on the host and can disappear. If `h264.mp4` is gone when the proof runs, recreate that one short file on the host: Constrained Baseline `avc1.42C01E`, a few seconds, 320x180 is enough, under a few MB, pictures that change every frame. Put the recreation in `~/beacon/firefox/test/`. Leave the Orange Pi RV `/boot` volume untouched. That volume had 121.4 MiB free at 14:32 on 2026-11-30 and is nearly full. Leave the 1080p clips in the Firefox source tree unused.

The Wave511 consumes H.264. Demuxing the MP4, or turning the AVCC lengths into Annex-B start codes, is host-side or a tiny reader. It is still this one file.

## How a later RV run is recognized

1. The driver is attached to `starfive,vdec` at `0x130a0000`. `VIDEO.md` has the clocks, the resets, the disabled-node rule, and the non-coherent DMA sync that has to be in place for the first frame.
2. The video track of `/tmp/nf-vid/h264.mp4` is submitted to that block.
3. The decoded pictures are scanned out through the HDMI display that is already on the board.
4. Two HDMI screenshots, taken seconds apart during those four seconds, differ inside the test picture. The file has 40 distinct frames at 10 fps, so a moving decode cannot sit on one picture.
5. The log for those frames is the Wave511 driver. Keep the FFmpeg plugin and Netfarer's `libavcodec.so.58` out of the path that produced the shots.

Quit `application/x-vnd.Haiku.screenblanker` before a screenshot. A blanker shot is a black panel.

## Wrong proofs

These already happened, or are easy to photograph. Each one leaves the Wave511 proof open.

- **Software FFmpeg decode.** On 2026-11-30 the RV painted local files through system `libavcodec` (`/boot/home/nf/lib`, FFmpeg 4.3, soname `libavcodec.so.58`). Shots `vid-1423.png` and `vid2-1425.png` under `firefox/test/board_2026-11-30/` are that path, including the silent baseline file. `mse2a-1459.png` and `mse2b-1459.png` are the fragmented `avc1.42C01E` clip moving through the same software decoder (`currentTime` 1.56 then 7.60). `AVCodecDecoder` calling `GetNextChunk` and then libavcodec is the same wrong path inside the media kit. A moving picture from FFmpeg is a software proof.
- **A VP9 or WebM YouTube frame.** The public Action Retro frame (`docs/yt-action-retro-2026-11-30.png`, watch?v=sIerXVZZjLA) was software WebM. The Wave511 decodes H.264 and H.265. It does not decode VP9 or AV1. A YouTube page, a thumbnail, or a WebM frame leaves this proof open.
- **Two identical screenshots five seconds apart.** An earlier YouTube launch on 2026-11-30 produced two frames, five seconds apart, that were pixel-identical. A paused start frame, a poster, or a frozen HDMI shot is the same failure. The proof file's frames differ, so identical shots mean the Wave511 picture did not move.
- **A black advertisement.** With `media.webm.enabled` false, YouTube dropped onto a black googlesyndication advertisement of about six seconds. With AV1 left on, another launch sat on a black advertisement of about fifteen seconds. A black player, a black ad, or the boot logo is a black panel. It is not a decoded H.264 frame.

The RV proof is the hardware path only. Software decode, VP9, a frozen pair of shots, and a black ad can all be on the same HDMI port and still leave the Wave511 unproven.

## VisionFive 2 and VisionFive 2 Lite

The retest is this same file: `/tmp/nf-vid/h264.mp4`, or the Annex-B extract of that same file. One proof. No second clip, no second script, no second driver. Board differences (U-Boot status, the VCE clock, GPIO62 on the Lite) stay in `VIDEO.md` and are written there when those boards are on the bench. A VF2 or Lite YouTube check waits until this file moves on that board.

## Left for later

- The Wave511 driver, and any Haiku add-on that subclasses `Decoder`.
- The YouTube `avc1` playback check, after this file moves on HDMI.
- A Netfarer rebuild, a new bundle, and any Beacon image that contains Netfarer. Those wait until hardware playback is watchable.
- VP9, AV1, the Wave420L encoder, and the CODAJ12 JPEG block.
