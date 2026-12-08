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

Since 2026-12-05 every buffer comes first from the Beacon DMA pool, a
contiguous region below 4 GiB the kernel reserves at boot (private module
`generic/beacon_dma_pool/v1`, `headers/private/drivers/beacon_dma_pool.h`,
see `docs/beacon/DMA-POOL.md`). Pool blocks go straight back to the pool
when a stream closes (not parked). Without a pool, or when it is full, the
`B_32_BIT_CONTIGUOUS` path and parking above are used unchanged. To lift
the driver into another kernel without the pool, `dma_pool()` returning
NULL is the whole port.

No interrupt handler is installed (PLIC 13 stays masked); completion is
polled. GPIO is never touched. The display alias `0x400000000` is never
added to a DMA address. `B_UNCACHED_MEMORY` is not relied on.

## Seeks, timestamps and hang recovery (2026-12-06)

* `WAVE511_STREAM_FLUSH` (seek) keeps the bitstream ring where the
  firmware stopped reading: after `FLUSH_INSTANCE` it reads
  `GET_BS_RD_PTR` and sets both ring pointers there. Rewinding the ring to
  its start (what the driver did before) is not taken by the firmware: it
  kept reading at its old position, decoded stale and overwritten data
  after every seek, and hung after a few thousand looped frames
  (`DEC_PIC: no interrupt ... pc 0x317fe`). Clients can tell a fixed
  driver by `WAVE511_FEATURE_SEEK_KEEPS_RING` in `GET_INFO`; on older
  drivers, open a new stream (STREAM_OPEN again) instead of FLUSH.
* PTS: FEED with `WAVE511_FEED_PTS` accepts 0 bytes while the 64-entry PTS
  FIFO is full (`WAVE511_FEATURE_PTS_BACKPRESSURE`); it used to drop the
  oldest entry and shift every later PTS. A skipped access unit (decoded
  index -2) also takes its PTS.
* Recovery (`WAVE511_FEATURE_RECOVER`): when a command timed out, closing
  the stream resets the VPU (bus drained, `W5_VPU_RESET_REQ`, SYSCRG reset
  lines as a fallback), loads `chagall.bin` again into the existing
  firmware area and frees the stream's buffers; no reboot. Syslog:
  `recover: firmware running again in N ms` and `stream: VPU reset after a
  hang (recovery n)`. If that fails, STREAM_OPEN and LOAD_FIRMWARE retry.
* Test hook `WAVE511_STREAM_TEST_WEDGE`: marks the open stream hung now;
  the close runs the recovery for real.
* Stress test: `~/beacon/local-build/w511stress_v1/` (`w511stress`, the
  `.w5s` inputs with software-decode hashes, `run_all.sh`). It checks every
  picture against the software decode and every PTS against the display
  order, with seeks, 5-15 s pauses, open/close cycles and forced hangs.

Board status (2026-12-07, test-w511fix-2026-12-06 image):
- About 210,000 stress frames ran with seeks every pass, pauses, 200 open/close cycles, 1080p, HEVC and a small ring. There were 0 hangs and 0 PTS errors.
- 23 forced wedges all recovered without a reboot.
- Media Kit seeking (H.264 and HEVC) matches software decode exactly.
- One open item: a single pass once decoded wrong pictures until the next seek, and it has not happened again. See docs/beacon/FINDINGS.md.

## Decoder clock

At attach the driver sets the decoder core clock (`wave511_vce`, a /1../7
divider of PLL0) to the fastest rate at or below 750 MHz, the rate Linux
mainline runs it at (PLL0 1.5 GHz / 2) and the limit RenkuOS uses. With
Beacon's 1.5 GHz CPU boost that is divider 2 = 750 MHz (it was 3 = 500 MHz).
PLL0 and the bus clocks (`vdec_axi`, `wave511_bpu`, 396 MHz, the
datasheet's 400 MHz "Video Decoder" line) are not changed. On the JH7110S
(VisionFive 2 Lite) the divider is left as found unless the settings ask.
The datasheet draws the core clock at 625 MHz; see FINDINGS.md.

Override in `~/config/settings/kernel/drivers/wave511_jh7110` (next boot):

    vpu_clock_mhz 625    # limit in MHz, 100..750; 0 = leave as found

Syslog: `VCE clock: PLL0 ... MHz, divider a -> b, x -> y MHz (limit ...)`
at boot, and `stream timing (running|close): N decoded, DEC_PIC x.xx
ms/frame avg, flush+copy y.yy ms/frame ..., VCE z MHz` every 600 decoded
frames and when a stream closes. `DEC_PIC` is the time from issuing the
picture to its result, an upper bound of the VPU time.

## Build

From `generated.riscv64`:

    jam -q -j2 wave511_jh7110
    jam -q -j2 wave511_h264_test

Both compiled on 2026-12-03 (add-on 33347 bytes); version 7 compiled
2026-12-04.
