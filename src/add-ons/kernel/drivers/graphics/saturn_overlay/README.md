<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# saturn_overlay (stage 1; working on the Orange Pi RV2, image 09c, 2026-12-09)

Hardware video layer for the **SpacemiT K1** "Saturn" display processor,
HDMI pipeline (`0xc0440000`, PLIC interrupt 139): Orange Pi RV2 and
Milk-V Jupiter. It is the K1 counterpart of `dc8200_overlay` (JH7110) and
implements the same SoC-neutral contract,
`headers/private/drivers/video_overlay_ioctl.h` (MIT, version 4):

* `/dev/misc/video_overlay`: exclusive owner. `GET_INFO`, `SHOW`/`HIDE`
  (one test picture), `ALLOC`/`CONFIGURE`/`FLIP` (streaming),
  `WAIT_FLIP`, `GET_CAPTURE`.
* `/dev/misc/video_overlay_capture`: read-only, any number of readers;
  only `GET_CAPTURE` (app_server screenshots, `OverlayCapture.cpp`).

`dc8200_overlay` publishes the same two names, so clients (Netfarer,
VideoWallpaper, app_server, `video_overlay_test`) work unchanged on all
five boards. Each driver refuses `init_hardware()` on the other SoC, so
only one of them ever publishes.

## How it works

* **The desktop stays U-Boot's.** RDMA3 keeps scanning the EFI GOP frame
  buffer (`0x7f700000`, ARGB8888, 1080p60) on composer 2 layer 0. The
  driver never writes its address, format, stride or the output timing.
* **Video: RDMA1.** On Saturn-LE, RDMA1 is the channel that reads raw YUV.
  Formats: NV12 (37), I420 (38), YUY2 (34), XRGB8888 (8). Crop in hardware
  (bounding box; `src_x` even). The RDMA's CSC converts YUV with
  the BT.709 or BT.601 limited-range coefficients. The online scaler 0 scales
  from 1/3x to 10x. TBU2 is set to bypass (contiguous buffers, bus
  addresses), and fbc line memory gets the whole bank 0 as Linux gives an
  odd RDMA with an idle partner (start 0, size 1392 units, unshared).
* **Composer layer 0 is the TOP of the z order**, layer 7 the bottom
  (Linux: `hw_pid = n_planes - 1 - i`, primary plane on layer 7). U-Boot's
  opaque desktop sits on layer 0, so the first image (video on layer 1)
  showed nothing although every register read back right.
  **On top:** layer 0 = RDMA1, layer 1 = the desktop (U-Boot's layer-0
  words), one commit. **Keyed:** layer 0 = the desktop (RDMA3) with
  `color_key_en`, layer 1 = RDMA1. The desktop is transparent where the layer processor's R/G/B
  thresholds match (`key_low`..`key_high`). Holes outside the picture show
  the composer background (`background`).
* **Commit at vsync:** the driver writes shadow registers, then sets
  `CFG_READY` (`0x56c` bit 0). The hardware latches the values at the next
  vsync and clears the bit. Before each write burst the driver waits for
  the previous commit to latch, so all three plane addresses switch
  together. The ONLINE interrupt (139, vsync bit 0 of `0x938`) is enabled
  only while a picture is shown. It measures the frame period and wakes
  `WAIT_FLIP`. If it misbehaves (more than 400 per second, or setting
  `irq off`), the driver polls `CFG_READY` instead.
* **Close restores everything.** The driver saves CTL2, the scaler layer
  id, TBU2, composer layers 0 and 1, the background and the key LP words
  at the first show, and writes them back at hide/close. Then it waits
  for that commit to latch.
* **Memory:** one 12 MiB contiguous pool (4 x NV12 1920x1088) from
  `B_32_BIT_CONTIGUOUS`, which on the K1 is below 2 GiB, so bus address =
  CPU address. A helper applies the 4 GiB -> 2 GiB bus rule if that ever
  changes. The pool is zeroed and flushed, then mapped
  `B_WRITE_COMBINING_MEMORY | B_CLONEABLE_AREA` (Svpbmt NC). Client clones
  inherit NC, so pictures need no cache maintenance; write them with
  sequential 64-bit stores. **Never `B_UNCACHED_MEMORY`** (cached on the
  K1). Without Svpbmt (`beacon_no_pbmt`), the driver flushes the shown
  buffer at every FLIP and CONFIGURE. The pool is kept for the driver's
  lifetime once it has been handed out.
* **Decoder padding:** to show a 1920x1080 picture from a buffer padded
  to 1088 lines, `ALLOC` 1920x1088 and `CONFIGURE` `src_height` 1080
  (`video_overlay_test stream --crop1088` checks this).
* `ALLOC_SCANOUT` (GPU scan-out) returns `B_NOT_SUPPORTED` for now (stage
  b3: needs a powervr import of the K1 pool).

## Attach rules (one image for five boards)

1. `riscv_soc_is_k1()`, else `init_hardware()` fails (JH7110: nothing is
   touched).
2. Settings `~/config/settings/kernel/drivers/saturn_overlay`:
   `enabled false` is the kill switch.
3. Base: a DT node `spacemit,dpu` (Jupiter vendor U-Boot) / `ky,dpu` (RV2
   vendor U-Boot), reg entry named `hdmi`, or a Linux-style
   `spacemit,saturn-hdmi` / `spacemit,dpu-online2`. A node with status
   other than okay means no attach. Without a node, the K1 SoC table is used
   only on known boards (`beacon_k1_board()`). The base must be
   `0xc0440000`.
4. APMU `0x1b8` (HDMI clock): gate bit 0 set and reset bit 9 released,
   else no register is read (a gated block hangs the bus).
5. The display must look like U-Boot left it: CTL2 RDMA3 on and RDMA1
   off, layer 0 = RDMA3, layer 1 off, RDMA3 address = the boot frame
   buffer, active size sane. Anything else: not published (logged).

## Settings (`kernel/drivers/saturn_overlay`, re-read at every open)

| Key | Default | Meaning |
|-----|---------|---------|
| `enabled` | true | false = never attach (read at boot) |
| `verbose` | false | extra syslog lines |
| `irq` | true | false = never use interrupt 139, poll `CFG_READY` |
| `key_lp` | 3 | layer processor that holds the desktop's key thresholds |
| `key_bits` | 12 | key threshold scale: 8, 10 or 12 bits |
| `fbc_mem` | 0 | raw RDMA1 `FBC_MEM_SIZE` word (0 = start 0, size 1392) |
| `debug_writes` | false | allow register writes through `video_overlay_test regs` |

`key_lp`, `key_bits` and `fbc_mem` exist because these facts are **not yet
checked on hardware**. The Linux driver never enables the colour key, and
the exact LP that pairs with RDMA3 and the threshold scale are inferred.
If keyed video shows the desktop's key colour instead of the picture,
change `key_lp` / `key_bits` and run the test again; no reboot is needed.

## Developer register access

`video_overlay_test regs 0x4c38 16` reads DPU registers (offsets from
0xc0440000) through the driver, also while `show` or `stream` runs (it
uses the capture device). `video_overlay_test regs 0x4c58 = 0x3` writes,
only with `debug_writes true` in the settings file; then commit with
`video_overlay_test regs 0x56c = 1`. Interface: `saturn_overlay_debug.h`
(MIT). Reading the DPU through `/dev/misc/mem` works only with one
`sysread` per block (perl `sysseek`/`sysread`; `dd bs=4` returns
0xffffffff after the first word) and some 8-byte-aligned pairs read
0xffffffff there. Never write through `/dev/misc/mem` (it hangs).

## Hardware status (Orange Pi RV2, image test-0.7.1-2026-12-09b)

* Attach via the K1 SoC table (no DPU node in that DT), registers as
  U-Boot left them; IRQ 139 delivers vsync at 60 Hz; no underflow.
* All RDMA1/CTL2/composer writes read back as programmed and CFG_READY
  clears, but the picture was not visible: layer-order bug (see above).
* "revision 0 chip 0" in `info` is expected: no ID register is known for
  Saturn (Linux `dpu_get_version()` returns 0); `hw_power` shows CTL2.

Image test-0.7.1-2026-12-09c (z-order fix), user watching HDMI:
* Seen correctly: XRGB and NV12 bars on top; 640x360 -> 1280x720 scaled
  bars; keyed NV12 bars; `stream --format nv12 --wait --moving` "smooth,
  no tearing".
* Register checks (via `video_overlay_test regs` during the shows): I420
  (fmt 38, three planes, chroma stride 320), YUY2 (fmt 34, stride 1280),
  scaler 0 (delta 0x8000, phase -0x4000, scl_en), keyed (desktop on layer
  0 with key on, LP3 thresholds for (0,80,0) at 12 bits), crop1088 (image
  1920x1088, crop end 1919,1079) all as programmed. RDMA
  `LEFT_SCL_RATIO_V`/init phase read back 0 (write-only?) though scaling
  works; the LP3 `layer_pro_en` bit reads back 0 while the key works.
* Streams: NV12 640x360 30 fps 5.9 % CPU; I420 1920x1080 30 fps 13.9 %
  CPU (copy 4.6 ms/frame, 653 MiB/s into NC memory); every FLIP latched at
  vsync (WAIT_FLIP method scanline); no underflow; vsync IRQ steady.
* Screenshots during on-top and keyed shows contain the picture
  (app_server OverlayCapture).

## Not verified on hardware yet

* I420 and YUY2 by eye (registers checked), crop1088 by eye, VideoWallpaper
  and Netfarer (needs the generic-device patch) on the K1, the Jupiter.
* With CONFIGURE and FLIP in the same frame (`--moving`), FLIP waits for
  CONFIGURE's commit to latch (about 3 ms average); players that only
  CONFIGURE on a rectangle change do not see this.
* RDMA1 accepting YUY2 (34) and I420 (38): Linux lists only NV12 as known
  to work.
* LP colour-key mapping and scale (see settings).
* The RDMA vertical-scale fields (`LEFT_SCL_RATIO_V`, init phase) next to
  scaler 0. If the scaled picture is wrong, compare the unscaled one first.
* That the ONLINE interrupt really is PLIC 139 under U-Boot's setup, and
  that vsync status clears on write-1.
* The fbc-memory partition (the syslog line at attach shows RDMA3's word,
  expected `0x005c0400`).

## Files

`saturn_overlay.cpp`, `saturn_regs.h` (GPL-2.0, see `THIRD_PARTY.md`),
`Jamfile`. Packaging: `AddDriversToPackage misc : saturn_overlay@riscv64`
in `build/jam/packages/Haiku`; test tool `video_overlay_test` in
SYSTEM_BIN (`build/jam/images/definitions/minimum`).
