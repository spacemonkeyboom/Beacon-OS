# Wave511 H.264 decode proof (2026-12-03)

Status: **written and compiled, not run on hardware.** It needs a boot
that has already printed `chagall.bin (949120 bytes)`.

## Pieces

| Piece | Path |
|---|---|
| Kernel decode test | `src/add-ons/kernel/drivers/video/wave511_jh7110/decode.cpp` |
| ioctl contract | `src/add-ons/kernel/drivers/video/wave511_jh7110/wave511_ioctl.h` |
| Firmware init (changed) | `src/add-ons/kernel/drivers/video/wave511_jh7110/firmware.cpp` |
| Userland test | `src/bin/wave511_h264_test/wave511_h264_test.cpp` |
| Test clip | `~/beacon/local-build/nf-vid_v1/h264.mp4` (copy of `/tmp/nf-vid`), 320x180, 40 frames, avc1.42C01E, 53095 bytes, sha256 `caa37859e233c53b55996f0a7a5764ed61a8660931de54f2c40ccfca5c4577ee` |
| Reference sources | `~/beacon/refs/wave5-starfive-6.12-2026-12-03/` (StarFive 6.12 wave5, commit `4cecf169f3`) |

## How to run it on the board

    wave511_h264_test /boot/home/h264.mp4 /boot/home/wave511-frame0.pgm

Then read `/boot/system/var/log/syslog` for the `wave511_jh7110:` lines.

Expected on success:

    wave511_jh7110: vpu info: product name ... fw version 0x...
    wave511_jh7110: instance 0 open, stream 17766 bytes at 0x...
    wave511_jh7110: seq: success 1 320x180 (or 320x192) min fb N ...
    wave511_jh7110: registered N+1 linear + N+1 compressed buffers, stride 320
    wave511_jh7110: first display buffer K luma fnv1a 0xa6980bb5
    wave511_jh7110: decoded 40 frames, displayed 40 in ... us

and the app prints `reference (ffmpeg software) 0xa6980bb5: MATCH`.

`0xa6980bb5` is FNV-1a 32 over the 320x180 luma of frame 0 from
ffmpeg's software decode of this clip. H.264 decoding is bit-exact, so a
working hardware decode must match it. The app also writes the luma as a
PGM, so a wrong-but-nonzero picture can be looked at.

A failure prints `decode test failed at stage S`. Stages are in
`wave511_ioctl.h`: 2 VPU_INFO, 3 ALLOC, 4 CREATE, 5 INIT_SEQ,
6 SEQ_RESULT, 7 SET_FB, 8 DEC_PIC, 9 DESTROY. `fail_reason` is
`W5_RET_FAIL_REASON` (or `W5_RET_DEC_ERR_INFO` for a bad sequence).
`first_y_untouched` = 1 means the VPU never wrote the display buffer (it
is pre-filled with 0x5A).

## Sequence (from wave5, rewritten)

1. Map the window RW and the ccache page. Refuse unless product `0x5110`
   and `W5_VCPU_CUR_PC != 0`.
2. Clear stale interrupts; `W5_VPU_VINT_ENABLE` = bits 6, 8, 15.
3. `W5_QUERY GET_VPU_INFO`; log product name and firmware version.
4. Area A (`B_32_BIT_CONTIGUOUS`): stream buffer (2x stream, at least
   1 MiB) + 1784 KiB work buffer. Zero, copy the stream, Flush64.
5. `CREATE_INSTANCE` with `VCORE_INFO=1`, work base/size, sec-AXI
   `0x0 / 0x2D000`, stream start/size, `BS_PARAM=0xf`, `EXT_ADDR=0`,
   `CQ_DEPTH_M1=1`. Instance 0, codec `W_AVC_DEC` (2).
6. `INIT_SEQ` with RD=start, WR=end, `BS_OPTION = EXPLICIT_END |
   STREAM_END` (whole clip is present), option 1. Poll for reason bit 6,
   then `GET_RESULT`: size, min FB count, crop, VLC/param sizes.
7. Area B: task buffer (vlc*2 + param*2), and N+1 of each: compressed
   FB (stride = width aligned 32, height aligned 16 then 32), linear
   YUV420 planar FB, MV, FBC-Y and FBC-C tables (wave5 size formulas).
8. `SET_FB` linear (bwb bit 28 set), then compressed (task buffer regs
   first), eight per command.
9. Loop `DEC_PIC` (RD from `GET_BS_RD_PTR`, WR=end, sec-AXI off,
   `SEQ_CHANGE_ENABLE_ALL_AVC`, force latency 0), poll reason bit 8,
   `GET_RESULT`, checksum the first displayed buffer after a Flush64,
   give each displayed buffer back with `UPDATE_DISP_FLAG`. Stop when
   display index is -1 with no decoded frame, or after `max_frames`.
10. `DESTROY_INSTANCE`. If it fails or any command timed out, the DMA
    areas are **kept**, not freed, because the VPU may still write them.

Bounds: 500 ms per command busy wait, 2 s per interrupt, 400 DEC_PIC
calls. One decode at a time (`B_BUSY` otherwise).

## Firmware init changes in the same patch

The November 30 firmware image (`beacon-wave511-fw-2026-11-30`) predates
these. The next image includes them:

- Remap writes now go control, vaddr, paddr per page, as `remap_page()`
  does. The old image wrote control last.
- Added `CODE_PARAM` (0x118) = 0, `TEMP_BASE` (0x11C) = buffer + 2 MiB,
  `TEMP_SIZE` (0x120) = 1 MiB, `HW_OPTION` (0x12C) = 0, FIO writes of 0 to
  backbone `PROC_EXT_ADDR` (0xFEC0) and `AXI_PARAM` (0xFEE0),
  `SEC_AXI_PARAM` (0x180) = 0, and `PROG_AXI_ID` (0xFE0C) = 0 if
  `VPU_CONFIG0` (0x98) bit 16 is set. Linux writes all of these before
  `INIT_VPU`.
- After the busy bit clears, `W5_RET_SUCCESS` (0x108) is checked. Zero
  logs `init refused, fail reason ...` and the firmware is not marked
  running. The success line text is unchanged.

So: if the November 30 firmware image boots and prints the success line,
good; if it times out or the decode later fails at stage 2, these
changes are the first suspect fixed in the next image.

## Guessed vs confirmed

Confirmed (on the host, 2026-12-03):
- Both targets compile for riscv64 with the Haiku cross tools.
- The app's MP4 to Annex-B conversion, built on Linux with
  `-DWAVE511_HOST_TEST`, gives 17766 bytes that ffmpeg decodes to 40
  frames with frame 0 luma `0xa6980bb5` (ffmpeg's own
  `h264_mp4toannexb` output is 17765 bytes; it differs by one start-code
  byte, same pictures).

Not confirmed (nothing has run on the board):
- That `chagall.bin` (949120 bytes) accepts these commands. The Nov 28
  VF2 report says that blob hung a long 1080p60 stream around frame 52;
  the 952768-byte `wave511_dec_fw.bin` did not. 40 small frames may pass.
- Polling `W5_VPU_VPU_INT_STS` with the PLIC source masked. Linux has
  the same 5 ms poll fallback when no IRQ exists, so it should work.
- Flagging the stream end at `INIT_SEQ` time. V4L2 sets it only at
  drain. If `INIT_SEQ` or the first `DEC_PIC` misbehaves, clear
  `BSOPTION_HIGHLIGHT_STREAM_END` until the last frames.
- Secondary AXI: base 0, size 0x2D000 given at open, `USE_SEC_AXI` = 0,
  copied from the StarFive match data (no `sram_size`).
- Display order equals decode order (Constrained Baseline, no B frames),
  so the first displayed frame is frame 0.
- Flush64 on a buffer the CPU never wrote, before reading it, is enough
  to see the VPU's writes.

## Next image needs

Package / image (not changed by this patch):

- `build/jam/packages/Haiku`: `wave511_jh7110@riscv64` is already under
  `AddNewDriversToPackage video`.
- `build/jam/images/definitions/minimum`, next to `hmulti_tone@riscv64`:

      wave511_h264_test@riscv64	# Beacon: Wave511 H.264 decode proof

Test-image `UserBuildConfig` (gitignored, never for a published image):

    AddFilesToHaikuImage home
        : ~/beacon/local-build/nf-vid_v1/h264.mp4
        : h264.mp4 ;

plus the existing `chagall.bin`, `chagall-LICENSE.txt` and SSH key lines.

## Board results and the bitstream ring (2026-12-03, later)

Image `test-wave511-fw2-2026-12-03` on the Orange Pi RV, whole clip in one linear stream buffer:

| Clip | Frames | Time (DEC_PIC loop) | Frame 0 luma vs ffmpeg raw yuv420p |
|---|---|---|---|
| 320x180 Baseline | 40/40 | 75 ms | exact (`0xa6980bb5`) |
| 720p Baseline, 1.6 MB | 150/150 | 508 ms (~295 fps) | exact |
| 720p High (B-frames), 1.6 MB | 150 decoded, 148 displayed | 557 ms (~270 fps) | exact |
| 1080p Baseline, 3.27 MB | stopped at 95 | — | exact |
| 1080p High, 3.23 MB | stopped at 95 | — | exact |

Both 1080p clips stopped with `DEC_PIC: no interrupt bit 8 in 2000 ms` at the access unit that crosses about 2.0 MiB into the
stream (frame 96 ends at 2.013 MiB and 1.986 MiB). The test app's old reference `0xcda2a1b9` was ffmpeg's *full-range gray*
output; the right reference is the raw luma.

**Whether 2 MiB is a real limit: not settled.** Checked and ruled out in code: the stream buffer was 2x the clip (6.5 MB) and
`W5_CMD_DEC_BS_SIZE` was set to that; the whole area was flushed; the area is one contiguous run below 4 GiB. The firmware
remap covers only the 2 MiB code area, not stream addresses. Secondary AXI is off (`USE_SEC_AXI` 0). Nothing in the StarFive
wave5 sources caps the stream size; Linux always uses a ring of 4x the V4L2 source buffer size and refills it. Untested
guesses: the firmware's linear-mode read pointer or prefetch wraps at 2 MiB, or the end flag set from INIT_SEQ changes how far
it reads ahead.

**Change (compiled, not yet on hardware):** `decode.cpp` now feeds the clip through a 1 MiB ring (`bs_ring`, `ring_fill`,
`ring_set_rd`, `ring_program`, `ring_refill_running`, `wait_interrupt_fed`). It copies from user memory in chunks of at most
256 KiB with `user_memcpy`, flushes each written range, and never fills the last byte (rd == wr means empty). It refills
before every DEC_PIC from the `GET_BS_RD_PTR` read pointer. On `BSBUF_EMPTY` it refills and sends `W5_UPDATE_BS` (0x8000),
at most 64 times per picture. The end flag is set only once the last byte is in. The clip limit went from 4 MiB to 64 MiB. The
syslog summary line now also prints frames/s and how much was fed in how many fills. `wave511_h264_test` compares against
the built-in reference only for the 320x180 clip, takes `--ref 0x...` for any other, prints frames/s, and returns 3 when the
ioctl fails (the 1080p failures returned 0 before).

Next image: run all five clips again. If 1080p still stops at 2 MiB of *fed* data, the cause is not the buffer layout.

## 1080p stop at 2 MiB consumed: diagnostic build (2026-12-03, night)

*Pending; compiled, not run on the board.*

**Seen on the ring image** (`test-wave511-ring-2026-12-03`): the 1 MiB ring works (720p crosses the
wrap; tiny clip MATCH; 720p 294/268 fps). Three noisy 1080p clips still time out in DEC_PIC
(`no interrupt bit 8 in 2000 ms`, seen `0x140`) at 95, 95 and 93 frames. Each time the access unit
being decoded (or the one the decoder reads ahead into to find the end) is the one that crosses
**2 MiB = 2097152 bytes of total stream consumed** — the same point as the old single 6.5 MB linear
buffer. A clean 1080p clip (639 KB total) decodes 150/150 at 170 fps. So the limit follows bytes
consumed, not buffer layout or address.

**What StarFive does that we do not:** `wave5_flush_l2_cache()` calls `sifive_ccache_flush_entire()`
for any range of 512 KiB or more and per-line Flush64 only below that. The JH7110 L2
(`starfive,jh7110-ccache`) is 2 MiB, the same number as the stop. StarFive also re-flushes a
display frame buffer before giving it back (`wave5_vpu_dec_buf_queue_dst`). We flush only with
per-line Flush64 (same stores as dwmac).

### New in this build (ioctl version 2; all options off = old behaviour)

`wave511_h264_test` options: `--flush-l2`, `--flush-ring`, `--flush-frames`, `--no-explicit-end`,
`--no-rd-rewrite`, `--secaxi-zero`, `--verbose`, `--selftest`, `--ring KIB` (64..16384),
`--work KIB` (1024..4096), `--bsopt 0xBITS` (ORed into `W5_BS_OPTION`; 0x80000000 =
`RD_PTR_VALID`), `--flags 0xBITS`.

On a DEC_PIC (or INIT_SEQ) timeout the driver now dumps: VCPU PC (twice, to see if it moves),
INT_STS, VINT_REASON, REASON_USR, BUSY, RET_SUCCESS, FAIL_REASON, QUEUE_STATUS, CMD_DONE, SEQ_DONE,
ERR/WARN info, BS RD/WR/OPTION registers, the host ring bookkeeping (rd, wr, free, bytes consumed,
bytes fed, eos), then — only if the firmware is not busy — a `GET_BS_RD_PTR` query. It prints 32
bytes around the host and the VPU read pointer as the CPU sees them after Flush64, next to the
same bytes of the clip, marked `(same)` or `(DIFFERENT)`.

`--selftest` (CPU only): times a read of 1 MiB with the lines cached, right after Flush64 of every
line, and after 4 MiB of other memory went through the L2. If "after Flush64" is close to "after
eviction" and well above "cached", Flush64 really takes lines out of the L2. If it is close to
"cached", Flush64 does not evict and DMA coherence by Flush64 is broken. It also checks the data
survived the flush. It does **not** prove the VPU sees the data; no safe device readback path was
used (no other DMA engine is touched).

### Order to try on the board (one image, no rebuild)

```
cd /boot/home
C=/boot/home/vid2/h264-1080p-baseline.mp4
wave511_h264_test --selftest /boot/home/h264.mp4          # 1 does Flush64 evict?
wave511_h264_test --verbose $C                             # 2 baseline + full dump
wave511_h264_test --flush-l2 $C                            # 3 StarFive-style whole-L2 flush
wave511_h264_test --flush-frames $C                        # 4 frame/task buffers
wave511_h264_test --flush-ring --flush-frames --flush-l2 $C   # 5 everything
wave511_h264_test --bsopt 0x80000000 $C                    # 6 RD_PTR_VALID
wave511_h264_test --no-rd-rewrite $C                       # 7 leave fw read pointer alone
wave511_h264_test --ring 4096 $C                           # 8 bigger ring
wave511_h264_test --ring 256 $C                            # 9 smaller ring
wave511_h264_test --work 2048 $C                           # 10 work buffer 2 MiB
wave511_h264_test --secaxi-zero $C                         # 11 secondary AXI size 0
wave511_h264_test --no-explicit-end $C                     # 12 no explicit-end bit
grep -a wave511 /boot/system/var/log/syslog | tail -40
```

A run that times out leaves its DMA areas allocated (the VPU may still own them): roughly the
ring + work buffer plus the task and frame buffers, tens of MiB of RAM per failed 1080p run. On the
8 GB board a dozen failures is fine; reboot if `create_area` starts failing. Earlier boots showed a
new run works after a timed-out one (instance 0 is created again). Stop at the first
option that decodes all 150 frames and report which.

## Mid-stream DEC_PIC stall: version-3 build (2026-12-03, late night)

*Compiled, not run on the board. Root cause NOT confirmed.*

**What the board runs established** (version-2 build, all twelve options): no flush option, ring
size, work size, `RD_PTR_VALID`, secondary-AXI size or explicit-end change fixes it. The stall is
deterministic per clip (1080p noisy ~95 frames, 93 with a 3-byte offset, 720p-big 156, 360p-big
358), so it is not the 2 MiB L2 size after all. At the stall the VPU is idle, `QUEUE_STATUS` is
`0x10000` (one DEC_PIC queued in the instance queue, no reports), `RET_SUCCESS` 1, no error, and the
VPU read pointer sits on the next access unit with correct bytes in the ring. The command order
matches wave5 step by step.

**Suspected cause (unconfirmed):** the firmware takes a queued DEC_PIC only when it has a frame
buffer it may write to and room for its report. With every buffer either referenced, reordered or
(as the firmware believes) still on display, it leaves the command queued with no error — exactly
what the dump shows. Candidates: a display flag we never clear (the loop cleared only the single
`DISPLAY_INDEX` of each result, and never looked at the mask the firmware returns), a report that
`GET_RESULT` did not drain, or `min_fb + 1` buffers being one too few for these streams. Cache
coherence of the frames is now unlikely (every flush combination failed).

### New in this build (ioctl version 3; old options unchanged)

- After every picture the driver issues `UPDATE_DISP_FLAG` and reads back `W5_RET_DEC_DISP_IDC`.
  Nothing should stay set (the test holds no buffers); the most flags ever left set is returned as
  `disp_leak_max` and logged the first time it rises.
- Per picture (`--verbose`): POC, realloc index, `QUEUE_STATUS` after DEC_PIC and after
  GET_RESULT, display flags, warn info; notification/err are logged whenever non-zero.
- **Rescue on timeout** (on by default, `--no-rescue` to fail at once like before): after the
  usual dump it logs the display flags, queue counts, the `GET_DEBUG_INFO` primary reason and the
  GDI bus registers, then tries in order (each with a bounded 2 s wait):
  1. drain held reports with GET_RESULT (and return their display buffers);
  2. clear the display flags the firmware still reports;
  3. clear every registered display flag.
  The first step that makes the picture start is reported (`rescue_kinds` 1/2/4) and decoding
  continues. Whichever step works names the cause.
- `--heal-disp`: clear every display flag after every picture (prevention instead of rescue).
- `--extra-fb N`: register N (0..8) frame buffers beyond `min_fb + 1`.

The default path still clears only the displayed buffer, so a run without options shows the
diagnosis without changing behaviour before the stall.

### Board commands (after the next image; no rebuild)

```
cd /boot/home
C=/boot/home/vid2/h264-1080p-baseline.mp4
wave511_h264_test --verbose $C                 # 1 diagnosis + rescue
grep -a -E 'rescue|still set|timeout dump|notification' /boot/system/var/log/syslog | tail -40
wave511_h264_test --no-rescue --heal-disp $C   # 2 prevention by flags alone
wave511_h264_test --no-rescue --extra-fb 2 $C  # 3 more buffers alone
wave511_h264_test --no-rescue --extra-fb 2 --heal-disp $C   # 4 both
wave511_h264_test /boot/home/h264.mp4          # 5 tiny clip still MATCH
```

Reading the results: step 1 prints `rescues N (kinds K ...)`. Kind 1 = held reports, 2 = leaked
display flags, 4 = flags the firmware did not report but needed clearing. `rescues 0` with a
timeout means none of these is the cause; then send the `debug reason` and GDI values from syslog.
If 2 or 3 decodes all 150 frames, that option becomes the default.

## Version 4 (2026-12-03 late): the ~4 MiB stall budget

### What the board showed (test-wave511-diag2-2026-12-03)

- The rescue run on 1080p-baseline found display flags 0x0 of 0x3f, report queue 0, instance queue 1 at the stall. Draining
  reports and clearing display flags did not start the queued DEC_PIC. **Frame buffers and reports are ruled out.**
- Every stall fits one budget: *stream bytes consumed + frames decoded × S(resolution) ≈ 4 MiB*.

| Clip | Frames at stall | Bytes consumed |
|---|---|---|
| 1080p noisy (3 clips) | 95 / 95 / 94 | 2091022 / 2062316 / 2084539 |
| 1080p clean, 10 s | 150 | 637782 |
| 720p noisy, 5 MB | 156 | 2688875 |
| 360p noisy, 3.3 MB | 358 | 2999152 |

  Solving gives S ≈ 22–24 KB per 1080p frame (about 3 bytes per 16×16 macroblock), ≈ 9.6 KB at 720p, ≈ 3.3 KB at 360p.
  The 5 s clean 1080p clip (150 frames total) ends just under the budget, which is why it passed. The stall does not depend
  on timing: a run made 2× slower by extra flushing stops on the same frame.

### Ruled out by reading StarFive's driver against decode.cpp

DEC_PIC registers (`wave5_vpu_decode`), CREATE_INSTANCE, SET_FB order and registers (linear then compressed, task buffer
before the compressed pass, no overlap of MV_COL0..7 with 0x1d4), the task-buffer size (vlc × 2 + param × 2), the CQ depth,
the firmware init (`wave5_vpu_init`: PO_CONF, command-register clear, remap, CODE_PARAM, TEMP 1 MiB, HW_OPTION, backbone
writes, AXI IDs all 0 in StarFive's config), GET_RESULT and the IRQ acknowledgement (`wave5_vpu_handle_irq`) all match.

### Suspected (not confirmed)

The budget's shape (bitstream-proportional + per-macroblock) is the VLC/param data the firmware writes into the **task
buffer**. If the firmware appends instead of reusing those buffers, or treats part of the task buffer as a ring that is never
released, decoding stops when it fills. This is a hypothesis; the version 4 options test it.

### Version 4 additions

- `task_pct` (`--task-pct N`, 50..400): the task buffer is that percent of `vlc × vlc_num + param × 2`.
- `vlc_num` (`--vlc-num N`, 1..4): VLC buffers in that formula (default 2, as wave5).
- A **high-water scan**: the task and work buffers are zeroed before the VPU gets them. At the end of a run, or at the first
  timeout, the driver drops the lines with Flush64 and finds the highest non-zero byte. It logs the whole task buffer, the work
  buffer, and each region (vlc 0..n, param 0..1, in wave5's sizing order). With `--verbose` it logs this every 16 pictures,
  which shows whether writes march forward without wrapping. The app prints `task buffer … written up to …`.

### Board commands (in this order)

```
cd /boot/home
V=/boot/home/vid2
wave511_h264_test --no-rescue --verbose $V/h264-1080p-clean10.mp4
grep -a -E 'task buffer|written up to' /boot/system/var/log/syslog | tail -40
wave511_h264_test --no-rescue --task-pct 200 $V/h264-1080p-clean10.mp4
wave511_h264_test --no-rescue --task-pct 200 $V/h264-1080p-baseline.mp4
wave511_h264_test --no-rescue --task-pct 50 $V/h264-1080p-clean10.mp4
wave511_h264_test --no-rescue --vlc-num 4 $V/h264-1080p-baseline.mp4
wave511_h264_test /boot/home/h264.mp4
```

How to read it:
- If the high-water mark climbs every 16 pictures and the stall comes when it nears the end of a region, the task buffer is
  the budget. Then `--task-pct 200` should push the clean10 stall from frame 150 to about 300 (all 300 frames), and
  `--task-pct 50` should pull it earlier. That confirms it, and the fix is to find what makes the firmware reuse the space.
- If the high-water mark stays flat (reused per picture), or the stall frame does not move with `--task-pct`, the task buffer
  is not the budget. Then compare the work-buffer mark against its 1784 KiB.
- The last command checks that the tiny clip still matches the reference.

## Version 5: the task buffer stall (2026-12-03)

**Confirmed on the board (diag3 image):** the mid-stream stall is the
firmware task buffer. The high-water scan showed the firmware writing the
task buffer from the start in one direction: the first VLC region full, the
second filling (0xeee2c at picture 112, 0x262e6b at the stall at 150), the
param regions never touched. Doubling the buffer (`--task-pct 200`) decoded
h264-1080p-clean10 300/300 at 173.8 fps; halving it failed the first picture.

**Suspected cause (fix not yet run on hardware):** `chagall.bin` is the
StarFive vendor-SDK firmware. That SDK sizes the task buffer as
`vlc * 3 + param * 4` and passes `COMMAND_QUEUE_DEPTH - 1 = 3` at
CREATE_INSTANCE. We had copied the Linux wave5 values (`vlc * 2 + param * 2`,
depth 2), which belong to the different `wave511_dec_fw.bin`. A 2026-11-28
VisionFive 2 report (see WAVE511-FIRMWARE.md) saw the same thing: chagall.bin
under the Linux driver finished short streams and hung a longer 1080p one.
The stall point fits the firmware refusing a picture once less than about one
VLC buffer (~6.3 MB of 15.5 MB) is left before the end of the buffer we gave
it, i.e. its wrap point lies beyond our smaller buffer.

**Fix:** defaults are now the vendor values (VLC 3, CQ depth 4, task buffer
24.3 MB at 1080p). Ioctl version 5 adds `cq_depth`. Test options:
`--cq-depth N`, `--vlc-num N`, `--linux-layout` (2/2, the old setup).

**Verify on the board:**

```
cd /boot/home
V=/boot/home/vid2
wave511_h264_test --no-rescue --verbose $V/h264-1080p-clean10.mp4
wave511_h264_test --no-rescue $V/h264-1080p-baseline.mp4
wave511_h264_test --no-rescue --verbose $V/h264-720p-big.mp4
grep -a -E 'task buffer|written up to' /boot/system/var/log/syslog | tail -30
wave511_h264_test --no-rescue --linux-layout $V/h264-1080p-clean10.mp4
wave511_h264_test /boot/home/h264.mp4
```

Pass: the first three decode every frame, and in the verbose scan the task
high-water mark stops climbing (or the VLC regions refill from the start)
instead of running to the end. `--linux-layout` should still stall at 150
(control). The tiny clip must still MATCH. If the vendor layout only moves
the stall further out, the firmware never wraps with this blob, and the next
step is the 952768-byte `wave511_dec_fw.bin` (Debian `wave511-firmware`),
which the Linux layout was written for.

**Result (image test-wave511-cq4-2026-12-03): fixed.** Every long clip
decodes to the end with the vendor layout; `--linux-layout` still stalls.
See FINDINGS.md.

## API (ioctl version 6, extended in 7): streaming decode

For userland decoders (an ffmpeg/libavcodec wrapper, later a media-kit
plug-in). The contract is `wave511_ioctl.h`; the driver code is the end of
`decode.cpp`. Everything runs in the caller's thread with bounded waits.
`WAVE511_DECODE_TEST` still works (it accepts struct version 5 to 7).
Version 7 additions are marked; see "Version 7" below.

### Session

* `open("/dev/video/wave511/1", O_RDWR)` claims the decoder. One open
  descriptor at a time: a second `open()` fails with `B_BUSY`. The one-shot
  test and a stream also exclude each other (`B_BUSY`).
* The firmware must be running: call `WAVE511_LOAD_FIRMWARE` once (no
  buffer; `B_OK` if already running).
* `close()` ends the stream. Teardown happens in the driver's `free` hook,
  when no ioctl is running any more: a command in flight is ended (stream
  end flagged, at most 0.5 s), then `DESTROY_INSTANCE` (bounded retries).
  If the instance cannot be destroyed the DMA areas are kept (the VPU may
  still write into them) and the decoder stays busy until reboot.
* All calls on the descriptor are serialised by one lock; a `DECODE` that
  waits holds it for at most its `timeout_us`.

### Calls

| ioctl | buffer | does |
|-------|--------|------|
| `WAVE511_STREAM_OPEN` | `wave511_stream_open` | `version` = 6 or 7 (`flags` must be 0 with 6; with 7 it takes the `WAVE511_OPEN_*` test switches), `codec` = `WAVE511_CODEC_H264`; optional `max_width`/`max_height` (default 1920, max 1920), `queue_frames` (decoded pictures the driver holds for you, default 2, max 8), `ring_kib` (default 1024). Maps the decoder, `CREATE_INSTANCE` (work buffer 1784 KiB, CQ depth 4). Re-opening on the same descriptor tears the old stream down first. |
| `WAVE511_STREAM_FEED` | `wave511_stream_feed` | Copies Annex-B bytes from `data` into the bitstream ring. Returns `accepted` (may be less than `size`: the ring is full, retry the rest after `DECODE`/`GET_FRAME`) and `ring_free`. `WAVE511_FEED_EOS`: no data after this; `WAVE511_FEED_PTS`: `pts` belongs to the access unit in these bytes. Both flags take effect only on the call that gets every byte accepted, so a caller can retry the remainder with the same flags. After EOS, FEED returns `B_NOT_ALLOWED` until `FLUSH`. |
| `WAVE511_STREAM_DECODE` | `wave511_stream_decode` | Runs `INIT_SEQ` once data is there (then allocates frame buffers and `SET_FB`), then `DEC_PIC` while there is data and fewer than `queue_frames` pictures wait. `timeout_us` = longest wait for the VPU in this call (0 = look once, max 2 s); `max_pictures` = stop after that many results (0 = no limit). Returns `B_OK` with `status_flags` (below), `pictures` taken, `frames_ready`. Error returns mean the stream failed (`STREAM_INFO.last_error`; `STREAM_OPEN` again). |
| `WAVE511_STREAM_GET_FRAME` | `wave511_stream_frame` | Copies the next displayed picture into `buffer` as `WAVE511_FMT_I420` or `WAVE511_FMT_NV12`, cropped to the display size, tightly packed: Y `width*height`, then I420 Cb and Cr planes or one NV12 CbCr plane of `((width+1)/2)*((height+1)/2)` samples each. Also `sequence` (display order since OPEN/FLUSH), `pts` + `WAVE511_FRAME_HAS_PTS`, `WAVE511_FRAME_ERROR` (decoder reported an error, picture concealed), `fb_index`, `pic_type`. `B_WOULD_BLOCK`: nothing waiting. `B_BUFFER_OVERFLOW`: buffer too small, picture kept, `bytes` = size needed. `buffer` NULL drops the picture. The frame buffer goes back to the firmware (its display flag is cleared) before the next `DEC_PIC`. |
| `WAVE511_STREAM_FLUSH` | none | Seek. Ends a command in flight, `FLUSH_INSTANCE`, clears every display flag, drops queued pictures, empties the ring, clears EOS and the PTS queue. The sequence and frame buffers are kept; if `FLUSH_INSTANCE` is refused (or a flush lands during `INIT_SEQ`) the instance is recreated and the next data must carry SPS/PPS again. Feed from a keyframe; sending SPS/PPS before it is always safe. |
| `WAVE511_STREAM_INFO` | `wave511_stream_info` | `phase` (`WAVE511_PHASE_*`), `last_error`, `fail_reason`, coded `pic_width`/`pic_height`, `crop_*`, `display_width`/`display_height`, `min_fb`, `fb_count`, `stride`, `profile`, `fw_version`, `ring_size`/`ring_free`, counters (`frames_decoded`/`displayed`/`fetched`/`dropped`, `frame_errors`, `starvations`, `queued`, `bytes_fed`/`bytes_consumed`) and `decode_usecs` (VPU time from DEC_PIC issue to done) / `copy_usecs` (GET_FRAME copies, Flush64 included) for fps; v7: `flush_usecs` (the Flush64 part). |
| `WAVE511_STREAM_GET_FRAME_PLANES` (v7) | `wave511_stream_frame_planes` | Same queue as `GET_FRAME`, but copies into the caller's planes: `plane[0..2]` + `stride[0..2]` (I420 Y/Cb/Cr, or NV12 Y/CbCr), `max_width`/`max_height` = the largest picture they hold. `B_BUFFER_OVERFLOW` (picture kept, `width`/`height` = needed) if the picture or a row does not fit; `B_BAD_ADDRESS` (picture kept) if a plane is not user memory; `plane[0]` NULL drops. Returns `flush_us`/`copy_us` of the call. |

`status_flags`: `SEQ_READY` (sequence known, INFO valid), `NEED_DATA`
(feed more or EOS), `FRAME_READY`, `QUEUE_FULL` (take frames first), `BUSY`
(a picture is still decoding, call again), `END` (stream ended; drain the
frames), `SEQ_CHANGED` (new SPS size or profile: drain, then `STREAM_OPEN`
again).

### Typical loop

```
open, LOAD_FIRMWARE, STREAM_OPEN
for each packet (one access unit, Annex-B, with its pts):
    feed(packet, PTS) until all accepted; between partial feeds:
        decode(timeout 20 ms) and get_frame until B_WOULD_BLOCK
    decode(timeout 0); get_frame until B_WOULD_BLOCK
at the end: feed(size 0, EOS); loop decode(20 ms) + get_frame until END
seek: FLUSH, then feed SPS/PPS + keyframe
```

`DECODE` with timeout 0 issues the next `DEC_PIC` and returns, so the VPU
decodes while the caller copies frames. A picture needs the start of the
next access unit (or EOS) before the firmware knows it is complete, so
output lags the input by about one access unit; the firmware asks for more
data with `BSBUF_EMPTY` (counted in `starvations`), and the next `DECODE`
after a `FEED` sends `UPDATE_BS`.

### PTS

The VPU does not carry timestamps. Each PTS-flagged feed pushes one value on
a 64-entry FIFO; every picture the firmware reports as decoded pops one, and
the display output carries the value of its decoded picture. That is right
when the caller feeds exactly one access unit per PTS-flagged FEED (what a
libavcodec packet is). Pictures the firmware skips would shift the mapping;
use `sequence` and the container's frame rate if that matters.

### Chroma layout

The linear (display) buffers are registered with `W5_COMMON_PIC_INFO`
`cbcr_interleave` = 0 and `nv21` = 0, i.e. planar 4:2:0: Y (`stride` x
`align16(height)`), then Cb, then Cr, each `stride/2` x `align16(height)/2`.
That is the StarFive wave5 `FORMAT_420` / `cbcr_interleave = false` case
(`wave5-vpu-dec.c`, YUV420 three-plane payload `(stride/2)*(height/2)`).
I420 output copies the planes; NV12 output interleaves Cb/Cr in the copy.
The board checks Y and both chroma planes against ffmpeg (`--ref-yuv`).

### Interrupts

Completion is still polled (`poll_interrupt()`, 200 us steps, every wait
bounded); no PLIC 13 handler is installed. Reasons: the firmware loader
(`firmware.cpp`, not to be touched) and the one-shot test poll and clear
`W5_VPU_VPU_INT_STS` themselves, so a handler would race them for the
reason bits; the line is level-triggered and an unacknowledged source would
storm the hart, and this could not be tested on the board in this change.
With the PLIC source never enabled, nothing reaches the CPU. The cost is a
200 us granularity on each wait, small next to 3-6 ms per 1080p picture.
A handler (clear reason, release a semaphore, then one owner for all
paths) is the next step once it can be board-tested.

### Test (`wave511_h264_test --stream`)

```
wave511_h264_test --stream [--frames N] [--nv12] [--ref-yuv ref.yuv] \
    [--yuv-out /boot/home/wave511-frame0.yuv] clip.mp4
```

Feeds 64 KiB chunks, pulls frames as they come, writes frame 0 as I420,
compares every frame the reference file holds (Y, Cb, Cr FNV-1a) and prints
fps including feed and copy-out, plus the driver's VPU time and per-frame
copy time. References: `ffmpeg -i clip.mp4 -frames:v N -f rawvideo
-pix_fmt yuv420p ref.yuv` (made on the laptop in
`~/beacon/local-build/wave511-ref-yuv_v1`). Tiny clip frame 0: Y 0xa6980bb5,
Cb 0xf049692c, Cr 0x41269292.

## Version 7 (2026-12-04): copy-out cost, GET_FRAME_PLANES

### What was measured (board, 2026-12-04, ioctl v6)

1080p VPU decode 157-199 fps, but `GET_FRAME` cost 6.1-6.6 ms per 1080p
frame (I420, 3,110,400 bytes), 2.73 ms at 720p, 0.19 ms at 320x180: about
2.0-2.2 ms per MB at every size, so the cost is per byte/line, not per
call. Through the ffmpeg wrapper (`ffmpeg-wave511_v2`) 1080p ran at 70-75
fps because the picture was copied twice: driver -> bounce buffer ->
`AVFrame`. Logs: `~/beacon/serial-logs/wave511-stream-boot-2026-12-04/`.

### Why the copy-out is slow (from the code; split confirmed by the v7 counters)

The frame buffers are **not** uncached. `dma_create()` makes an ordinary
cached `B_32_BIT_CONTIGUOUS` area (riscv64 cannot make RAM uncached by page
attributes anyway, see WAVE511-DMA.md). Per frame, v6 did three things:

1. **Flush64 of the whole frame buffer**, one store to `0x02010200` and one
   `fence iorw,iorw` per 64-byte line: 3.2 MB = ~50,000 MMIO store + fence
   round trips (the whole buffer including the 8 rows of coded padding).
   This has to happen: the CPU read the same buffer a few frames ago, so
   stale clean lines can still sit in L2.
2. **Reads from DRAM.** After the flush every line misses. The v2
   self-test measured 455 us per MiB read right after Flush64, so ~1.35 ms
   of reading for a 1080p frame is the floor for any CPU copy.
3. **The copy loop.** `user_memcpy()` on riscv64 is
   `arch/generic/user_memory.h`: setjmp + the kernel's
   `generic_memcpy.c`, one 8-byte load and store per iteration, no
   unrolling. Each load miss stalls the in-order U74 before the store;
   nothing overlaps the next line's DRAM read. Chroma went one
   `user_memcpy` per row (1,080 setjmp calls per frame, small next to the
   rest).

Version 7 reports the split: `STREAM_INFO.flush_usecs` (step 1) inside
`copy_usecs` (all three), and per call in `GET_FRAME_PLANES`.

The uncached alias (`+0x4_0000_0000`) was considered and rejected for
reading frames: uncached loads are single-beat bus reads with no line
fill, far slower than cached DRAM reads for a 3 MB copy, and every later
reader of that memory would pay the same.

### What changed in the driver (v7)

* **Flush only what is copied:** the cropped Y rows and the two chroma
  ranges, not the whole buffer (1080p: 1080 of 1088 rows, -0.7%; mostly
  a correctness-neutral tidy-up).
* **Unrolled copy-out:** inside one `user_access()` per plane: 64 bytes per
  round (eight loads, then eight stores), plus a look-ahead load 256 bytes
  ahead in the same source row so the next line's DRAM read overlaps this
  line's copy. Falls back to `memcpy` only when source and destination
  cannot both be 8-byte aligned. Rows that are contiguous on both sides go
  as one run. Used by `GET_FRAME` too, so v6 clients get it.
* **`WAVE511_STREAM_GET_FRAME_PLANES`:** the copy goes straight into the
  caller's planes with the caller's strides. The ffmpeg wrapper v3 passes
  the `AVFrame` from `ff_get_buffer()` (Firefox's shared-memory texture,
  through its `get_buffer2` + `AV_CODEC_CAP_DR1`), so a picture is copied
  once, VPU buffer -> texture. The bounce buffer and the second copy are
  gone.
* **Test switches** (`wave511_stream_open.flags`, v7 only):
  `WAVE511_OPEN_FLUSH_ONE_FENCE` issues the Flush64 stores back to back
  with one fence at the end (stores to one register stay in order; whether
  the ccache has dropped every line by the time the fence retires is what
  `--ref-yuv` runs must show, many times, before this is trusted);
  `WAVE511_OPEN_PLAIN_COPY` uses the v6 `user_memcpy` loop for A/B timing.
* **Compatibility:** `WAVE511_IOCTL_VERSION` 7, `WAVE511_IOCTL_MIN_VERSION`
  6. `STREAM_OPEN` accepts 6 or 7; `DECODE_TEST` 5 to 7. `GET_INFO` with the
  old 16-byte `wave511_info` reports **version 6** (the v2 wrapper and old
  tests compare for equality); with the new 32-byte struct it reports 7,
  `min_version` 6 and `features` (`WAVE511_FEATURE_FRAME_PLANES`).
  `stream_info` keeps its size (`flush_usecs` replaced two reserved words).
  Session rules are unchanged: one session per descriptor, bounded waits,
  teardown in `free`.

### Zero-copy options and trade-offs

| Option | Copies per picture (Firefox) | Cost | Risk |
|--------|------------------------------|------|------|
| v6 + wrapper v2 | 2 CPU copies (driver -> bounce, bounce -> texture) + Flush64 | ~6.4 ms + the wrapper copy (est. ~4 ms) at 1080p | none, the baseline |
| **v7 `GET_FRAME_PLANES` + wrapper v3 (done)** | 1 CPU copy into the texture + Flush64 | the driver copy only | low: same queue, same buffer return; the caller's memory is written under `user_access()` and a fault keeps the picture queued |
| Map the display buffers into the caller (`clone_area` read-only, a `RELEASE_FRAME` call returns the buffer to the VPU) | 0 in the decoder; Firefox's software path then copies the `AVFrame` itself (it only skips its copy for buffers from its own `get_buffer2`) | Flush64 stays (the CPU still must not read stale lines); the copy moves into Firefox | higher: the VPU cannot reuse a buffer the app holds (more frame buffers, decode stalls if the app keeps frames), release on team death/close, an area per session visible to the team, buffers freed under a live mapping. Worth it only for a consumer that reads YUV once in place (a media-kit node or a GPU upload), not for Firefox's shmem path |
| Uncached alias for reads | 1 copy, no flush | much slower reads | rejected above |

So for Firefox the planes call already reaches the minimum (one copy into
memory the compositor reads). What is left per picture is the Flush64 walk
and one DRAM-to-DRAM copy; if the counters show the flush dominates, next
steps are the one-fence switch (once proven) or flushing a buffer's lines
right after the copy while they are hot, and measuring which is cheaper.

### Test (`wave511_h264_test --stream`, v7 options)

```
wave511_h264_test --stream [--planes] [--one-fence] [--plain-copy] ...
```

`--planes` uses `GET_FRAME_PLANES` into three separate buffers with padded
strides (row + 64-byte round-up + 32, the shape of an `AVFrame`), repacks
them for the reference compare, and prints the per-call Flush64 and copy
time. Every run against a v7 driver also prints
`copy-out split: Flush64 X ms/frame, copy Y ms/frame (...)`.


## Media Kit add-on (2026-12-04): `wave511_h264`

`src/add-ons/media/plugins/wave511_h264` (MIT) puts the streaming API
behind Haiku's `Decoder` interface, so MediaPlayer (and every
`BMediaTrack` user) decodes H.264 on the Wave511. Details and the plug-in
priority rules: the add-on's `README.md`. In short:

* **Selection:** `GetSupportedFormats()` lists H.264 (`'ffmp'`, codec 27,
  the ffmpeg add-on's description) only when a `/dev/video/wave511` node
  answers v6/v7 and `LOAD_FIRMWARE` succeeds (or the node is busy). The
  device is opened on the first `Decode()`, with a 1.5 s retry on `B_BUSY`.
  Where the hardware cannot take a stream (busy, > 1920x1920, profile >
  High, error, sequence change) the add-on runs the ffmpeg add-on's decoder
  in-process if it is installed, replaying chunks since the last key frame.
* **Per picture:** chunk (length-prefixed NALs) -> Annex-B with SPS/PPS from
  avcC after open/seek -> one `STREAM_FEED` with `WAVE511_FEED_PTS` ->
  `STREAM_DECODE` (timeout 0 after a feed, 20 ms when nothing could be fed;
  at most 40 PTS values outstanding unless the VPU reports `NEED_DATA`) ->
  `GET_FRAME_PLANES` into 64-byte-aligned I420 planes -> BT.709 (>= 720
  lines) / BT.601 conversion to `B_RGB32` (or `B_YCbCr422`) on the caller
  plus up to 3 threads. `STREAM_OPEN`: `queue_frames` 2, ring 1 MiB (less
  contiguous memory). Output is always `B_RGB32` (`B_YCbCr422` only with
  `BEACON_WAVE511_YUV422=1`): MediaPlayer's YCbCr422 bitmaps failed on the board.
* **Seek:** `SeekedTo()` -> `STREAM_FLUSH`, SPS/PPS before the next unit
  (the reader seeks to a key frame). A refused flush closes the descriptor;
  the next `Decode()` reopens.
* **End:** chunk provider error -> `FEED` size 0 with `WAVE511_FEED_EOS`,
  drain until `WAVE511_SF_END`, then `B_LAST_BUFFER_ERROR`. No progress for
  3 s counts as a hardware error (failover).
* **MP4 reader:** the riscv64 image has no ffmpeg add-on and so no MP4
  reader; the add-on carries a video-only one (non-fragmented MP4/MOV,
  `avc1`/`avc3`), which steps aside when the ffmpeg add-on is installed.
  Checked on the laptop against ffmpeg: every PTS of a High-profile B-frame
  clip with an edit list, frame-exact Annex-B, moov at start and at end.
* **Not yet measured:** fps through MediaPlayer. Expected cost per 1080p
  picture: driver copy ~3-6 ms (v7 numbers above) + conversion (~2 M pixels
  over 4 harts) + app_server drawing the 8 MB RGB32 bitmap into the
  uncached frame buffer, which is likely the limit (as for Netfarer).

### Driver: frame buffers in separate areas, DMA accounting (2026-12-04)

Board: after a day of Netfarer/YouTube streams every new stream (and the
one-shot test on the tiny clip) failed with `sequence failed: Out of memory
(reason 0x0)` / stage 7: `dma_create()` could not get one physically
contiguous run below 4 GiB. Until now the task buffer (~23 MiB, VLC x 3 +
param x 4, the same at every size) and all frame buffers were ONE area:
~94 MiB at 1080p with 10 buffers, ~55 MiB at 720p. Reading the stream code
found no leak in open/close/flush/error paths (teardown runs in the `free`
hook, also when the owning team dies); the only paths that keep areas are
the deliberate ones after a firmware timeout. One of them was a real leak:
the one-shot `WAVE511_DECODE_TEST` kept its areas after a timeout but
released the decoder, so each timed-out test leaked them. Changes:

* stream: task buffer and each frame buffer get their own area
  (`stream_free_frames()`); the largest contiguous run is now the task
  buffer. The sequence code frees old frame areas before allocating.
* `DECODE_TEST`: after a timeout that keeps the areas, the decoder stays
  busy until reboot (as a wedged stream does) instead of leaking again.
* syslog: `stream: instance open ...; driver DMA N KiB in M areas`, the
  sequence line adds KiB per frame and the total, `stream: closed; driver
  DMA ...` (should be 0 KiB in 0 areas), and every failed allocation logs
  `dma: <name>: N KiB contiguous below 4 GiB failed ... (driver holds ...;
  free memory ...)`. Driver-held > 0 after close = leak; 0 held with lots of
  free memory = fragmentation. The kernel also logs
  `vm_page_allocate_page_run(): Failed to allocate run of length ...`.
  On a running board `listarea 1 | grep wave511` lists any areas the driver
  still holds (read-only check).
