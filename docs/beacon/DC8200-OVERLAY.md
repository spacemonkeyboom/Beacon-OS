<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# DC8200 overlay planes on the JH7110 (Orange Pi RV, VisionFive 2 / Lite)

Status 2026-12-04: stage-1 driver and test app run on the Orange Pi RV
(XRGB/NV12/I420/YUY2, 2x scaling and keyed mode all shown correctly).
Stage 2a (streaming ioctls, version 2) is confirmed on the board with
`dc8200_overlay_test stream` and Netfarer's video overlay. Sections 1-4 were written before the
board tests. Facts marked *(Linux)* come from the StarFive
vendor DRM driver. Facts marked *(board)* come from our own serial logs.
Facts marked *(guess)* still need a board test.

Sources (copies in `~/beacon/refs/`):

* `refs/dc8200-vs-drm-2026-12-04/`: StarFive Linux
  `JH7110_VisionFive2_6.12.y_devel` @ `4cecf169f38e`,
  `drivers/gpu/drm/verisilicon/` (`vs_dc_hw.[ch]`, `vs_dc.c`,
  `vs_plane.c`, `vs_gem.c`, ...). GPL-2.0, VeriSilicon. Screened: no
  embedded instructions.
* `refs/jh7110/u-boot-orangepi-full/drivers/video/starfive/sf_vop.c`:
  vendor U-Boot. Our loader's `BEACON_DC_REPLAY` replays its 47 writes.
* Our logs: `disp: dc ... 24=0x5720` (every boot), and `ccache: frame
  buffer is uncached, no flusher needed` (every image since rv61).

## 1. What the hardware has

The JH7110 DC8200 reports revision **0x5720** (register 0x24) *(board)*,
so Linux uses `DC_REV_0`: 2 displays, 6 layers and 2 cursors *(Linux)*.

| Linux plane | id | display | z (default) | scaler | formats | register offset |
|---|---|---|---|---|---|---|
| Primary   | PRIMARY_PLANE_0 | 0 (HDMI) | 0 | 1/3x..10x | full list | primary block, +0 |
| Overlay   | OVERLAY_PLANE_0 | 0 | 1 | **1/3x..10x** | full list, rotation | overlay block, **+0x0** |
| Overlay_1 | OVERLAY_PLANE_1 | 0 | 2 | none | full list | overlay block, +0x4 |
| Primary_1 | PRIMARY_PLANE_1 | 1 | 3 | yes | full list | primary block, +0x4 |
| Overlay_2 | OVERLAY_PLANE_2 | 1 | 4 | yes | full list | overlay block, +0x8 |
| Overlay_3 | OVERLAY_PLANE_3 | 1 | 5 | none | full list | overlay block, +0xc |
| Cursor / Cursor_1 | | 0 / 1 | top | none | ARGB8888 32/64 px | 0x1468.., +0x1080 |

U-Boot sets exactly this up. The replay writes 0x1540/0x2540 (overlay 0,
z 1), 0x1544/0x2544 (z 2), 0x1548/0x2548 (`0xc` = z 4, display 1) and
0x154c/0x254c (`0xd`), all with format ARGB, enable off, and the shadow
bit set. **So overlay 0 (offset 0) is the plane to use**: it is on HDMI's
display 0, it sits above the desktop, and it scales.

Formats on the full list (`primary_overlay_format0`) *(Linux)*: XRGB/ARGB
4444/1555/8888/2101010 in all four swizzles, RGB565, **YUYV/YVYU** and
UYVY/VYUY (packed 4:2:2), **YUV420/YVU420** (3 planes, hardware code
YV12 = 0xf), **NV12/NV21** (code 17, uv_swizzle for NV21), NV16/NV61 and
P010. Linear and Verisilicon tiled layouts; a DEC400 compressor exists
and we ignore it. Strides must be 32-byte aligned (`pitch_alignment`).
**Address registers are 32 bits, so every buffer must be below 4 GiB**
(memory-port addresses, 0x4000_0000..0xFFFF_FFFF). Use
`B_32_BIT_CONTIGUOUS`, the same as Wave511.

## 2. Register map: overlay 0 on display 0

Offsets are from the DC base **0x2940_0000**. Linux maps 0x29400800 and
subtracts 0x800, which comes to the same thing. For overlay 1, add 4 to
every overlay offset.

| Offset | Name | Contents / what we write |
|---|---|---|
| 0x1540 | OVERLAY_CONFIG | bit31 shadow "valid"; bit30 YUV->RGB on (YUV formats); bit29 RGB->RGB matrix (Linux sets it for RGB); bit28 degamma; bit27 DEC400; bit25 clear; **bit24 enable**; bit22 ROI; bits20:16 **format**; bit15 uv swizzle; bits14:13 ARGB/RGBA/ABGR/BGRA swizzle; bits12:8 tile (0 = linear); bits7:5 colour space (0 = 601, 1 = 709, 3 = 2020); bits4:2 rotation/flip; bits1:0 transparency (0 opaque, 2 colour key) |
| 0x2540 | OVERLAY_CONFIG_EX | bits2:0 z position; bit3 display 1 |
| 0x15c0 | OVERLAY_ADDRESS | Y (or packed) plane, 32-bit memory-port address |
| 0x1840 / 0x1880 | OVERLAY_U/V_ADDRESS | Cb (NV12: CbCr) plane / Cr plane |
| 0x1600 | OVERLAY_STRIDE | Y stride in bytes |
| 0x18c0 / 0x1900 | OVERLAY_U/V_STRIDE | chroma strides (NV12: = Y stride; I420: Y/2) |
| 0x17c0 | OVERLAY_SIZE | source `width | height << 15` |
| 0x1640 | OVERLAY_TOP_LEFT | `x | y << 15` on screen |
| 0x1680 | OVERLAY_BOTTOM_RIGHT | `x2 | y2 << 15`, exclusive (DRM dst x2/y2) |
| 0x1c00 | OVERLAY_SCALE_CONFIG | 0x33 taps (Linux default); **bit8 scaler on** |
| 0x1a40 / 0x1a80 | SCALE_FACTOR_X/Y | 16.16, `((src-1) << 16) / (dst-1)`; 1.0 = 0x10000 |
| 0x1bc0 | INIT_OFFSET | 0x80008000 |
| 0x1ac0/0x1b00, 0x1b40/0x1b80 | H/V filter index/data | 128 words each from Linux `horKernel` / `verKernel` |
| 0x1ec0..0x1fc0, 0x2000..0x2080 | YUVTORGB_COEF0..4, D0..D2 | 9 coefficients (pairs packed `c0 | c1 << 16`) + 3 offsets |
| 0x22c0 / 0x2300 | Y / UV clamp | `min | max << 16` (64..940 / 64..960) |
| 0x1580 | OVERLAY_BLEND_CONFIG | 0x3548 none (out = a*fg + (1-a)*bg), 0x3450 premultiplied, 0x3950 coverage |
| 0x16c0 / 0x1700 | SRC/DST_GLOBAL_COLOR | plane alpha `<< 24` (0xff000000 = opaque) |
| 0x1740 / 0x1780 | COLOR_KEY / _HIGH | source key range of THIS plane (transparency 2) |
| 0x1dc0 | WATER_MARK | 0 (Linux default) |
| 0x1d00 / 0x1d40 | ROI origin/size | unused |

The registers the overlay design shares with the rest of the DC:

| Offset | Name | Use |
|---|---|---|
| 0x2518 | PANEL_CONFIG_EX (display 0) | **bit0 = hold shadow registers** (set while writing, clear to latch at the next vsync) |
| 0x1518 | FRAMEBUFFER_CONFIG (primary) | bits30:26 format (U-Boot: 6 = ARGB8888), bits10:9 transparency (2 = colour key), bit5 underflow (read) |
| 0x1cc0 | FRAMEBUFFER_CONFIG_EX | bit12 shadow valid (reads 0 after latching *(board)*: we wrote 0x3000 and read 0x2000), bit13 enable, bits18:16 z |
| 0x1508 / 0x1510 | FRAMEBUFFER_COLOR_KEY / _HIGH | primary key range (ARGB) |
| 0x1528 | FRAMEBUFFER_BG_COLOR | U-Boot leaves **0xdeadbeef**, so a light blue where no plane covers |
| 0x1430 / 0x1440 | DISPLAY_H / V | active in bits 15:0 (1920 / 1080) |
| 0x0024 / 0x0030 | revision / chip id | 0x5720 |

### Minimum programming sequence (overlay 0, NV12, no scaling)

This is the order of `vs_dc_commit()` -> `plane_ex_commit()` ->
`plane_commit()` *(Linux)*, cut down to one plane:

1. Picture in a `B_32_BIT_CONTIGUOUS` area below 4 GiB, stride a
   multiple of 32. Written through the cached mapping, then **Flush64
   every 64-byte line** (ccache 0x0201_0000 + 0x200, memory-port
   address). Linux calls `sifive_ccache_flush_entire()` in `update_fb()`
   for the same reason. Never program the DC with the 0x4_0000_0000
   alias.
2. `0x2518 |= 1` (hold), `0x1540 &= ~bit31`.
3. YUV->RGB: write the 16-entry BT.709 (or 601) table to 0x1ec0..0x2300.
4. `0x15c0 = Y`, `0x1840 = Y + stride*h`, `0x1880 = 0`, `0x1600 =
   stride`, `0x18c0 = stride`, `0x1900 = 0`, `0x17c0 = w | h << 15`,
   `0x1dc0 = 0`.
5. Scaler: `0x1a40 = 0x1a80 = 0x10000`, `0x1c00 = 0x33` (bit8 off). To
   scale, load the filter tables, then write the factors and set bit8.
6. `0x1640 = x | y << 15`, `0x1680 = (x+w) | (y+h) << 15`.
7. `0x16c0 = 0x1700 = 0xff000000`, `0x1580 = 0x3548`.
8. `0x2540 = 1` (z 1, display 0).
9. `0x1540 = bit24 | 17 << 16 | bit30 | 1 << 5`, i.e. 0x41110020.
10. `0x1540 |= bit31`, then `0x2518 &= ~1`. The plane appears at the
    next vsync.

To hide it: hold, `0x1540 &= ~bit24`, release, then **wait a few frames
before freeing the buffer**. The DC only reads memory, so freeing too
early shows garbage, but nothing gets corrupted.

To flip between frames, write a new 0x15c0/0x1840 inside the hold
bracket. The shadow latch makes the change land at vsync, so it does not
tear. We have no vblank interrupt yet. `AQ_INTR_ACKNOWLEDGE` (0x10) and
the PLIC line are a stage-2 item, and a timer pacing at 60 Hz is fine to
start with.

### Cache and coherency

* The DC8200 does not snoop the L2 *(board, 2026-11-20)*. Everything the
  CPU writes must be pushed out by Flush64, or written through the
  uncached alias **after** a Flush64 of that range.
* Wave511 output buffers are already `B_32_BIT_CONTIGUOUS` and already
  flushed by the VPU path. The VPU writes them by DMA, so they are in
  DDR. **A decoded frame can be scanned out directly (zero copy)**, as
  long as its layout matches. Wave511 linear output is planar 4:2:0
  (I420) with luma stride `align_up(w, 32)` and chroma stride
  `stride/2` (`decode.cpp`). At 1920 or 1280 wide, the chroma stride
  (960, 640) is 32-aligned. At odd widths such as 854 (stride 864,
  chroma 432) it is not. Fixes: align the Wave511 stride to 64, or ask
  Wave511 for NV12 (`cbcr_interleave` = 1), where the chroma stride
  equals the luma stride. *(guess: whether the DC really rejects a
  16-aligned chroma stride is untested.)*
* Before the VPU reuses a buffer the DC is still showing, wait until the
  DC has latched the next buffer (one vsync after the flip). Otherwise
  the picture tears.

## 3. The current framebuffer path, on paper

**The ccache flusher thread does not run in today's images.** Since rv61
the loader hands app_server the frame buffer through the uncached DDR
alias (0x4_FE00_0000 for DDR 0xFE00_0000), and `start_frame_buffer_flusher`
(`src/system/kernel/arch/riscv64/arch_platform.cpp`) returns early with
"frame buffer is uncached, no flusher needed". Every syslog since rv61
shows that line *(board)*.

When it did run (rv6..rv60), it did one Flush64 store plus a fence per 64-byte
line over 0x7e9000 bytes (8,294,400), which is **129,600 MMIO stores every
50 ms**. At an assumed 50-150 ns per store, that is 6.5-19 ms per pass, or
13-39 % of one U74 hart at `B_DISPLAY_PRIORITY`. It never blocked
app_server, but nothing showed on screen faster than 20 Hz, and it tore.
`dc8200_overlay_test bench` measures the real ns per line.

Today's cost is in app_server itself. `AccelerantHWInterface` always
double-buffers: a malloc'd B_RGBA32 back buffer, and `_CopyBackToFront()`
copies every dirty rectangle into the front buffer with `memcpy` per row.
The front buffer is the uncached alias mapping, so **every copied byte is
an uncached store over the system port**. A video playing in a 1280x720
window costs 3.7 MB of uncached writes per frame (110 MB/s at 30 fps),
on top of decode-to-RGB, Firefox's SwComposite, and the copy into the
back buffer. The uncached store rate on the U74 is not measured yet.
`bench` reports it as "uncached alias memcpy" and turns it into ms per
full 1080p frame. If it comes out near 100-200 MB/s, the screen copy
alone caps a 720p window near 30-50 fps and a full-screen 1080p video
near 12-25 fps, before any other work. Reads from the alias (screenshots,
`ReadBitmap`) are far slower again. Keep them off the hot path.

Suggestions, in order of payoff:

1. **Video on overlay 0** (this document). It removes the YUV->RGB step,
   the composite, the back-buffer copy and the uncached copy. The VPU
   frame goes straight to scanout.
2. If `bench` shows that cached writes + Flush64 beat uncached writes by
   a wide margin, map the front buffer cached again and Flush64 only the
   dirty rectangles in `_CopyBackToFront`. That needs a small
   accelerant/kernel hook. It is far better than the old 50 ms
   whole-screen flusher.
3. Page-flip the primary plane: two scanout buffers, with 0x1400 swapped
   inside the hold bracket at vsync. That removes tearing.
4. Hardware cursor (0x1468 CURSOR_CONFIG, 0x146c address, 0x1470
   location; 32x32 or 64x64 ARGB). The software cursor no longer dirties
   the screen on every mouse move.

## 4. Mapping to Haiku's accelerant overlay API

The hooks are in `headers/private/graphics/video_overlay.h`. app_server
calls them from `AccelerantHWInterface` (`AcquireOverlayChannel`,
`AllocateOverlayBuffer`, `ConfigureOverlay`, `HideOverlay`). A client
asks with `B_BITMAP_WILL_OVERLAY` and gets the buffer pointer through
`overlay_client_data`.

| Hook | DC8200 implementation |
|---|---|
| `B_OVERLAY_COUNT` | 1 (overlay 0; overlay 1 later, unscaled) |
| `B_OVERLAY_SUPPORTED_SPACES` | `B_YCbCr422` (= YUYV, format 7: what MediaPlayer's VideoView asks for), `B_RGB32` (format 5), plus a **Beacon NV12/I420 space** (Haiku has none: its `B_YCbCr420`/`B_YUV420` are odd packed layouts the DC cannot read). Proposal: a private `B_BEACON_NV12` and `B_BEACON_I420` in a Beacon header, layout implied by `overlay_buffer.bytes_per_row` (chroma right after `bpr*height`). |
| `B_OVERLAY_SUPPORTED_FEATURES` | `B_OVERLAY_COLOR_KEY | B_OVERLAY_HORIZONTAL_FILTERING | B_OVERLAY_VERTICAL_FILTERING` (mirroring via the rotation field, FLIP_X = 1, later) |
| `B_ALLOCATE_OVERLAY_BUFFER` | `B_32_BIT_CONTIGUOUS` area, stride rounded to 64, cloned into app_server/client; fill `buffer` (virtual) and `buffer_dma` (memory-port physical). Zero copy: an ioctl that wraps an existing Wave511 frame area instead. |
| `B_RELEASE_OVERLAY_BUFFER` | Hide if this buffer is on screen, wait a vsync, delete the area |
| `B_GET_OVERLAY_CONSTRAINTS` | view: h/v alignment 1 (2 for 4:2:x), width 16..4096; window: 16..1920x1080; h_scale/v_scale 1/3 .. 10 |
| `B_ALLOCATE_OVERLAY` / `B_RELEASE_OVERLAY` | single token for overlay 0; release = hide |
| `B_CONFIGURE_OVERLAY(token, buffer, window, view)` | Source crop `view` → set the address to the crop's start (Y + v_start*bpr + h_start; chroma likewise) and OVERLAY_SIZE = view size. `window` minus offsets → 0x1640/0x1680. Scale factors from view size vs. the displayed window size. Key: see below. Everything inside the hold bracket. NULL buffer/window = hide. |

**Colour key.** Haiku's model is destination keying. app_server fills
the view with the overlay colour (`Overlay::fColor`, (0, 80, 0)) and
passes `overlay_window.red/green/blue` value+mask. The video must show
only where the desktop has that colour, so windows on top hide it
correctly. The DC8200's colour keys are source keys: pixels of a plane
that match its key become transparent. So we invert the z order. The
overlay goes to **z 0** (0x2540 = 0), the primary to **z 1** (0x1cc0
bits 18:16 = 1), and the primary gets transparency = key (0x1518 bits
10:9 = 2) with 0x1508/0x1510 = the key range `[value & mask, value |
~mask]` per channel. Linux allows mutable zpos on both planes
(`drm_plane_create_zpos_property(.., 0, layer_num-1)`), so the hardware
should accept it *(guess until stage 1b runs)*. The primary format also
changes from ARGB to XRGB (5), so app_server's alpha byte cannot cut holes.
Fallback without keying: overlay on top (z 1), rectangle only. Fine for
full-screen video, wrong when a window or menu overlaps the video.

Where the hooks live: today's display is the generic `framebuffer`
accelerant over the boot frame buffer. Stage 2 adds the overlay hooks to
it behind a probe (`open("/dev/misc/dc8200_overlay")` succeeds → export
the hooks; otherwise return NULL as today), with the register work in
the kernel driver behind ioctls. Later, the full GPL jh7110_display
driver (PROGRESS 2026-11-20 plan) takes over mode setting and the
BEACON_DC_REPLAY loader code, and the hooks move there.

## 5. Staged plan

### Stage 1: static picture from a test app (written, compiles)

* Driver `src/add-ons/kernel/drivers/graphics/dc8200_overlay/` (GPL-2.0;
  `dc8200_regs.h` holds the Linux facts, `dc8200_overlay_ioctl.h` is MIT).
  Legacy driver, publishes **`misc/dc8200_overlay`** (not
  `graphics/`, so app_server never tries to load an accelerant for it).
  Loads only when the boot frame buffer is the JH7110 uncached alias,
  the PMU says VOUT is powered (0x1703_0080 bit 4), revision is 0x5720
  and 0x1400 equals the boot frame buffer minus the alias. Otherwise it
  maps nothing and does not publish.
* ioctls: `GET_INFO` (register dump), `SHOW` (copies a user picture into
  a `B_32_BIT_CONTIGUOUS` area, Flush64, programs overlay 0, optional
  scaling, optional **keyed** mode), `HIDE` (restores every register it
  changed), `BENCH` (cached vs Flush64 vs uncached alias rates).
* **Tied to the fd:** close (or the app being killed) hides the overlay
  and restores the registers. Only one open at a time.
* Test app `src/bin/dc8200_overlay_test/` (MIT): colour bars + grey
  ramp in NV12/I420/YUY2/XRGB, or a raw file, shown for N seconds.
  `--keyed` opens a borderless window in the key colour and puts the
  overlay under the desktop.

### Stage 1b: zero copy from Wave511

An ioctl in wave511_jh7110 that returns the physical address and stride
of a decoded frame (or exports its area), plus a `SHOW_PHYS` in
dc8200_overlay that takes an address instead of a copy. Pace flips with
`snooze` at the stream's frame rate. Release a frame back to the VPU one
vsync after the next flip.

### Stage 2a: streaming ioctls (driver version 2, confirmed 2026-12-04)

Netfarer needed a moving picture before the accelerant hooks, so the
driver got three ioctls (`dc8200_overlay_ioctl.h`, version 2):

* `ALLOC {format, width, height, count}`: one 12.6 MB
  `B_32_BIT_CONTIGUOUS` pool (4 x NV12/I420 1080p), allocated on first
  use, Flush64'd once, and mapped through the **uncached alias** as a
  `B_CLONEABLE_AREA`. The client clones it and writes pictures directly
  (64-bit stores only, 741 MiB/s measured; no flush needed). Luma stride
  is the width rounded up to 64, so the I420 chroma stride stays 32-byte
  aligned. The pool stays allocated until the driver unloads, and is
  leaked on unload if it was ever handed out. A client's clone can outlive
  its file descriptor, so these pages must never return to the allocator.
  Since 2026-12-05 the pool (and the stage-1 picture) comes from the
  boot-reserved Beacon DMA pool first ([DMA-POOL.md](DMA-POOL.md)): after
  hours of Netfarer a fresh 12 MiB `B_32_BIT_CONTIGUOUS` run no longer
  existed (`vm_page_allocate_page_run(): Failed to allocate run of length
  3060`). `create_area` stays as the fallback.
* `CONFIGURE {flags, buffer, src crop, dst rect, key_low, key_high,
  background}`: the stage-1 programming sequence, plus a source crop.
  `src_x` must be a multiple of 128 px for 4:2:0 and `src_y` must be even.
  Linux's VF2 path never offsets the address for a crop, so the alignment
  is kept conservative. Keyed mode takes a per-channel key **range** and
  sets 0x1528 (BG colour, normally U-Boot's 0xdeadbeef light blue) to
  `background` while the plane is shown. Flags 0 hides the plane.
* `FLIP {buffer}`: writes 0x15c0/0x1840/0x1880 inside the hold bracket
  (0x2518 bit 0, 0x1540 bit 31). Lands at the next vsync without tearing.

`dc8200_overlay_test stream [--size WxH] [--dst WxH] [--keyed] [--moving]
[--file raw.i420] [--fps N]` drives these ioctls. It prints the copy cost,
the flip cost and its own CPU use.

Netfarer's key: the window fills the video rect with (16, 0, 16). The
desktop is transparent for R and B in 1..16 with G = 0, which also covers
the key darkened by a translucent black (YouTube's control gradient).
Pure black (0, 0, 0) stays opaque, so black windows over the video do not
leak. The background is set to black, so a stray key-range pixel outside
the overlay shows black instead of light blue. Confirmed on the board
2026-12-04 with the stage-1 `show --keyed` test (bars visible only in the
key window, desktop intact).

### Stage 2: accelerant hooks

The hooks from section 4 in the framebuffer accelerant (or a new
`dc8200` accelerant), the Beacon NV12/I420 colour spaces, vblank
interrupt (PLIC, `AQ_INTR_*`) for flips, and the Firefox path (other
agent) using `B_BITMAP_WILL_OVERLAY`. Afterwards: hardware cursor and
primary page flipping.

## 6. Risks and recovery

* **Can a wrong write blank HDMI?** Yes. The driver writes only overlay-0
  registers, 0x2518 bit 0, and in keyed mode the primary's 0x1518 (format
  and transparency), 0x1cc0 (z, shadow) and colour keys. It never writes
  timing (0x1430..0x1448), panel start (0x1ccc), the primary address,
  clocks or HDMI. The worst plausible outcomes:
  * The overlay covers part or all of the screen with garbage or a solid
    colour (wrong address, format or stride). The desktop still runs
    underneath.
  * Keyed mode: if the key or z order is wrong, the desktop vanishes and
    you see 0xdeadbeef light blue (BG colour) or the video. Also expected
    the first time: a desktop shifted in colour, if XRGB vs ARGB matters.
  * 0x2518 bit 0 left set: shadow registers stop latching. The desktop
    keeps updating, because scanout reads memory, but further overlay
    changes do not show.
  * Reading the DC while VOUT is off can stall the bus. The driver checks
    the PMU first, and the display is on whenever the desktop is visible.
* **Recovery, in order:** (1) wait. The test app hides after `--seconds`
  (default 10). (2) Ctrl+C or kill the app (from serial/Terminal). Close
  hides and restores. (3) `dc8200_overlay_test info` shows what is set.
  (4) Power-cycle. The loader re-runs the PMU/CRG/HDMI restore and
  `BEACON_DC_REPLAY` on every boot, so nothing persists. Never remote-reboot
  the board. The user power-cycles it.
* Bandwidth: one extra 1080p NV12 plane is about 190 MB/s at 60 Hz on top
  of the 500 MB/s primary scan. Should be fine; watch 0x1518 bit 5
  (underflow, shown by `info`).

## 7. Board test steps (stage 1)

Image additions (not done by this agent). A legacy driver goes into
`drivers/bin` with a `dev/misc` link. In `build/jam/packages/Haiku`:
`AddDriversToPackage misc : dc8200_overlay@riscv64 ;`. In the image
definition: `dc8200_overlay_test@riscv64`. Then, on the board:

1. `dc8200_overlay_test info`. Expect revision 0x5720, primary
   0xfe000000 stride 0x1e00, 0x1540 = 0x00060000 or 0x80060000, overlay
   not visible. Syslog: `dc8200_overlay: revision 0x5720 ...`. If the
   device is missing, `grep dc8200_overlay /var/log/syslog` shows why.
2. `dc8200_overlay_test bench`. Send the whole output (MiB/s, ns per
   Flush64 line, ms per 1080p CopyBackToFront).
3. `dc8200_overlay_test show --format xrgb --seconds 10`. RGB first
   (simplest path): colour bars at 100,100, 640x360, white on the left,
   then yellow, cyan, green, magenta, red, blue, black, with a grey ramp
   below.
4. `dc8200_overlay_test show --seconds 10`. The same in NV12, BT.709.
   Colours should match step 3 closely. If they are swapped or green,
   say what you see.
5. `dc8200_overlay_test show --format i420` and `--format yuy2`.
6. Scaling: `dc8200_overlay_test show --size 640x360 --dst 1280x720
   --pos 320,180`.
7. Keyed: `dc8200_overlay_test show --keyed --seconds 15`. The bars
   should show only inside the borderless window. Drag another window
   (e.g. Terminal) over that area: it should cover the bars. The rest of
   the desktop should look unchanged.
8. Run `info` again after each step and send the output: 0x1540 back to
   enable off, 0x2518 = 0, 0x1518 back to 0x18000000.

Expected syslog lines: `dc8200_overlay: overlay shown: fmt ...
config 0x...`, `dc8200_overlay: overlay hidden, registers restored`,
`dc8200_overlay: bench ...`.
