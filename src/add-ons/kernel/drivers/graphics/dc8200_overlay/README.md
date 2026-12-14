<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# dc8200_overlay (stage 1, test only)

A small legacy driver that puts one static picture on **overlay plane 0**
of the StarFive JH7110 DC8200 (display 0 / HDMI), so the overlay path
can be proven before accelerant hooks exist. It publishes
`/dev/misc/dc8200_overlay`. Use it with `dc8200_overlay_test`
(`src/bin/dc8200_overlay_test`).

* Needs the display already running (Beacon's boot loader restore +
  `BEACON_DC_REPLAY`). It touches no clocks, timing, HDMI, or primary
  address.
* Refuses to load unless the boot frame buffer is the JH7110 uncached
  DDR alias, the VOUT power domain is on, DC revision is 0x5720, and the
  primary address matches.
* Formats: NV12, I420, YUY2 and XRGB, with optional hardware scaling
  (1/3x..10x) and optional keyed mode (overlay under the desktop, the
  desktop keyed out on one colour: Haiku's overlay model).
* The overlay is tied to the open file descriptor: closing it hides the
  overlay and restores every register the driver changed.
* Version 2 (streaming): `ALLOC` hands out up to 4 picture buffers in
  one contiguous pool, mapped uncached and cloneable (write directly,
  no flush). `CONFIGURE` sets the crop, screen rectangle, scaling and a
  colour-key range. `FLIP` swaps the shown buffer at vsync. The pool is
  kept for the driver's lifetime (see the ioctl header). Used by
  Netfarer's video overlay and `dc8200_overlay_test stream`.
* Memory (2026-12-05): the pool and the stage-1 picture come first from
  the Beacon DMA pool, contiguous memory below 4 GiB reserved by the
  kernel at boot (`headers/private/drivers/beacon_dma_pool.h`,
  `docs/beacon/DMA-POOL.md`); the streaming pool is placed at its top and
  cleared before userland can clone it. Without a pool (or when it is
  full) `create_area(B_32_BIT_CONTIGUOUS)` as before. After hours of
  browsing that create_area failed for the 12 MiB pool.
* Version 3 (2026-12-07, fullscreen GL scan-out; board-tested on
  test-scanout-2026-12-07 with three buffers, four from test-60fps-2026-12-07):
  * `ALLOC` with `DC8200_ALLOC_SCANOUT` (in the former first reserved
    word; older clients pass 0) hands out XRGB buffers from a second
    pool. That pool holds four 1920x1088 frames (31.9 MiB; three until
    test-60fps-2026-12-07: without a usable line counter `WAIT_FLIP` waits
    a whole frame period, and three buffers held 1080p GL near 52 fps). It is
    allocated at the first such ALLOC only, from the Beacon DMA pool only
    (no `create_area()` fallback), and kept like the video pool. Mesa's
    Haiku EGL imports the buffers into the GPU, which renders into them;
    powervr_jh7110 accepts the alias area.
  * `DC8200_CONFIG_WATCHDOG`: a kernel thread hides the overlay when no
    FLIP or CONFIGURE came for 2 s (a hung game), and the next FLIP shows
    it again. Closing the device, also when the team dies, hides it as
    before.
  * `WAIT_FLIP` returns once the last FLIP has been latched. It uses the
    display line counter (`DC_DISPLAY_CURRENT_LOCATION`, 0x1450). Which
    half of the register counts lines, and whether it counts at all, is
    checked at run time (`probe_scanline()`, ~50 ms, logged). Without a
    usable counter it waits one frame period after the FLIP.
  * DMA pool budget at 256 MiB: Wave511 1080p ~100 MiB, video overlay
    12.5, stage-1 picture 8, PowerVR firmware 8, plus scan-out 25 = ~154
    MiB. That leaves ~100 MiB, so a fullscreen game and a 1080p video can
    be open together. On a 160 MiB pool (2 GB boards) that is 154 of 160:
    when the pool is full, the scan-out ALLOC fails and EGL keeps the
    normal path.
* Version 4 (2026-12-09, screen capture; built, not yet run on a board):
  a second device, `/dev/misc/dc8200_overlay_capture`, that any number of
  readers may open. It only answers `GET_CAPTURE`: whether a stream is on
  screen, keyed or on top, its format, strides, crop, screen rectangle,
  colour-key range, background, the shown buffer's offset and the
  cloneable alias area. It cannot show, hide or allocate, and closing it
  never touches the overlay (the main device stays exclusive). app_server
  uses it in `BScreen::ReadBitmap()` to mix the video or scan-out frame
  into screenshots and screen recordings
  (`src/servers/app/drawing/OverlayCapture.cpp`, MIT).
* Generic names (2026-12-09, built, not yet run on a board): the same two
  devices are also published as `/dev/misc/video_overlay` and
  `/dev/misc/video_overlay_capture`, the SoC-neutral contract
  (`headers/private/drivers/video_overlay_ioctl.h`, MIT, byte-identical to
  `dc8200_overlay_ioctl.h` v4) that `saturn_overlay` also implements on
  the K1. The owner device stays exclusive across both names. Nothing else
  changed; the old names keep working.
* `BENCH` measures cached writes, Flush64, and uncached-alias writes,
  copies and reads (the cost of today's framebuffer path).

Packaging: `AddDriversToPackage misc : dc8200_overlay@riscv64 ;` in
build/jam/packages/Haiku, test app in SYSTEM_BIN (images/definitions/
minimum). Shipped in Beacon 0.5.2 as a developer tool: it only changes
display registers while `dc8200_overlay_test` (or another client) holds
the device open.

Design, register map, risks and test steps:
`docs/beacon/DC8200-OVERLAY.md`. Licences: `THIRD_PARTY.md` (driver
GPL-2.0, ioctl header MIT).

Status 2026-12-04: tested on the Orange Pi RV (image test-v7-splash):
`info` and `bench` OK; XRGB, NV12, I420, YUY2 and 2x scaled bars shown
correctly (seen on HDMI). Keyed mode shown correctly (user confirmed,
image test-cpufreq2). Version 2 (streaming): confirmed (720p30 and 1080p60 from `stream`, moving/scaled, keyed; Netfarer video). Not run on the
VisionFive 2 or the Lite.
