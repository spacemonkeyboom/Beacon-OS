# linlon_k1: SpacemiT K1 video codec (Arm China Linlon v52_v76)

Hardware video decoder/encoder of the SpacemiT K1 (Orange Pi RV2, Milk-V
Jupiter, Banana Pi BPI-F3): Arm China Linlon v52_v76 ("Mali-V"-derived
MVE), HW id 0x5662/0x5663, revision 80, patch 2; registers 0xc0500000
(64 KiB), PLIC source 74; own MMU; non-coherent DMA. Licence: GPL-2.0-only
(see THIRD_PARTY.md); `linlon_ioctl.h` is MIT.

## Status

| Phase | What | State |
|---|---|---|
| d  | firmware package `k1x_vpu_firmware` (16 .fwb, BSD-3) | built |
| c1 | probe: attach, power domain, clock, reset, HW id, core reset, `/dev/video/linlon/1`, `LINLON_GET_INFO` | works on the RV2 (image 09b) |
| c2 | decode core (mvx port: MMU, firmware loader, protocol v3, RPC memory, session, LSID scheduler, IRQ 74) | works on the RV2: H.264/HEVC/VP9/VP8 bit-exact against ffmpeg |
| c3 | streaming ioctls (`linlon_ioctl.h` v2, wave511 v7 semantics), H.264/HEVC/VP9 (+VP8/MPEG-2/MPEG-4) | works on the RV2 (seek, planes, PTS) |
| c4 | FFmpeg `h264/hevc/vp9_linlon` (`~/beacon/local-build/ffmpeg-media_v2`, package `pkg_v6`) | works on the RV2: 1080p 92-95 fps, bit-exact, seek, resolution switch, software fallback |

## How decoding works (c2/c3)

- `LINLON_STREAM_OPEN` loads `<codec>dec.fwb` from
  `/boot/system/data/firmware/linlon-v52_v76-80-2/`, builds a VPU page
  table (two levels, 4 KiB pages), maps the firmware text at 0x1000 of
  every core region (core n at n * 16 MiB) and its BSS pages (private per
  core, shared inside the "master RW" range), maps the seven protocol
  pages (message, buffer and RPC queues at 0x10079000..0x1007F000), maps
  8 bitstream slots, programs LSID 0 (MMU_CTRL = L0 PTE, BUSATTR 0/0/0x33/
  0x33, SCHED = 1) and queues the job. Then it sends what Linux sends
  (watchdog option, JOB, GO, PING) and waits up to 2 s for the answers.
- The firmware asks the host for memory over the RPC page (MEM_ALLOC in
  the protected region 0x20000000.. or the frame region 0x70000000..);
  the worker thread serves that and every message.
- FRAME_ALLOC_PARAM + SEQUENCE_PARAMETERS tell the frame size and buffer
  count; after the output flush the driver allocates
  `buffers_min + queue_frames + 1` NV12 frame buffers and hands them over.
  Returned frames with a picture go to the GET_FRAME queue; GET_FRAME
  copies the visible part out and gives the buffer back.
- Memory: page tables, firmware, queues and RPC memory come from 1 MiB
  areas mapped non-cacheable (Svpbmt NC), so no cache maintenance is
  needed; bitstream slots are NC too; frame buffers are cached and
  invalidated before each copy-out (`LINLON_OPEN_NC_FRAMES` = NC instead).
  VPU bus address = CPU address, minus 2 GiB for RAM at 4 GiB and up (the
  K1 dma-ranges, `phys_cpu2vpu()` of Linux); pages at 2..4 GiB are refused.
- Interrupt: PLIC 74, handler clears LIRQVE per LSID and wakes the worker
  (which also polls every 20 ms; 2 ms without the handler). More than
  20000 interrupts in 100 ms removes the handler (storm guard).
- One stream on the device at a time (a second STREAM_OPEN gets B_BUSY).
  Close: STOP, flush, SWITCH, job-queue removal, TERMINATE (100 ms bound);
  an LSID that does not terminate gets a core reset before its memory is
  freed.
- Supported output: 8-bit progressive 4:2:0 (NV12/I420). 10-bit,
  interlaced and 4:2:2 streams fail with B_NOT_SUPPORTED (like wave511).

## Attach and bring-up

- Legacy driver (`init_hardware`/`publish_devices`), because the vendor
  U-Boot DTs have no VPU node. It attaches only when `riscv_soc_is_k1()`
  (the loader's SoC id); on the JH7110 it publishes nothing.
- Nothing is touched at boot. The first `open()` brings the VPU up:
  1. power domain on (APMU+0xa8 SLEEP1, SLEEP2, isolation; wait for
     APMU+0xf0 bit 1). No VPU register is read before this.
  2. MPMU_ACGR pll1_d3 tap, APMU+0xa4 clock 819.2 MHz (mux 2, div 1, FC),
     reset bit 0 released.
  3. HW id at 0x00, then the core reset (RESET 0x50 = 1, wait CORELSID
     0x10 = 0xf per core, CLKFORCE 0x24 = 0; 100 ms bound).
- The last `close()` puts the VPU back into reset.
- A failed bring-up still opens, so `linlon_test info` can print why.

## Settings

`~/config/settings/kernel/drivers/linlon_k1`:

    k1_vpu false          # driver off (nothing published)
    verbose true          # trace every APMU write before/after
    k1_vpu_clock_mhz 614  # cap the VPU clock (default 819)
    k1_vpu_irq false      # no PLIC 74 handler: poll every 2 ms

## Test

    linlon_test info       # PASS = v52_v76 id read and core reset done
    linlon_test reopen 20  # power-up/reset path 20 times
    linlon_test start h264 # firmware loads, starts and answers (2 s bound)
    linlon_test start hevc 20
    linlon_test decode clip.h264 --compare clip.framecrc
    linlon_test decode clip.h264 --compare clip.framecrc --seek-at 30
    linlon_test decode clip.hevc --compare clip_hevc.framecrc --planes --i420
    linlon_test decode clip.ivf --codec vp9 --crc

Reference checksums on any machine with FFmpeg:

    ffmpeg -i clip.h264 -pix_fmt nv12 -f framecrc clip.framecrc
    ffmpeg -i clip.h264 -pix_fmt yuv420p -f framecrc clip_i420.framecrc  # with --i420

Host check of the MMU, firmware-image and queue code (no board):

    cd tools && g++ -O1 -Wall -I.. -o /tmp/linlon_host_test \
        linlon_host_test.cpp ../linlon_mmu.cpp ../linlon_fw.cpp
    /tmp/linlon_host_test /path/to/linlon-v52_v76-80-2   # 33074 checks

Expected on a K1: `hardware id 0x5662xxxx` (or 0x5663), revision 80,
patch 2, firmware decode `h264 hevc vp9 vp8 mpeg2 mpeg4 jpeg`. The syslog
has the `linlon_k1:` lines of each step.
