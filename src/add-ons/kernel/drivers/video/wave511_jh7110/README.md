<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# wave511_jh7110

Driver for the StarFive JH7110 Wave511 video decoder (`starfive,vdec`,
node `vpu_dec`, H.264 and H.265 only). Same node on the Orange Pi RV, the
VisionFive 2 and the VisionFive 2 Lite. Test only inside a built image;
never hot-copy it onto a running board.

## What it does

1. Attach (boot): logs the SYSCRG clock words and resets, turns on the
   VDEC power domain, clocks and resets (`syscrg.cpp`), reads the product
   code at `0x1044`. Confirmed on the Orange Pi RV, 2026-11-30:
   `product code 0x5110`.
2. On `WAVE511_LOAD_FIRMWARE` (not at boot), loads `chagall.bin` (949120
   bytes) from the first of `/boot/system/data/firmware/wave511/` (the
   `wave511_firmware` package, build/jam/packages/Wave511Firmware),
   `/boot/system/non-packaged/data/firmware/wave511/` or `/boot/home/`
   into a 3 MiB `B_32_BIT_CONTIGUOUS` area, flushes it with SiFive Flush64,
   programs remap and the init registers, and sends `INIT_VPU`
   (`firmware.cpp`). Success prints `chagall.bin (949120 bytes)`. Confirmed
   on the Orange Pi RV, 2026-12-03 (from `/boot/home/`, 107 ms). The package
   path is new in 0.5.2 and not yet run on hardware.
3. Publishes `/dev/video/wave511/<n>` (one open descriptor at a time).
   Ioctls (`wave511_ioctl.h`): `WAVE511_GET_INFO`, `WAVE511_LOAD_FIRMWARE`,
   `WAVE511_DECODE_TEST`, and since version 6 the streaming decoder
   `WAVE511_STREAM_OPEN/FEED/DECODE/GET_FRAME/FLUSH/INFO` (one session per
   descriptor, NV12 or I420 output; see the "API" section of
   `docs/beacon/WAVE511-DECODE.md`). Version 7 adds
   `WAVE511_STREAM_GET_FRAME_PLANES` (copy straight into caller planes
   with caller strides) and a faster copy-out; version-6 clients keep
   working (`GET_INFO` with the 16-byte struct reports 6). The decode test runs in
   the caller's thread, never at boot, with bounded waits, and decodes a
   whole Annex-B H.264 stream: `CREATE_INSTANCE`, `INIT_SEQ`, `SET_FB`
   (linear, then compressed), `DEC_PIC` until the end, `DESTROY_INSTANCE`.
   It reports the FNV-1a checksum of the first displayed luma plane.
   Not yet run on hardware. See `docs/beacon/WAVE511-DECODE.md`.

The userland side is `src/bin/wave511_h264_test`: it parses an MP4,
builds the Annex-B stream, calls the ioctl, compares the checksum with the
software reference, and writes a PGM. `--stream` exercises the streaming
API and checks Y and chroma against an ffmpeg raw yuv420p file.

DMA memory: every buffer is a `B_32_BIT_CONTIGUOUS` kernel area (the
VPU takes 32-bit addresses). The task buffer (~23 MiB at any picture size)
and each frame buffer are separate areas. When a stream closes (also when
its client was killed: the `free` hook tears it down after the dead team's
descriptor goes), its areas are parked, after `DESTROY_INSTANCE`, and the
next stream reuses them (`dma_get()`/`dma_put()` in `decode.cpp`, up to
160 MiB). Without that, a stream after a long browser session could not
get a new contiguous run below 4 GiB and failed with B_NO_MEMORY until
reboot (2026-12-04). Parked areas are freed at driver unload; areas a
timed-out instance may still own are kept and the decoder stays busy
until reboot. The syslog prints the driver's DMA total and the parked
part at open, sequence and close, and the free memory on a failed
allocation.

No interrupt handler is installed (PLIC 13 stays masked); completion is
polled. GPIO is never touched. The display alias `0x400000000` is never
added to a DMA address. `B_UNCACHED_MEMORY` is not relied on.

## Build

From `generated.riscv64`:

    jam -q -j2 wave511_jh7110
    jam -q -j2 wave511_h264_test

Both compiled on 2026-12-03 (add-on 33347 bytes); version 7 compiled
2026-12-04.
