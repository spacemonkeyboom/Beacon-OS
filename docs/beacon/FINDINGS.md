<!-- SPDX-License-Identifier: MIT -->
# Beacon findings: bugs and hardware quirks worth knowing

Things we learned bringing Haiku up on the Orange Pi RV (StarFive JH7110,
SiFive U74 cores, VIA VL805 USB, AP6256 / BCM43456 Wi-Fi). Most of them apply
beyond this board: to other Haiku ports and forks, to other RISC-V boards, and
to anyone using the same chips or the OpenBSD drivers. Each entry says what
we saw, why it happens, and the fix, with the file to look at. Use anything
here freely (the text is MIT; code keeps the licence named in its file).

Status: **confirmed** = tested on hardware; **pending** = written, not yet
confirmed.

## RISC-V / kernel

### Spurious page faults on the U74 (stale invalid TLB entries) — confirmed
* **Seen:** random `PANIC: page fault with interrupts disabled`, e.g. a store
  to a thread's own kernel stack. `dump_virt_page` shows the page valid,
  readable, writable, accessed and dirty.
* **Why:** the RISC-V privileged spec lets a core cache a translation that
  was invalid. Haiku does not `sfence.vma` when a PTE goes from invalid to
  valid, so a CPU can keep faulting on a page that is mapped.
* **Fix:** in the page-fault trap, walk the active page table; if it allows
  the access, flush that one entry and return (Linux does the same).
  `src/system/kernel/arch/riscv64/arch_int.cpp`, `beacon_spurious_page_fault()`.
  It logs the first 8 cases; we see a few per boot.

### Profiling panic: a leftover per-CPU profiling timer fires on another thread (2026-12-04) — pending (kernel built, not yet on a board)
* **Seen (Orange Pi RV, profiling Netfarer with `profile`):** `PANIC: page fault with interrupts disabled` in `profiling_event(timer*)+0x1e`, storePageFault, tval `0x20`, from `timer_interrupt` while thread "Worker Launcher" was in `thread_exit()` → `delete_sem_internal()` (`serial-logs/profiler-panic-2026-12-04_v1/panic-excerpt.log`). `0x20` is `offsetof(struct timer, hook)`: the first thing `profiling_event()` does after taking the lock is `debugInfo.profile.installed_timer->hook = NULL`, and the current thread's `installed_timer` was NULL. It had already run `clear_thread_debug_info()` in `thread_exit()`, so this timer was not its own. Not the U74 stale-TLB fault above (the address is NULL+0x20).
* **Why:** `user_debugger.cpp` keeps one profiling timer per CPU and assumes that the thread on that CPU owns it. The scheduler cancels the timer in `user_debug_thread_unscheduled()`, but only if `THREAD_FLAGS_DEBUGGER_INSTALLED` is set (`scheduler.cpp` `switch_thread()`). When the debugger detaches (`nub_thread_cleanup()` → `update_threads_debugger_installed_flag()`, e.g. `profile` quitting), another CPU clears that flag on every thread. Profiled threads that are running keep their timers armed. At the next context switch the hook is skipped, so the timer stays in that CPU's queue and later fires on whatever thread runs there. A second route: `B_DEBUG_MESSAGE_START_PROFILER` set `installed_timer = NULL` while a timer from an earlier run (`STOP_PROFILER` does not cancel it) could still be queued. Upstream Haiku has the same code (latest upstream change to the file, 2026-12-03, is unrelated).
* **Fix:** (1) `profiling_event()` now gets its `timer*` and ignores a timer that is not the current thread's `installed_timer`: it marks it unscheduled (`hook = NULL`) and returns. (2) `switch_thread()` also calls `user_debug_thread_unscheduled()` when `fromThread->debug_info.profile.installed_timer != NULL`, so a running thread's timer is always cancelled on its own CPU, even after the debugger is gone (`thread_resumes()` still re-arms only with a debugger). (3) START_PROFILER no longer overwrites `installed_timer`.
* **Files:** `src/system/kernel/debug/user_debugger.cpp` (`profiling_event()`, START_PROFILER), `src/system/kernel/scheduler/scheduler.cpp` (`switch_thread()`).
* **Test:** profile Netfarer (and other multi-threaded apps) many times, including quitting `profile` while the target runs and threads exit. Expect no panic.

### X512's riscv64 fixes (from X547/haiku `riscv-milkv-titan`) — pending
Cherry-picked with authorship kept: same-team check on context switch,
SBI timer clear, i-cache coherency, misaligned-access fixes (kernel and
app_server), software update of PTE access flags, PTE update race barrier.
Left out for now: EFI loader memory-map changes (our loader boots fine),
PCI/xHCI MSI rework, UR-DP1000-only changes, the PLIC IRQ limit (we reserve
1024 vectors).

## USB

### VIA VL805 xHCI (on PCIe) — confirmed
* **Seen:** transfers stall; keyboards stop after hot-plug.
* **Why:** the VL805 does not cope with Haiku's transfer ring layout and
  misses some event interrupts.
* **Fix:** a Linux-style inline transfer ring for the VL805 and event
  matching fixes; ISP on data-stage IN TRBs.
  `src/add-ons/kernel/busses/usb/xhci.cpp` (`fVL805`, `_LinkDescriptorForPipeVL805`,
  `_VL805InitRing`, `_VL805HandleEvent`).

## SD / SDIO (Synopsys DesignWare `dw_mmc`)

### No 50 MHz SDIO without sample-phase tuning — confirmed
* **Seen:** BCM43456 firmware upload fails: long CMD53 block reads return
  I/O errors ("firmware verification failed"), small reads work.
* **Fix:** stay at 25 MHz until tuning exists.
  `src/add-ons/kernel/bus_managers/mmc/sdio.cpp`, `SdioCard::_SetupBus()`.
  Also: some dw_mmc error paths returned `B_IO_ERROR` silently; they log now
  (`busses/mmc/dw_mmc/DwMmc.cpp`).

## Wi-Fi (OpenBSD `bwfm` on Haiku's compatibility layers)

### Missing `wpa_supplicant` in small images — confirmed
Without the `wpa_supplicant` package there is no password dialog and WPA
networks cannot be joined. The `minimum` profile does not include it
(`build/jam/DefaultBuildProfiles`).

### Control replies time out: task-queue deadlock — confirmed
* **Seen:** scans and the WPA 4-way handshake work, but nearly every firmware
  command logs "timeout waiting for txctl response"; key install fails and
  the AP drops the station after ~10 s.
* **Why:** net80211 sends firmware commands from the shared task queue
  (`systq`) and sleeps there for the reply; the SDIO task that reads the
  reply was also queued on `systq`, so it ran only after the wait gave up.
* **Fix:** run the SDIO bus task on its own thread, woken by interrupts and
  sends, and serviced every 10 ms (Linux brcmfmac does the same watchdog).
  Credit: the idea comes from air/OS's `broadcomfmac` (MIT).
  `dev/sdmmc/if_bwfm_sdio.c`, `bwfm_sdio_poller()`.

### SDIO host interrupt disabled by the kernel under load — confirmed
* **Seen:** during a large transfer the link stays "up" but traffic nearly
  stops (pings 260-940 ms, SSH stalls); serial shows
  `Disabling unhandled io interrupt 74` (74 = sdio0, the Wi-Fi). Only the
  bus thread's 10 ms poll keeps the driver alive.
* **Why:** Haiku disables a non-shared vector when >99% of 10000
  interrupts go unclaimed. Our dw_mmc handler masked events in INTMASK and
  left RINTSTS for the waiting thread. On the JH7110 the line stayed up
  while a masked raw bit was set (logged: `RINTSTS 0x8` data-over, not in
  `INTMASK 0x1be84`, interrupts back to back), so it fired unclaimed.
* **Fix:** as Linux `dw_mci_interrupt()`: the handler copies the event
  bits into a software status and clears them in hardware; the driver
  reads `RINTSTS | copy` and acks both. 64 MB copied with no loss after.
  `src/add-ons/kernel/busses/mmc/dw_mmc/DwMmc.cpp` (`_Status()`, `_Ack()`).
  Unclaimed interrupts are now logged with the controller state.

### OpenBSD `bwfm_proto_bcdc_rxctl()` use-after-free — found by reading
On a reply whose length differs from the request, OpenBSD frees the pending
request but leaves it on `sc_bcdc_rxctlq`; the waiter times out and the
entry is used after free. We accept and truncate like Linux
(`brcmf_proto_bcdc_cmplt()`). `dev/ic/bwfm.c`. (Not triggered on our board
so far; worth fixing upstream.)

### Firmware roaming off
net80211 selects the BSS and runs the handshake; firmware roaming can change
the peer underneath it. We set `roam_off 1` (as air/OS does).

## Ethernet (Synopsys DesignWare EQoS `dwmac`, JH7110 gmac0)

### Link never reported up; unused gmac1 left powered; no DMA recovery — pending
* **Seen:** with `dwmac` in rv15-rv18, `/dev/net/dwmac/0: link down` once
  and never a link change; gmac1 attached as far as "DMA software reset
  stuck" and "no PHY answers on MDIO" and failed. First-boot panics in
  rv16/rv18 (both before the interface was opened) got dwmac dropped from
  rv19 on; never proven to be dwmac, and the stale-TLB and X512 MMU fixes
  (PTE A/D update, PTE race barrier) since then match those panics better.
* **Why:** (1) Haiku's ethernet module registers `ETHER_SET_LINK_STATE_SEM`
  and then only calls `ETHER_GET_LINK_STATE` when that semaphore is
  released, so a driver that reads the PHY only in `GET_LINK_STATE` never
  sees the link come up. (2) The Orange Pi RV has no PHY on gmac1 (mainline
  DT disables it; the vendor U-Boot DT enables it); a failed attach left its
  clocks open and its reset released. (3) A fatal bus error or stuck ring
  needed close/reopen; with the link down a full TX ring blocked the stack.
* **Fix:** a per-device watchdog thread (1 s): PHY poll + link semaphore,
  stall checks (DMA_DEBUG_STATUS0 RX/TX "stopped", TX OWN not cleared for
  3 s with link, fatal bus error) -> stop, DMA software reset, fresh rings;
  RX "suspended" re-arms the tail; one stats line per minute. Attach
  failure and uninit stop the DMA, assert the resets and gate the clocks the
  driver opened before the DMA memory is freed; a controller firmware left
  out of reset is held in reset before any clock is opened. TX returns
  `ENETDOWN` instead of blocking when the ring is full without link. X512's
  MIT `visionfive2` dwmac (2023) was reviewed and not used: it is a
  skeleton (`Start()` returns `B_ERROR`, no PHY setup, no cache
  maintenance, `SendData` unimplemented, RX uses the TX ring).
* **File:** `src/add-ons/kernel/drivers/network/ether/dwmac/` (README.md has
  the expected serial lines and test steps).

## Images, packages and services

### OpenSSH needs a `sshd` user; first-boot keys may not appear — confirmed
* The nightly/release profiles create the `party` group naming `sshd` but
  never the user, so sshd exits with "Privilege separation user sshd does
  not exist". Add it with `AddUserToHaikuImage` (`build/jam/DefaultBuildProfiles`).
* OpenSSH's post-install key script did not run on one first boot; our
  start script (`data/beacon/beacon-sshd`) now runs `ssh-keygen -A` itself.

### gcc in the nightly image was never installed — confirmed
The nightly image only copies gcc to the Installer's optional folder
(`_packages_`). To build on the board, add `binutils gcc make` and
`gmp mpfr mpc` (the image builder requires dependencies listed) as system
packages, and put `haiku_devel` in `system packages` instead of
`_packages_` (`build/jam/OptionalPackages`; adding it twice fails with
"would need to uninstall package haiku_devel"). `haiku_devel` names
`haiku` as its base package, so it only activates in the system folder.

### mmc_disk serial trace slows large writes — confirmed
Upstream builds `mmc_disk` with `TRACE_MMC_DISK` on: two synchronous
115200-baud lines per block request. Turned off; the empty `TRACE` must
be a statement (`do { } while (0)`) or an `if/else` breaks.

## Media kit

### `media_server` hang at boot: missing `libgame.so` — confirmed
* **Seen:** boot stuck at the splash (all icons lit); launch_daemon spinning;
  `QueryPort: write_port failed ... Bad port ID`.
* **Why:** `media_addon_server` needs `libgame.so`; the minimal image did not
  have it, so the add-on server never came up and media_server waited.
* **Fix:** add `libgame.so` (and `libmedia.so`) to the image.
  `build/jam/images/definitions/minimum`.

### `au_reader` sign-compare — confirmed
`au_reader.cpp` fails with `-Werror=sign-compare` on riscv64; cast fix.

### A hardware decoder add-on must not claim a format it may refuse; riscv64 had no MP4 reader (2026-12-04) — pending (compile-tested, not yet on a board)
* **Seen (reading the code):** the Media Kit gives a format to the first
  decoder that lists it — add-on directories in `find_paths` order, inside a
  directory the registration order, which on packagefs is package insertion
  order, not alphabetical (`AddOnManager::_FindDecoder()`, packagefs
  `Directory::AddChild()`). There is no priority field, and
  `MediaExtractor::CreateDecoder()` does not try another decoder when
  `Setup()` fails. Also: every `BMediaTrack` creates its decoder when a file
  is opened, so `Setup()` runs for duration probes too. And Beacon's riscv64
  images have no ffmpeg add-on, which is Haiku's only MP4/MKV reader, so
  MediaPlayer could not open `.mp4` files at all there.
* **Fix:** `src/add-ons/media/plugins/wave511_h264`: (1) list H.264 only
  when `/dev/video/wave511/*` answers ioctl v6/v7 and the firmware runs;
  (2) open the device lazily in the first `Decode()` (the driver allows one
  descriptor); (3) when the hardware cannot take a stream, load the ffmpeg
  add-on's decoder in-process, replay the chunks since the last key frame,
  drop pictures already shown; (4) a small MP4 reader that steps aside when
  the ffmpeg add-on is installed; (5) MediaPlayer ends at `B_RGB32` without
  an overlay (BViews cannot draw Y'CbCr bitmaps, and Be's `B_YCbCr420` is a
  packed format, not I420), so the driver copies into the add-on's aligned
  I420 planes (`GET_FRAME_PLANES`) and a threaded BT.709/601 conversion
  writes the caller's bitmap. Other projects with a hardware decoder add-on
  (air/OS nvdec, sunxi_cedar) can reuse (2) and (3).
* **Board, first run (2026-12-04, confirmed cause by reading the code):** the
  reader worked but MediaPlayer said "no decoder installed".
  `FormatManager::MakeFormatFor()` gives a NEW encoding on every call (it
  does not look for the same description), and the AddOnManager unloads an
  add-on after registering it, so static caches are lost. The reader, in
  the reloaded add-on, called `MakeFormatFor()` again and got an encoding
  the registered decoder did not match. Fix: look the description up with
  `BMediaFormats::GetFormatFor()` first and only make it when absent (the
  ffmpeg add-on avoids this by using `GetFormatFor()` in its reader). Same
  trap for anyone whose reader and decoder share an add-on, or who calls
  another add-on's `GetSupportedFormats()` (the fallback no longer does).
  Still open: two add-ons that both `MakeFormatFor()` one description get
  two encodings and `GetFormatFor()` returns either one.
* **Files:** `src/add-ons/media/plugins/wave511_h264/*`,
  `src/add-ons/media/plugins/Jamfile`; docs/beacon/WAVE511-DECODE.md
  "Media Kit add-on".

### Wave511 streams fail with B_NO_MEMORY after a day of use: one ~94 MiB contiguous area (2026-12-04) — pending (compile-tested)
* **Seen:** after many Netfarer/YouTube sessions (some processes killed with
  a stream open) every stream failed: `stream: sequence failed: Out of
  memory (reason 0x0)`; the one-shot test on a 320x180 clip failed at stage
  7 (frame allocation, task buffer 24310160 bytes). Earlier the same day
  the same tests passed.
* **Why:** the decoder put the task buffer (~23 MiB at every picture size)
  and every frame buffer in ONE `B_32_BIT_CONTIGUOUS` area: ~94 MiB at
  1080p, ~55 MiB at 720p, 24 MiB even for 320x180. Haiku cannot move pages,
  so after long use one free run that long below 4 GiB may not exist.
  Reading the stream paths found no leak (teardown in the `free` hook also
  covers killed teams); the one-shot `WAVE511_DECODE_TEST` did leak: after
  a firmware timeout it kept its areas (the VPU may still write them) but
  released the decoder, so every further timeout leaked another set.
* **Fix:** task buffer and each frame buffer are separate areas (largest run
  = task buffer); the test keeps the decoder busy until reboot after such a
  timeout; DMA bytes/areas held by the driver are counted and logged at
  open, sequence, close and on every failed allocation, so the next boot
  shows leak vs fragmentation. The media add-on also asks for fewer frames
  (queue 2) and a 1 MiB ring.
* **Files:** `src/add-ons/kernel/drivers/video/wave511_jh7110/decode.cpp`
  (`dma_create()`, `dma_delete()`, `stream_free_frames()`,
  `stream_seq_result()`, `stream_teardown()`, end of the decode test).
* **Note (2026-12-04 evening):** this fix is commit b1bb056530, but the
  working tree's `decode.cpp` had been put back to the v0.5.2 tag copy
  (about 14:14, during the release build) and stayed so; images built from
  the tree after that (incl. test-shutdown-2026-12-04) did NOT have it (no
  "driver DMA" lines in the syslog). Re-applied in the tree with the entry
  below.

### Wave511: after a client is killed, every later stream fails with B_NO_MEMORY — not a leak, contiguous memory (2026-12-04) — pending (compile-tested)
* **Seen:** Orange Pi RV, image test-shutdown-2026-12-04. Netfarer played a
  720p H.264 clip on the Wave511; that Netfarer was killed with `kill -9`
  with the stream open; the next Netfarer fell back to software:
  `stream: instance open ...` then
  `vm_page_allocate_page_run(): Failed to allocate run of length 14450
  (0 785920) in second iteration` and `stream: sequence failed: Out of
  memory (reason 0x0)`. Every later stream failed until a power cycle.
* **Why (from the board, read-only):** the killed stream was torn down
  properly: the `free` hook runs when the dead team's descriptor goes
  (`wave511_free()` -> `stream_teardown()`: abort in flight,
  `DESTROY_INSTANCE`, delete areas); no "keeping DMA areas" error, so the
  busy-until-reboot path did not fire; the next `STREAM_OPEN` (one
  descriptor only) and `CREATE_INSTANCE` worked; and `listarea 1` later
  shows no `wave511 stream` area at all. What failed is the next INIT_SEQ
  allocation: 14450 pages = 56 MiB physically contiguous below 4 GiB (task
  buffer + 11 frames in one area), and the kernel could not find such a
  run even after stealing cached pages. The 8 GiB board has only 3 GiB
  below 4 GiB; while the browser ran, the kernel added wired 8 MiB slab
  areas (five between the two streams in the log) and the browser's pages
  filled the run the first stream had freed, so no run that long came back
  until reboot. Linux's wave5 avoids this with CMA (a reserved region from
  which contiguous runs can always be had).
* **Fix:** (1) separate areas for task buffer and each frame (b1bb056530,
  re-applied): largest run ~23 MiB instead of 56-94 MiB. (2) A stream's
  areas are parked when it closes, after the instance is destroyed, and
  the next stream takes them (smallest parked area that fits, up to 160
  MiB parked): once one stream got its memory, play / kill / play reuses
  the same pages and does not need a new contiguous run. If a needed size
  is not parked and cannot be allocated, the parked areas are freed and it
  is retried once. Areas a wedged instance may still own are never parked.
  The parked areas are freed when the driver unloads. Syslog lines now say
  how much the driver holds and how much of it is parked.
* **Cost:** after the first hardware stream the driver keeps up to 160 MiB
  (55 MiB at 720p) pinned below 4 GiB until reboot or driver unload.
* **Files:** `src/add-ons/kernel/drivers/video/wave511_jh7110/decode.cpp`
  (`dma_get()`, `dma_put()`, `dma_cache_flush()`, `stream_free_frames()`,
  `stream_teardown()`, `stream_open()`, `stream_seq_result()`,
  `wave511_stream_shutdown()`), `decode.h`, `kernel_interface.cpp`
  (`wave511_uninit_driver()`).
* **Reusable:** any Haiku-family driver that needs large contiguous DMA
  buffers per session (camera, video, display overlay): keep them across
  sessions instead of asking the VM for a long run every time.

## Translators

### JPEGTranslator crashes on riscv64 — open
`JPEGTranslator::Decompress` segfaults (Tracker dies when the desktop
background is a JPEG). We ship BMP wallpapers until it is fixed.

## Audio

* JH7110 PWM-DAC (3.5 mm) and I2S TX0 → HDMI audio, one device with an
  on-the-fly Output selector: see
  `src/add-ons/kernel/drivers/audio/pwmdac_jh7110/README.md` and
  `HDMI_AUDIO_PLAN.md`. Known: timer feeder sometimes runs up to 30 ms late
  (audible pops); DMA is the planned fix.

### JH7110 HDMI audio played at half speed (I2S TX0 at 32 fs) (2026-12-04) — confirmed (Orange Pi RV, 0.6: measured 48223-48317 Hz on HDMI, sounds right by ear)
* **Seen:** Netfarer/YouTube over HDMI "slow, low pitched, crackly, breaks"; the jack on the same stream sounds right. Syslog: `stats (hdmi)` ~24169 Hz measured (= 48339.8 / 2) in every window, also on rv37 (2026-11-20, before the CPU boost; the "normal pitch" check then was by ear). Jack: 48339 Hz.
* **Why:** the HDMI sink clocked the DesignWare I2S TX0 at 32 fs (bclk = mclk / 8, lrck_mst = bclk_mst / 32, 16 bit clocks per channel). The FIFO then drains at half the LRCK: frames per window = TXFE refills x 4 and some ticks find the FIFO above threshold, so the FIFO was full and the feeder was not the limit. Linux (StarFive's upstream `dwc-i2s.c`, `jh7110_i2stx0_clk_cfg()`) and the chip's reset values use 64 fs: bclk = mclk / 4, lrck_mst = bclk_mst_inv / 64, CCR 0x00. Not the CPU boost: audio_root hangs off PLL2 and the boot clock dump is identical with and without it.
* **Fix:** 64 fs / bclk_mst_inv / CCR 0x00 by default (`I2sHdmi.cpp`, `Engine.cpp`); old setup via `i2s_bclk_fs 32`; the driver prints an ERROR when a sink drains at the wrong rate with few underruns.
* **Reusable:** on the JH7110 (and likely other DW I2S slaves fed by a CRG LRCK) use 64 fs for S16, not data width x 2.

### Kernel dprintf() stalls a CPU ~87 us per character (serial debug on) (2026-12-04) — confirmed from logs
* **Seen:** audio feeder `max late` ~29 ms in windows where the 330-character stats line was printed; 8-22 ms stalls from other drivers' lines (jack too).
* **Why:** `debug_output()` writes to the polled 8250 UART (115200 baud) with interrupts off under `sSpinlock`; other CPUs that dprintf meanwhile spin with interrupts off. A timer-fed 16-frame FIFO (0.35 ms) underruns.
* **Fix (audio driver):** stats only for the first window after start/switch, on a wrong rate, on new underruns (max once a minute), at stop (`stats_s <n>` for the old behaviour). Kernel-wide (open): asynchronous serial output, or boot without serial debug output on user images; DMA for audio.

## Web browser

### HaikuWebKit 1.10.0 + WebPositive on riscv64 — confirmed
WebPositive runs on the Orange Pi RV (C_LOOP JavaScript, no JIT/Wasm/WebGL).
Full write-up, patch and package definitions: [WEBKIT.md](WEBKIT.md). Key
points for other ports: Haiku riscv64 `MachineContext.h` mapping (`vregs
x[n-1]` = xn, then `pc`); `PlatformEnable.h` forces WebAssembly on riscv64
even with C_LOOP; plain `-I/system/...` paths are not sysroot-relative when
cross-compiling; GL/EGL must be optional without Mesa. Haiku's riscv64
build-packages snapshot is too old for WebKit's dependencies; the image
builder needs a locally generated HaikuPorts index (`RepositoryRules`) and
rejects packages whose vendor is not "Haiku Project" in that index.

### Netfarer (Firefox 160) JIT: misaligned loads trap to firmware on the U74 (2026-12-04) — confirmed on the board (Orange Pi RV)
* **Seen:** some JS operations cost ~500 ns each instead of a few ns: comparing a string to a constant (`s === "example"`), `obj[key]` with a non-atom key, `DataView` reads at odd offsets.
* **Why:** SpiderMonkey's riscv64 backend reports `SupportsUnalignedAccesses() == true` and `SupportsFastUnalignedFPAccesses() == true`, so its `load/store*Unaligned` helpers are plain `lw/ld/sw/sd`, Ion's DataView path loads directly, and the inline string-vs-constant compare reads 8/4 bytes at character offsets. The SiFive U74 has no misaligned access in hardware; each one traps to OpenSBI, which emulates it (~500-700 ns). Clang's C/C++ code is safe: `riscv64-unknown-haiku` does not enable `+unaligned-scalar-mem`, so `memcpy`-style reads become byte loads.
* **Fix:** the `*Unaligned` helpers use byte loads/stores (`loadBytewiseAny`/`storeBytewiseAny`), `SupportsFastUnalignedFPAccesses()` returns false, Ion's DataView fast path only covers 1-byte types on riscv64, and `branchIfNotStringCharsEquals` compares one character at a time on riscv64. Board, 1 GHz, ns per op: string compare 560 -> 50, `obj[nonAtomKey]` 840 -> 170, misaligned `getFloat64` 780 -> 40. Patch `beacon-ion-0003-riscv64-unaligned-helpers-bytewise.patch` (on top of 0001, which did the same for Baseline Interpreter operand reads and irregexp). The integer DataView part (`CodeGenerator.cpp`) is built but not yet measured on the board.
* **Reusable:** any SpiderMonkey/V8-style JIT on cores without hardware misaligned access (U74, U54, many embedded RISC-V parts). A quick check from userland: time a loop of `lw` at an odd address (~500 ns means firmware emulation).

### Netfarer (Firefox 160) JIT: quadratic branch chains in the riscv64 assembler made YouTube take 4 minutes (2026-12-04) — confirmed on the board (Orange Pi RV, 1.5 GHz)
* **Seen:** the YouTube watch page took 234-254 s to finish loading; one content-process main thread sat at 100% CPU the whole time while the JS helper threads were idle.
* **Why:** a thread sampler built on the debug nub (stop thread, read registers and stack, continue; no kernel profiler) put 97% of samples in `Assembler::jumpChainGetNextLink`, called from the Baseline compiler for the shared `postBarrierSlot_` label. Uses of an unbound label form a chain through the branch instructions. When the newest use is out of short range (jal ±1 MB, conditional branch ±4 KB), `branchOffset()` walks the whole chain and appends the new branch at the tail without moving the head, so every later use of that label walks the chain again: O(n^2). On ARM64 the same logic rarely triggers (128 MB range).
* **Fix:** `MacroAssemblerRiscv64::UseShortBranch` picks the long form (auipc+jalr) when the label is unbound and its newest use is out of short range; the long branch reaches the head and is inserted at the front (O(1)). Board: YouTube load-stop 252 s -> 44.5-46.7 s; a 110 000-element array literal test 29.7 s -> 2.1 s with identical results. Patch `beacon-ion-0004-riscv64-label-chain-no-quadratic.patch`.
* **Reusable:** any port with short branch ranges that uses the vixl-style linked label chains (riscv64, loong64-like backends). Symptom: one thread pegged inside the JIT compiler on big scripts.

### Haiku libroot `memcpy` falls back to a byte loop when source and destination alignments differ (2026-12-04) — slowness measured on the board; OS fix pending (built, host + qemu tested)
* **Seen:** the generic riscv64 `memcpy` (`src/system/libroot/posix/string/arch/generic/generic_memcpy.c`) copies 220-230 MB/s whenever `src` and `dst` have different alignment mod 8 (6-7x slower than its aligned case); it was the top function on Netfarer's parent main thread (6%). The same pattern was in musl `memmove.c` (byte loop unless the alignments match), the generic `memcmp.c` (byte loop unless both are 8-aligned) and `strcmp.c` (byte loop unless both are 4-aligned). The kernel used the same `generic_memcpy.c`, so `user_memcpy()`/`user_memset()` (setjmp + `memcpy`, `arch/generic/user_memory.h`) and every kernel copy had it too, and so did the EFI boot loader and `runtime_loader`.
* **Why:** the SiFive U74 (JH7110) has no misaligned access in hardware; a misaligned `ld`/`sd` traps to OpenSBI (~500-700 ns), so portable code that cannot assume misaligned access falls back to bytes.
* **Fix (in the OS, replaces the Netfarer `mmapfix_fastmem` preload):** new riscv64 cores in `src/system/libroot/posix/string/arch/riscv64/beacon_string_riscv64.h` (plain C, RV64GC, MIT): align the destination, then 8x-unrolled aligned 8-byte copies; when the source alignment differs, aligned source loads are shifted and merged (`(prev >> 8k) | (next << (64-8k))`), never a misaligned access. `memmove` copies backward with the same scheme when needed; `memcpy` is `memmove` (one compare up front), so programs that relied on the old forward-copying `memcpy` with overlapping buffers keep working. `memset` uses aligned unrolled 8-byte stores; `memcmp` compares words (shifted for mismatched alignment); `strcmp` compares words for any alignment pair, loading the next word only after the bytes already held were checked for the NUL, so no load ever crosses into a page the string does not reach. Wired into libroot (`riscv64_*.c` in that directory; generic `memcmp.c`/`strcmp.c` and musl `memmove.c` left out for riscv64), the kernel (`src/system/kernel/lib/arch/riscv64/Jamfile`, `src/system/kernel/lib/Jamfile`), `runtime_loader` and the EFI boot loader (`src/system/boot/Jamfile`). libroot's exported symbols and versions are unchanged. musl `strlen`/`memchr`/`strchr`/`strcpy` already use aligned-only word reads (or bytes) and were left as they are. Design notes and board commands: [fastmem-riscv64.md](fastmem-riscv64.md).
* **Tests:** `src/tests/system/libroot/posix/string/riscv64_fastmem_test.c` (every src/dst alignment 0-15, sizes 0-1024 plus large, guard bytes, overlaps in both directions, data ending before a `PROT_NONE` page) passes on x86_64 (gcc -O0/-O2/-O3, clang + UBSan) and under qemu-riscv64 (gcc 13 and clang 19 riscv64 code). Board speed: pending (the Netfarer preload of the same idea was 4-7x faster in the mismatched cases).
* **Build note:** jam does not re-merge a `MergeObject` when a source is only removed from its list; delete the stale merged objects once (`posix_string.o`, `posix_musl.o`, `posix_musl_string.o`, `kernel_lib_posix.o`, `kernel_lib_posix_arch_riscv64.o`, `boot_libroot_*.o`, `libruntime_loader*.a`) or the link fails with duplicate `memmove`/`memcmp`/`strcmp`.
* **Reusable:** any OS or libc on cores without fast misaligned access (U74, U54, many embedded RISC-V and older ARM parts). The header has no Haiku dependencies.

### Netfarer: uBlock Origin holds every request for ~18 s on the first launch of a profile (2026-12-04) — confirmed on the board
* **Seen:** right after a fresh profile starts, one request stalls for 17-19 s (the HTTP log shows `nsHttpChannel::Suspend called from script: WebRequest.sys.mjs`).
* **Why:** uBO's blocking `webRequest` listener cannot answer while its extension process compiles the 8 bundled filter lists (~18 s at 1-1.5 GHz). The uBO setting `suspendUntilListsAreLoaded=false` does not help. From the second launch on, uBO loads its "selfie" cache and the stall is gone (warm per-request overhead is small).
* **Note:** this is not what makes YouTube slow. A warm YouTube load spends ~3.5 min in the content process with no network traffic (investigation ongoing).

## Clock wrong after every boot (no battery-backed RTC)

*Confirmed (Orange Pi RV, 2026-11-25).* Boards without a battery-backed clock
start at a wrong date, and HTTPS then fails ("SSL peer certificate ... not
OK"). Haiku's boot-time NTP job (`data/launch/user`, `update-time`) only runs
if `~/config/settings/networktime settings` exists with "synchronize at boot",
and a fresh install has no such file, so it never ran. The default time zone
was GMT.

Fix: the job now always runs `Time --boot-update`, which skips only if the user
has turned "synchronize at boot" off, and retries for about two minutes while
Wi-Fi and DNS come up (`src/preferences/time/Time.cpp`). The default time zone
is America/New_York when none is saved (`src/kits/locale/LocaleRosterData.cpp`,
`src/servers/launch/InitRealTimeClockJob.cpp`). The earlier Time crash in
`nsdispatch` did not reproduce from the command line once the clock was close.

## Kernel panic "Failed to acquire spinlock" (fault in the trap entry code)

*Pending (rv61, 2026-11-25).* The SiFive U74 does not set a page's
accessed/dirty bits in hardware: the first access to a page with them clear
faults. Kernel mappings were made with the bits clear, so the first write to a
new kernel stack page could fault inside `SVec`/`SVecU` while they push the
trap frame. The nested trap overwrites `sepc`/`scause`/`stval`/`sstatus` of the
trap being entered, the original trap is lost, and the kernel then treats a
kernel fault as a user fault (deadlock in `send_signal_to_thread`).
Fix taken from **RenkuOS** (PR #523 by atomozero, MIT): kernel mappings get the
accessed/dirty bits up front (`RISCV64VMTranslationMap::Map()`), and a fault in
the trap entry code now panics with a clear message (`arch_int.cpp`). Beacon
also drops stale TLB entries for the incoming thread's kernel stack at every
context switch (`arch_thread.cpp`).

## Boot screens noisy, desktop white at first (JH7110 display not cache coherent)

*Pending (rv61).* The JH7110 display controller reads DDR behind the L2 cache,
so pixels written through the cached memory port show up late or as noise.
The same DDR is mapped uncached at 0x4_4000_0000 (JH7110 TRM table 2-4). Fix
taken from **RenkuOS** (PR #490 by atomozero, MIT): the EFI loader hands the
kernel the frame buffer through that alias (`gFrameBufferAliasOffset`,
`arch_dtb.cpp`, `video.cpp`). Beacon's periodic ccache flusher is skipped when
the frame buffer is uncached (`arch_platform.cpp`), and the display-replay code
programs the controller with the real DDR address (`arch_start.cpp`).

## Wi-Fi (BCM43456 via bwfm) drops after idling and never reconnects

*Pending (rv61).* With fast power saving, the link dropped after the board sat
idle, and the driver logged no LINK/DEAUTH event; idle pings were 200 ms to
1 s. Fix (`broadcomfullmac/dev/ic/bwfm.c`, `dev/sdmmc/if_bwfm_sdio.c`): power
saving off (CAM), plus a link watchdog that rescans and rejoins when net80211
is in RUN but nothing has been received for 3 minutes.

## Restart hangs ("pmic_ops: cannot read pmic power register")

*Pending (fix in arch_jh7110_restart.cpp, first image test-restart-2026-12-04,
not yet on a board).* A software restart or power-off on JH7110 boards stops
everything, then the board firmware fails to reset the board through the PMIC
and the board hangs until power-cycled. **It has never worked on Beacon:**
VisionFive 2 Lite and Orange Pi RV 2026-11-26 (unified-01), and the only
software restart on 2026-12-04 (test-shutdown, Orange Pi RV, serial log
`serial-logs/wifi-panic-2026-12-04_v1/serial-161712.log` line 21222:
`shutdown: file systems synced, restarting`, then OpenSBI
`pmic_ops: cannot read pmic power register`, hang). Every other "U-Boot SPL"
in that log is the user pulling the power, not a restart (corrected
2026-12-04; an earlier version of this entry counted them as good restarts).
Restart works under Linux on the same boards and firmware.

* **What the firmware does** (Orange Pi / StarFive SPI firmware: OpenSBI v1.2,
  StarFive `platform/generic/starfive/jh7110.c` + `lib/utils/i2c/dw_i2c.c`,
  read as reference): SRST -> `pm_system_reset()` -> turn on the I2C5 APB
  clock only if the whole clock register reads 0 (SYSCRG 0x228 + 4 * 5) ->
  power off all device power domains (PMU 0x17030000, waits for mode 0x3) ->
  read AXP15060 (I2C5, 0x36) register 0x32 -> write it back with bit 7 (+ bit
  6 for restart). Its DesignWare driver only writes IC_ENABLE 0, IC_TAR,
  IC_ENABLE 1 (no wait), then polls TFE and RFNE for 20 ms each. It never
  programs IC_CON (addressing mode, speed, master), the SCL counts or the SDA
  hold, never aborts or clears a failed transfer and never touches the I2C5
  reset: it relies on whoever used I2C5 last having programmed it. Any
  failure -> the message above and `sbi_hart_hang()`, no fallback.
* **Why it fails after Beacon and not after Linux (likely root cause):**
  U-Boot's ExitBootServices removes its I2C5 device and asserts the I2C5
  reset (SYSCRG 0x300 bit 17 = reset 81); the loader's display replay then
  releases it again. Every boot logs it:
  `BEACON-DISP: syscrg +0x300: 0xffe7efcc -> 0xffe5efcc`. So under Beacon
  I2C5 comes out of that reset with **all registers at their hardware reset
  defaults**, and nothing in Beacon ever programs it again (no Beacon kernel
  driver touches I2C5; the loader's own PMIC access happens before the reset
  and is wiped by it). At SRST OpenSBI therefore talks with the reset-default
  IC_CON / SCL counts, which on a DesignWare block are synthesis choices (the
  default IC_CON can select 10-bit addressing and fast/high speed), and the
  AXP15060 does not answer. Under Linux, i2c-designware programs IC_CON
  (7-bit master, standard/fast), the SCL counts and SDA hold at probe and
  they stay programmed, so OpenSBI's minimal driver works. Not yet proven on
  the board: the new kernel logs the register values it finds at boot
  (`jh7110 restart: boot: IC_CON ...`), so the first boot of the test image
  shows them without any restart. Ruled out: the CPU boost / loader I2C5
  state (wiped by the reset), the I2C5 clock gate (stays on; U-Boot's "clk
  u5_dw_i2c_clk_* already disabled" is only its reference count), Beacon's
  shutdown order (restart never worked, before or after it changed), pins
  (no Beacon driver writes GPIO19/20 or their pad/mux words).
* **Fix:** `src/system/kernel/arch/riscv64/arch_jh7110_restart.cpp` (MIT, own
  code), called from `arch_cpu_shutdown()` just before SRST on JH7110 boards
  (detected by the loader's `arch_args.cpuFrequency`, and IC_COMP_TYPE must
  read the DesignWare signature 0x44570140). It logs the I2C5 / clock /
  reset / PMU / GPIO19-20 state (`jh7110 restart: before restart: ...`),
  forces the clock on and the reset released, aborts any transfer, disables
  the controller and waits for IC_ENABLE_STATUS, clears all interrupts,
  **programs IC_CON = 7-bit master, standard speed, restart enable, slave
  disable** and target 0x36, standard-mode SCL counts 0x200/0x200 (~50-100 kHz),
  then does the same PMIC write as OpenSBI (read 0x32, write back | 0x80,
  | 0x40 for restart; STOP on the last command, which this
  IC_EMPTYFIFO_HOLD_MASTER_EN block needs), up to 3 attempts, and waits 1 s
  for the power to go. If anything fails it logs why (TX_ABRT_SOURCE,
  IC_STATUS) and leaves I2C5 disabled, idle and programmed (as Linux leaves
  it), then calls SRST as before, so OpenSBI's own attempt also gets a
  usable controller. Also works for power-off and from KDL `reboot`.
* **Test:** first boot: note the `jh7110 restart: boot:` lines (reset-default
  IC_CON etc.). Then restarts and power-offs (Deskbar, `shutdown -r`,
  `shutdown`). Serial must show `jh7110 restart: AXP15060 reg 0x32 = ...,
  writing ...` followed directly by U-Boot SPL (restart) or the board going
  dark (power-off), and no `pmic_ops` line.
* **Reusable:** OpenSBI v1.2's JH7110 PMIC reset needs I2C5 programmed by
  someone else; if your OS boots via U-Boot EFI (which resets I2C5 at
  ExitBootServices) and has no I2C driver for I2C5, program it (or do the
  PMIC write yourself) before SRST.

## HaikuPorts riscv64 fontconfig can't load

*Confirmed (2026-11-25).* `fontconfig-2.18.2-2` (riscv64) links
`libxml2.so.2`, but the riscv64 repository only has libxml2 2.15.3
(`libxml2.so.16`), so anything using fontconfig fails to load ("Missing
library") and `pkgman install fontconfig` can hang. Beacon rebuilds fontconfig
with expat, its default XML parser.

## Qt 5.15.19 on Haiku riscv64

*Confirmed (Orange Pi RV, 2026-11-25).* A Qt Widgets window and a
QNetworkAccessManager HTTPS request work. Cross-build notes, patch and
configure scripts: [QT5.md](QT5.md).

## "network_available" jobs never ran (time sync, time zone prompt)

*Confirmed fixed on the Orange Pi RV (rv63, 2026-11-25): update-time ran by
itself and set the clock.* On rv62, `launch_roster info update-time` showed the job
never launched. The launch daemon's NetworkWatcher only re-evaluates on
network-monitor messages; the Wi-Fi link came up while DHCP was still
running (`IFF_CONFIGURING`), and no later message made the network count as
available. Also, a listener registered after the network was up was never
told. Fix (`src/servers/launch/NetworkWatcher.cpp`): re-check every 5 s and
notify late listeners at once.

## NSPR 4.39 on Haiku riscv64

*Built (2026-11-25), not yet run.* HaikuPorts' NSPR patches have no riscv64
case: add riscv64 to the two Haiku headers and restrict the x86 atomics
assembly in `configure.in` to x86 (riscv64 uses the C atomics). Patch:
`beacon-nspr-4.39-riscv64.patch` (in docs/beacon/qt5). NSS cross-builds with a host `nsinstall` and `CROSS_COMPILE=1`
(no shlibsign/FIPS .chk files, as distros do).

## SSH dead after first boot: zero-filled host keys

*Confirmed cause (rv62) and fix (rv63, 2026-11-25): keys valid, SSH works
after a fresh flash.* `sshd` refused to
start ("unable to load host key: error in libcrypto"). All six key files had
their right sizes but held only zero bytes, dated 1970. They were made on the
first boot, before the clock was set; power was then cut (restart hangs on
this board, see the PMIC entry) before their data reached the disk, while BFS
had already journaled the sizes. `ssh-keygen -A` only makes missing keys, so
SSH stayed broken. Fix (`data/beacon/beacon-sshd`): test every host key with
`ssh-keygen -y`, move unreadable ones aside as `*.bad`, regenerate, `sync`.
Lesson for other first-boot writers: `sync` after writing anything vital.

## Static over the boot splash (JH7110, uncached frame buffer)

*Confirmed fixed on the Orange Pi RV (rv63, 2026-11-25).* Since we draw the
splash through the uncached DDR alias (0x4_4000_0000), U-Boot's own logo,
drawn through the cached port, left dirty L2 lines over the frame buffer.
Their later eviction wrote old pixels over the splash (static while the boot
icons light up). Fix: flush the frame buffer range (by its cached address,
through the ccache Flush64 register) before drawing the RISC-V screen,
around the splash, and before ExitBootServices
(`src/system/boot/platform/efi/video.cpp`, `arch/riscv64/arch_dtb.cpp`,
`arch/riscv64/arch_start.cpp`).

## OpenGL on Haiku riscv64: Mesa softpipe through libglvnd

*Confirmed on the Orange Pi RV (2026-11-25).* Mesa 25.3.6 (softpipe, no
LLVM) with libglvnd 1.7.0, cross-built: a BGLView window and a Qt
QOpenGLWidget both draw (GL 3.3 compatibility / 2.1). Two traps:

* **Don't render inside `BGLView::Draw()`.** With libglvnd's GL kit,
  `SwapBuffers()` hands the frame to the view as a bitmap and invalidates it;
  `BGLView::Draw()` paints that bitmap. An app that overrides `Draw()` to
  render hides every frame (white window) and re-renders on every swap.
  Render from `AttachedToWindow()`/`FrameResized()`/a timer instead.
* **qthaikuplugins' OSMesa-on-BGLView bridge read `GL_FRONT`** in
  `OSMesaSwapBuffers()` before any swap, so Qt windows were black. Read
  `GL_BACK`. Patch: `docs/beacon/qt5/beacon-qthaikuplugins-osmesa-backbuffer.patch`.

Also: libglvnd's HGL `meson.build` hard-codes a host header path (prefix it
with the sysroot); our headers have only `PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP`.
Patches in `docs/beacon/qt5/`.

## QML (Qt Quick) on Haiku riscv64

*Confirmed (2026-11-25).* qtdeclarative 5.15.19 with the QML JIT disabled
(5.15 has no riscv64 JIT backend; the V4 interpreter runs it). A
QQuickWidget renders through the OpenGL path above.

## Boot time sync hung for half an hour on a lossy Wi-Fi link

*Pending (next image).* `Time --boot-update` sat asleep in one blocking call
(the NTP server-name lookup) while the Wi-Fi link was dropping most packets,
so its retry loop never ran again. Fix (`src/preferences/time/Time.cpp`):
each boot attempt runs in its own thread with a 15 s limit (a hung attempt is
abandoned), retries every 2 s at first, then every 10 s, up to 20 tries.

## Clock re-syncs on every network reconnect

*Confirmed on the Orange Pi RV (rv63, 2026-11-25).* The `update-time` job
(`on network_available`) is relaunched each time the network comes back: the
launch daemon resets the sticky event when the network goes away and
relaunches a finished job when it fires again (launch_roster log: Wi-Fi
disabled and re-enabled, job relaunched in the same second). No extra code
needed beyond the NetworkWatcher re-check above.

## Wi-Fi chip recovery without a reboot (AP6256 / BCM43456 over SDIO)

*Pending (rv65; restart path fixed in rv70, untested).* On the Orange Pi RV the Wi-Fi chip sometimes (a) stops
answering on SDIO altogether: every CMD52/CMD53, even CCCR reads, times out;
or (b) sends a stream of IF events (code 54) with its scans never finishing.
Only a power cycle helped. Recovery now does what a power cycle does:

* `dw_mmc`: new host hook `power_cycle` (mmc_bus_interface): pulse the
  reset GPIO (mmc-pwrseq-simple, GPIO 62), reset the controller, back to
  400 kHz, 1-bit.
* SDIO bus manager: `reset_card` (sdio_bus_interface): power-cycle, enumerate
  again (CMD5, CMD3, CMD7, CCCR, CIS, bus width/clock), restore CCCR
  INT_ENABLE for functions that still have handlers.
* `broadcomfullmac`: count consecutive SDIO timeouts (30 = dead) and IF
  events (200 in 10 s = wedged); a restart thread takes net80211 to INIT,
  resets the card, redoes the chip setup (split out of attach as
  `bwfm_sdio_chip_setup()`), clears `sc_initialized` and calls `bwfm_init()`,
  which reloads the firmware and rejoins. At most once a minute, gives up
  after 5 failures in a row. rv66 test: the wedge seen was a trickle (~18 IF
  events and 3-5 aborted scans a minute), far under the storm threshold, so
  rv67 also restarts after 8 aborted scans (SCAN -> INIT) in a row with the
  interface up. Heavy packet loss without errors is not yet
  detected.

**rv69 test (2026-11-26): the restart itself killed the chip.** After 8
aborted scans the restart ran. The card was power-cycled and enumerated again
("card ready: RCA 0x0001 ..."), and then nothing worked: every txctl timed
out, "could not write MAC address" repeated, and no networks showed until a
cold power-off. The serial log never shows "sdio: card reset and enumerated
again" or any "chip restart ..." result line, so the restart thread never
returned. Three bugs, all fixed in rv70:

1. **Deadlock in `SdioCard::Reset()`.** It took the bus and then
   `fHandlerLock`. The SDIO IRQ thread (`_DispatchInterrupts`) takes
   `fHandlerLock` and then the bus, and it polls INT_PENDING all the time.
   During the long re-enumeration the two threads locked each other out. The
   bus stayed held for good, so every later txctl timed out. Fix: snapshot
   the installed handlers under `fHandlerLock` *before* taking the bus.
2. **Firmware was never downloaded again.** The restart cleared only the
   net80211-level `sc_sc.sc_initialized`. The SDIO-level `sc_initialized`
   stayed set, so `bwfm_sdio_preinit()` returned at once, and the freshly
   powered chip got no firmware or NVRAM. Fix: clear it, plus the cached
   backplane window (`sc_bar0`, otherwise chip setup would skip programming
   the window on a reset chip), the save/restore and clock state, the console
   address and the TX credit window, all before chip setup runs again. On
   the second run preinit skips establishing the interrupt hook and bus
   thread again (they still exist), and goes straight to enabling the card
   interrupt. With the interface down, the firmware is now still reloaded.
3. **Power-off too short for a real restart.** The recovery pulse on
   WL_REG_ON (GPIO 62) is now 1 s low and then 200 ms before CMD5 (was
   50 ms / 10 ms), so the chip's internal supplies drain and its boot ROM is
   up. The boot-time fallback keeps the short pulse. The user saw the
   wedged module survive a ~30 s power-off and recover only after a longer
   one. The RV cannot switch the module's supply: in the Linux DT, vmmc is
   `vcc3v3-pcie`, "always on by hardware", and vqmmc is the shared
   `vcc_3v3`. So WL_REG_ON is the only software reset. The AXP15060 is left
   alone. A serial dongle can also back-feed the board through its UART
   pins during a "power-off".

A warm reset (reset button) after the deadlock left the chip with the old
firmware wedged. A cold power-off cleared it. Whether a clean warm reset
still brings the chip up is part of the rv70 test.

## Boot splash shown twice (JH7110)

*Confirmed on rv68 (one splash).* The loader drew the splash, then ExitBootServices let the
firmware power the display (VOUT) off; arch_start turns it back on, so the
screen went black for ~2 s and the splash came back: it looked like two
splashes. On riscv64 the loader now only prepares the splash images, keeps
the RISC-V screen up while it works, and draws the splash once, right after
the display is restored (video_set_splash_deferred() /
video_draw_deferred_splash()).

## Wi-Fi does not rejoin after being switched off and on

*Confirmed on rv68 (rejoined after off/on).* After the interface is closed and reopened, AUTH timed out
with no firmware events at all. Suspect: bwfm_connect() sends "join" only if
the desired SSID is set, and it can be empty after the reopen. It now falls
back to the SSID of the node net80211 chose and logs every join ("connect:
join sent (N)") so the next log shows which step fails. rv63 shows the same
bug, so it predates the chip-recovery work. A warm reboot did not clear a
chip that got no ACKs from the AP; unplugging power did.

## Boot time sync never succeeded after one hung attempt

*Confirmed on rv69 (synced on its own at connect, then the time zone tab opened).* The b46bed6f70 fix ran each NTP attempt in a
thread with a 15 s limit. Once one attempt hung in the resolver, every later
attempt in the same process hung too (the stuck thread kept the resolver's
lock), so the clock stayed at 1970 while `Time --update` from a shell synced
at once. Each boot attempt now runs as a child process (`Time --update`,
killed after 15 s), and `--update` exits 1 on failure. Run from ~ on the
board: boot-style sync done in 1.4 s.

## Network preferences crashed when Wi-Fi was switched off

*Pending (rv69).* The crash came with the network menu open. Pulse() rebuilds
the wireless network menu every few pulses, removing and re-adding items. When
the network list changed while the menu was open, BMenu kept tracking a
removed item and crashed in BMenu::_SelectItem() -> BView::Invalidate(). The
rebuild now waits until the menu is closed. On the same rv68 test the Wi-Fi
rejoined after off/on (the join fallback works).

## Qt 6.10.3 runs on Beacon (riscv64)

*Confirmed on rv69.* The Qt 6 widget test app opened its window on the
Orange Pi RV: qtbase 6.10.3 cross-built with the HaikuPorts patchset plus
three fixes (memrchr guard, PIC only on Haiku, libexecinfo lambda), and
qt6-haikuplugins with the same OSMesa GL_BACK fix as Qt 5. Notes and patches:
the Beacon qt6 tree (QT6.md), to be copied into docs/beacon/qt6/.

## Qt Quick 6: software renderer works, OpenGL context creation crashes

*Seen on rv69.* qt6quick ("Hello from Qt Quick 6") runs with
`QT_QUICK_BACKEND=software`. With the default RHI/OpenGL path it crashes in
libEGL_mesa under BGLView::Renderer::Init(), called from qt6-haikuplugins'
OSMesaCreateContextExt() <- QHaikuGLContext <- QRhiGles2::create(). This
happens with both the threaded and the basic render loop. Qt 5 Quick worked
with the same libGL/Mesa, so the suspect is the context format Qt 6
requests (version/profile, depth/stencil) or the Qt 6 plugin's context setup.
Open.

## Rust std runs on riscv64 Haiku

*Confirmed on rv69.* With a custom target spec and `-Z build-std`, nightly
Rust's std builds for riscv64 Haiku unchanged and passes a std test on the
board (threads, TLS, files, time, networking, unwinding). Details and the
target spec: docs/beacon/rust/.

## VisionFive 2 Lite: vendor U-Boot boots only from partition 3

*Confirmed on vf2lite-01/02: autoboot from mmc 0:3 on the VF2 Lite and from
mmc 1:3 on the VisionFive 2 (8 GB).* The StarFive SDK U-Boot for the
VisionFive 2 Lite (starfive-tech/u-boot JH7110_VisionFive2_devel,
include/configs/starfive-visionfive2.h) has `bootpart=3`: `sdk_boot_env`
imports `vf2_uEnv.txt` from partition 3 and runs `${boot2}`;
`distro_boot_env` imports `uEnv_Lite.txt` from partition 3 and runs
`sysboot`. Our MMC image only had partitions 1 (FAT) and 2 (BFS), so the
board would stop at the U-Boot prompt. Fix: build/jam/images/MMCImage adds a
32 MiB FAT partition 3 (fat_shell cannot format FAT12) after the OS partition holding `vf2_uEnv.txt`, whose
`boot2` loads EFI/BOOT/BOOTRISCV64.EFI from partition 1 and runs `bootefi`
with U-Boot's device tree. Boards that read partition 1 ignore it.

## VisionFive 2 Lite: vendor DT says only "starfive,jh7110s"

*Confirmed on vf2lite-01 (VF2 Lite: Beacon splash and display replay
show).* The Lite's vendor U-Boot DT (starfive_visionfive2_lite.dts) has
root `compatible = "starfive,jh7110s"` only (mainline Linux lists
`"starfive,jh7110s", "starfive,jh7110"`). The EFI loader keyed the uncached
frame buffer alias (display engine does not snoop the L2) on
`"starfive,jh7110"`, so on the Lite nothing drawn after hand-off would show.
Fix: src/system/boot/platform/efi/arch/riscv64/arch_dtb.cpp also matches
`"starfive,jh7110s"`.

## VisionFive 2 Lite: sdio0 is the microSD slot, GPIO62 is a USB switch

*Confirmed on vf2lite-02 (VF2 Lite boots from the microSD on sdio0).*
dw_mmc fell back to pulsing GPIO62 (the Orange Pi RV Wi-Fi
WL_REG_ON) on JH7110 sdio0 when the DT had no mmc-pwrseq. On the Lite sdio0
is the 4-bit microSD slot and GPIO62 drives the USB0 switch
(jh7110-starfive-visionfive-2-lite.dtsi). Fix: the fallback now applies only
when sdio0 is described as 8-bit, which is the VisionFive 2 vendor DT the
Orange Pi RV gets. File: src/add-ons/kernel/busses/mmc/dw_mmc/kernel_interface.cpp.

## VisionFive 2 Lite: kernel store fault at the RAM base (OpenSBI region)

*Seen on the VF2 Lite with the Orange Pi RV image rv69 (serial log
vf2lite-20261126-105630). Fix confirmed on vf2lite-02: no panic on the Lite
(4 GB) and the VisionFive 2 (8 GB) still reaches the desktop.* The kernel panicked right
after the SBI version lines: storeAccessFault, tval 0xffffffff00000000
(physMapBase = physical 0x40000000), in memset() clearing a fresh page.
OpenSBI v1.2 sits at 0x40000000-0x4003ffff and is PMP-protected from
S-mode, but the Lite's SDK U-Boot reports that range as
EfiBootServicesData, so the loader gave it to the kernel as free RAM. (The
Orange Pi RV U-Boot reports 0x40000000-0x40080000 as EfiReservedMemoryType.)
Fix: the riscv64 EFI loader now removes every /memreserve/ entry and
/reserved-memory region of the device tree from RAM, and always keeps the
first 2 MiB of RAM (the SBI firmware's place below the usual kernel load
address) unless the loader itself already allocated pages there. Files:
src/system/boot/platform/efi/dtb.cpp, dtb.h, arch/riscv64/arch_mmu.cpp.
The same log showed the Lite's U-Boot looking only at mmc 0:3 (see the
partition 3 entry above) and a black screen (no "starfive,jh7110" in the
vendor DT, see the jh7110s entry above).

## riscv64 loader: physical memory ranges must stay sorted

*Seen on the VF2 Lite with vf2lite-01 (serial vf2lite-20261126-113640).
Fix confirmed on vf2lite-02 on the VF2 Lite and the VisionFive 2.* After the firmware carve-out the first RAM range
was split and its tail (0x40200000-0x47f00000) appended last. The kernel
takes physical_memory_range[0] as the RAM base (physMemBase,
gVirtFromPhysOffset in arch_vm_translation_map.cpp), so it used 0x47f11000
while the physical map started at 0x40200000: every physical-map access was
off, and the first fault died in STrap -> VMAddressSpace::GetKernel()
(NULL+0x54, no address space yet). Fix: sort the physical memory and
allocated range lists after all removals, before computing the physical
map. File: src/system/boot/platform/efi/arch/riscv64/arch_mmu.cpp.

## VisionFive 2 Lite: USB is the on-chip Cadence controller, not a VL805

*Confirmed on vf2lite-05 (VF2 Lite: keyboard and mouse work).* The
VisionFive 2 and the Orange Pi RV get their USB-A
ports from a VIA VL805 on PCIe 0. The Lite has pcie0 disabled; its ports
(1x USB 3.0 + 3x USB 2.0 through a hub) sit on the JH7110's own Cadence USB 3
block (cdns3), whose USB 3 PHY is PCIe PHY 0. vf2lite-02 had no driver for it,
so usb_hid found no devices. Fix: new GPL add-on
src/add-ons/kernel/busses/usb/cdns3_jh7110 (powers the block and switches the
cdns3 dual-role logic to host, following Linux cdns3-starfive.c / drd.c and
the StarFive PHY drivers), which publishes an "xhci_platform" node; the MIT
xhci add-on (src/add-ons/kernel/busses/usb/xhci.cpp) gained a platform
attachment for such nodes, and the device manager now searches busses/usb
for device tree nodes. Two Lite-specific details: VBUS is GPIO26 (high) and
the port switch GPIO62 (low); usb_125m is PLL0/div and PLL0 is 1.25 GHz on
the JH7110S, so the divider is computed from the real PLL0 rate (10 instead
of 12). The vendor DT marks the Lite's controller dr_mode "unknown"; the
VisionFive 2 / Orange Pi RV one is "peripheral" and is left alone.

## JH7110: frame buffer RAM was never reserved once the uncached alias was on

*Seen on the VF2 Lite (vf2lite-02, green lines over the splash and desktop
on some boots, clean on others with identical display/clock logs). The
reservation fix is confirmed in the vf2lite-04 log ("frame buffer
0xfe000000-0xfe7e9000 removed from RAM") and that boot was clean, but the
user later described the lines as 1-px horizontal runs from a coloured
pixel to the right edge, which looks like display FIFO underflow rather
than RAM reuse. Since the fix, vf2lite-04 and -05 gave 2 clean Lite boots
in a row: likely fixed, keep watching (display underflow stays the fallback
theory, see the vf2lite PLAN).* With the uncached DDR alias (RenkuOS #490),
frame_buffer.physical_buffer.start is RAM address + 0x4_0000_0000, and the
loader removed that alias range from RAM instead of the real one: the log
shows "frame buffer 0x4fe000000-0x4fe7e9000 removed from RAM" while the
physical ranges still contain 0xfe000000-0xfe7e9000. The kernel could then
hand frame buffer pages to anything, so whatever landed there showed on
screen (intermittent, depends on allocation). Affects every JH7110 board
since the alias change, the Orange Pi RV and VisionFive 2 included. Fix:
src/system/boot/platform/efi/arch/riscv64/arch_mmu.cpp subtracts
gFrameBufferAliasOffset before removing the range.

## cdns3_jh7110: the xHCI never started (child node without a module)

*Seen on the VF2 Lite with vf2lite-04: host mode on, then no xhci line, and
the glue ran twice. Fix confirmed on vf2lite-05 (xHCI starts, keyboard and
mouse work). A second probe pass still tried to register the glue again
(B_NAME_IN_USE, harmless); vf2lite-06 skips nodes that are already
attached.* The glue published its
"xhci_platform" child with register_node(..., NULL module, ...), which the
device manager rejects; the failed child registration also made the glue
node get initialized again (the second power-up sequence). Fix: the glue
node now carries xhci/phys, xhci/size, xhci/irq and names
"busses/usb/xhci/platform/driver_v1" as its B_DEVICE_FIXED_CHILD; the xhci
platform module is attached only that way (its supports_device returns 0).
Also measured: PLL0 on the Lite is 1.0 GHz (not the 1.25 GHz in Linux's
DT), so usb_125m needs div 8; the driver computes it from the PLL registers.

## VisionFive 2: USB "over current" on every port after the partition-3 autoboot

**Status:** CONFIRMED on the VisionFive 2 with vf2lite-07 (2026-11-26). Autoboot log shows "Port link up" from pci enum, 3 devices connected, 0 over-current, and keyboard and mouse work. Lite check pending.

**Symptom:** on the full VisionFive 2, vf2lite-02/05/06 reported root port 2 and hub 7
ports 0-3 "in an over current state". Only hub 2 port 0 connected, and there was no
keyboard or mouse. rv69 worked on the same hardware.

**What was ruled out:**
- The loader: vf2lite-06 with the rv69 loader failed the same way.
- The source: the kernel and add-on diff to rv69 is only wallpapers and Tracker.
- dw_mmc GPIO62: logged behaviour is identical on both.

**Cause (from the serial logs):** every working VF2 boot was a hand boot. The user
waited for U-Boot's distro boot to fail and typed load/bootefi at the prompt. Distro
boot runs PCIe enumeration first ("starfive_pcie pcie@2B000000: Port link up").
Every failing boot was the partition-3 autoboot, whose boot2 jumps straight to
bootefi, so U-Boot never brings up PCIe and the VL805 behind it. Haiku's own PCIe
bring-up alone leaves the VL805 reporting false over-current on its ports.

**Fix:** boot2 in vf2_uEnv.txt (build/jam/images/MMCImage) now runs `pci enum`
before loading the EFI loader. This is our own image's script, not a firmware or
env change. On the Lite, PCIe0 has no link and the command just returns.

**Later:** find what U-Boot's enumeration does that our starfive_pcie driver doesn't
(PERST timing, a VL805 settle delay, or bridge setup), so Beacon doesn't depend on
it. Then the image also works with boot paths that skip `pci enum`.

## VisionFive 2 Lite: the on-board Wi-Fi is an AIC8800D80 on sdio1

**Status:** identified from sources; probe in vf2lite-08, waiting for a hardware test.

**The module:** LB-LINK BL-M8800DS2-40 (AIC8800D80, Wi-Fi 6, BT 5.4), fitted only on some
boards. Sources: CNX Software's review, LB-LINK's product page, and the StarFive Linux 6.12
vendor branch (JH7110_VisionFive2_6.12.y_devel, 4cecf169f3).
- **Wi-Fi:** SDIO on mmc1 / sdio1 (0x16020000), 4-bit, non-removable, max 50 MHz.
- **Bluetooth:** UART1 with RTS/CTS on GPIO 22-25.

**Power:** WL_REG_ON is GPIO33, high = on. The vendor dw_mmc-starfive.c drives it low for
10 ms, then high, then waits 10 ms. There's no pwrseq node and no 32 kHz clock in the DT.

**The vendor U-Boot DT disables sdio1**, so U-Boot never muxes its pins. On the Lite only,
dw_mmc now:
- attaches to sdio1 anyway;
- turns its SYSCRG clocks on and deasserts its AHB reset if they were left off;
- muxes CLK GPIO10, CMD GPIO9 and DATA GPIO11/12/7/8, like Linux's mmc1_pins;
- powers the module through GPIO33 before probing.

The SDIO bus manager then prints the card's CIS vendor and device IDs.

**Driver:**
- Vendor Linux aic8800 (aic8800_fdrv + aic_load_fw): about 65k lines, RivieraWaves/AICSemi
  copyright, MODULE_LICENSE("GPL"), no per-file SPDX tags. It's a cfg80211 FullMAC driver.
- Firmware comes from /lib/firmware/aic8800_sdio: fmacfw_8800d80_u02.bin,
  fw_patch_8800d80_u02.bin, fw_adid_8800d80_u02.bin, lmacfw_rf_8800d80_u02.bin,
  calibmode_8800d80.bin. Its redistribution license is still to be found.

**vf2lite-08 result (2026-11-26):** the module answers CMD5 with OCR 0x20ffff00 (2 I/O
functions, no memory). That was the only answer it gave: after the bus manager's CMD0, CMD5
timed out, the bus manager fell back to SD/MMC init, and so the CIS was never read. The
"RCA: 1 Status: 520" line in the log belongs to sdio0, the SD card.

The cause was the clock. U-Boot leaves sdio1's card clock at the reset-default divider 2,
while U-Boot sets 8 for sdio0. With divider 2 the controller runs four times faster than the
50 MHz the driver assumes, so the "400 kHz" init clock was really about 1.6 MHz and
"25 MHz" about 100 MHz. vf2lite-09 forces divider 8 on the Lite's sdio1. Linux does the
equivalent: it sets SDIO1_SDCARD to 50 MHz through assigned-clock-rates.

**Firmware license (2026-11-26):** no license from AICSemi found.
- deepin wrote on netdev on 2025-12-03 that the firmware's redistribution license "remains
  unclear to date".
- The AIC8800 SDIO FullMAC driver series posted to linux-wireless on 2026-07-23 (it covers
  AIC8801, 8800DC and 8800D80) lists "firmware redistribution permission and the
  corresponding linux-firmware submission are not yet available".
- Radxa's Debian package marks all of src/*, including the firmware blobs, as GPL-2. That is
  the packager's label; it isn't a grant from AIC, and binary-only blobs can't meet GPL terms
  anyway.

So Beacon must not ship these blobs in images for now.
## Firefox 160.0.1 on riscv64 Beacon: two portability gaps (pending, untested on hardware)

Found while cross-building Firefox (HaikuPorts recipe base) for riscv64 Beacon, 2026-11-26.
Patch: ~/beacon/firefox/ff160/notes/beacon-firefox-160.0.1-riscv64.patch (MPL-2.0).

- **xptcall:** xpcom/reflect/xptcall/md/unix/moz.build only built the riscv64 stubs for Linux.
  Haiku riscv64 needs them too, or libxul fails to link (NS_InvokeByIndex).
- **SpiderMonkey FlushICache:** the riscv64 JIT had no Haiku branch and hit #error. It now calls
  clear_caches(addr, len, B_INVALIDATE_ICACHE | B_FLUSH_DCACHE); Beacon's kernel turns that into
  fence.i locally plus an SBI remote fence.i on the other harts.
- Also: navigator.platform/oscpu said "Haiku x86_64" regardless of CPU; now reports riscv64.
- **wasm signal handlers:** js/src/wasm/WasmSignalHandlers.cpp had no Haiku riscv64 context macros.
  Beacon's riscv64 signal frame: pc = uc_mcontext.pc, vregs x[0..30] hold x1..x31, so ra = x[0],
  sp = x[1], fp(s0) = x[7]. Checked against the kernel's arch_thread.cpp signal frame (pending, untested).
- Toolchain note: Debian's clang 19 + lld 19 handle --target=riscv64-unknown-haiku with the
  Haiku sysroot; HaikuPorts' lld >= 21 requirement is not enforced by configure (libxul link
  with lld 19 still unproven).

**vf2lite-11 result (2026-11-26): chip confirmed on hardware.** With dw_mmc's own probe skipped on the
Lite's sdio1, so that the bus manager sends the chip's first CMD5, the card enumerates:
- fn0 CIS MANFID vendor 0xc8a1, device 0x0082;
- fn2 MANFID 0xc8a1 / 0x0182, FUNCE max block 2048;
- no high-speed support; 4-bit at 25 MHz; the 4-bit CMD53 data check passes.

0xc8a1 / 0x0082 is AICSemi's AIC8800D80 SDIO ID. One "data error at end, RINTSTS 0x8088"
appears on the first 1-bit CMD53, before the bus-width switch. It's harmless so far and low
priority.

## AIC8800D80 driver (aic8800), milestone 1 "fw up" (pending, not yet run on hardware)

New driver src/add-ons/kernel/drivers/network/wlan/aic8800/ (GPL-2.0), ported from the Linux
aic8800 RFC v4 (linux-wireless, 2026-08-29), on the OpenBSD net80211 glue like broadcomfullmac.
What another port needs to know about the D80's SDIO protocol (details in the driver README):
- SDIO v3 register map on fn1: 0x00 interrupt enable, 0x01 pending, 0x03 free firmware buffers
  (1536 bytes each), 0x04 blocks waiting (120 = byte mode), 0x0F read FIFO, 0x10 write FIFO.
- Every host message is padded up to whole 512-byte blocks and carries a CRC-8 (poly 0x107) of
  its first 3 header bytes; firmware replies come back aggregated in the read FIFO.
- Boot: read 0x40500000 (revision in bits 21:16, U02 = 3), upload fmacfw to 0x120000 in 1 KB
  block writes, write the patch table, DBG_START_APP 0x120000 (auto), then MM_* requests.
- The first version polls fn1 0x04 rather than using the SDIO card interrupt.
- The shared OpenBSD sdmmc shim (broadcomfullmac/dev/sdmmc/sdmmc_io_haiku.c) now takes its log
  tag from SDMMC_TAG, so a second driver can build it (aic8800/aic_sdmmc_io.c).
Firmware is never shipped (no AIC licence): it is loaded from
/boot/system/non-packaged/data/firmware/aic8800/. Local test images add it at build time from
a git-ignored UserBuildConfig only.

**vf2lite-12 result (2026-11-26):** the AIC8800D80 enumerated at boot (CCCR, CIS, 4-bit, 25 MHz all
fine), but when aic8800 attached ~10 s later every CMD52 to the card timed out (no response:
first SDIO set_blocklen, then function_enable). Nothing logged a reset in between. The dw_mmc
per-command trace had used up its 64-line budget during enumeration, which is why the controller
showed no lines for those commands (they were sent, they just weren't logged).
(The "reg 0x200" in the shim's set_blocklen error is the block length, not an address.) The
"found" line printed twice is normal: the compat layer probes once in init_hardware and again
before attach.
Fix in vf2lite-13 (pending): like the Linux BSP, which powers the chip on and rescans the host
right before it uses it, aic8800 now checks the card with a CMD52 read of CCCR 0. If the card is
silent, it calls reset_card (WL_REG_ON power cycle plus re-enumeration, CMD5 first, no CMD0) and
tries again, up to two times. dw_mmc PowerCycle() now logs the reset GPIO, the Lite sdio1 pin mux
and the controller state before cycling, and refills the command trace budget to 24, so the next
log shows why the card went quiet and how it came back.

**vf2lite-13 result (2026-11-26): root cause found. jh7110_audio was taking over WL_REG_ON (confirmed on hardware).**
- On the VF2 Lite, GPIO33 is the AIC8800D80's WL_REG_ON. The PWM-DAC audio driver muxes GPIO33/34 to
  PWMDAC left/right for the 3.5 mm jack, as on the VF2 and the Orange Pi RV.
- The log showed it: "pinmux GPIO33/34 -> PWMDAC left/right". The new PowerCycle dump then read
  "GPIO33 (SDIO reset): DOUT 28 = peripheral signal 28", which is PWMDAC_LEFT. The PWM signal on
  the enable pin switched the chip off.
- The aic8800 power cycle took the pin back and the card answered again (CCCR 0x43). So the
  recovery works.
- Fix in the audio driver (src/add-ons/kernel/drivers/audio/pwmdac_jh7110): on the Lite (root
  compatible starfive,jh7110s / visionfive-2-lite*) it no longer brings up the jack sink and never
  writes the GPIO33/34 mux. The Lite's vendor DT disables pwmdac, pwmdac_codec and sound3, so the
  board has no PWM-DAC jack. HDMI audio is unchanged, and so are the VF2 and the RV.
  Lesson for other ports: on a board-specific pin like this, follow that board's DT, not the SoC's
  common pin groups.
- Chip revision: the Lite's D80 reports chip word 0xf3078820, revision 7 (U03; AIC uses the same id
  for U04). The upstream RFC accepts U02 only. AIC's own SDIO BSP (radxa-pkg/aic8800
  aicbsp_driver_fw_init) runs U02 and U03 the same way with the *_u02 firmware, so aic8800 now
  accepts 3 and 7 (pending).

**vf2lite-14 result (2026-11-26): MILESTONE 1 CONFIRMED ON HARDWARE (AIC8800D80 firmware up).**
- pwmdac reports "VF2 Lite: no PWM-DAC jack ... pinmux untouched". HDMI audio still works (the user
  heard the startup sound).
- The card answered at 26.8 s after boot with NO power cycle, which confirms the GPIO33 / PWM-DAC
  root cause.
- Boot ROM chip word 0xf3078820 (revision 7, U03). The 327440-byte fmacfw_8800d80_u02.bin uploaded
  in 163 ms (polled, 1 KB block writes). Firmware version word 0x06090101, boot status 0.
- MM_VERSION reports lmac 6.9.1.1, features 0x01e877d7, max 32 stations. The MAC address comes from
  the chip's efuse (xx:xx).
- /dev/net/aic8800/0 appears, net_server starts it, and Network prefs shows the Wi-Fi interface.
  Link stays down because scanning is not written yet (milestone 2).

## AIC8800D80 driver (aic8800), milestone 2 "scan" (confirmed, vf2lite-15)

File: src/add-ons/kernel/drivers/network/wlan/aic8800/if_aic_sdio.c (README has the full order).
- After firmware up the LMAC needs more set-up before it scans, in the order of Linux
  rwnx_platform_init / rwnx_open: MM_SET_STACK_START (its reply carries the 5 GHz flag), the RF init
  (MM_SET_TXPWR_IDX_LVL with the driver's built-in userconfig table, then MM_SET_RF_CALIB with the
  D80 calibration words), ME_CONFIG, ME_CHAN_CONFIG, and on interface up MM_START then MM_ADD_IF
  (station). Without a vif from MM_ADD_IF, SCANU_START has no interface to scan on.
- SCANU_START_REQ is acknowledged by SCANU_START_CFM_ADDTIONAL (sic). The real end of the scan is a
  later SCANU_START_CFM that arrives as an indication, after one SCANU_RESULT_IND per beacon or
  probe response. Each result carries the whole 802.11 frame, so it can go straight into net80211's
  ieee80211_input (no fake beacon as bwfm builds).
- Indications are read in the SDIO RX path, which holds the SDIO lock. net80211 can answer them
  with a command (end of scan, then a rescan), which needs that lock too. So indications are copied
  onto a queue and handled in a task (Giant, no SDIO lock).
- RX now comes by SDIO card interrupt (sdmmc_intr_establish/enable; the bus sets CCCR IEN). The
  chip-side enable is fn1 0x00 = 0x07, which bring-up already writes. Synchronous commands still
  poll under the same lock, so a reply is never lost between the two paths.
- Network names and addresses are not logged; the success line is "scan done, status 0, N results".

**vf2lite-15 result (2026-11-26): MILESTONE 2 CONFIRMED ON HARDWARE (scan).** Stack start (5 GHz
supported), RF calibrated, station interface up (vif 0), scan on 22 channels, "scan done, status 0,
7 results (firmware 5)", then periodic rescans; Network prefs lists the networks.

### JH7110 dw_mmc: the SDIO card interrupt is not usable on the VF2 Lite (polling instead) — confirmed (polling works, vf2lite-16)
* **Seen (vf2lite-15):** with the handler installed (INTMASK bit 16, CTRL int_enable, CCCR IEN 0x03)
  one host interrupt arrived, then none: "card interrupt found by polling INT_PENDING (0x02); the
  host SDIO interrupt did not fire". Before that, while bit 16 was masked, sdio1's handler got
  unclaimed interrupts with RINTSTS 0x10000 (raw SDIO bit only). The bit had latched during the
  1-bit enumeration (RINTSTS 0x10004 right after the 1-bit CMD53 check) and was never acked.
* **PLIC source:** 75 is right. Every JH7110 DT (mainline, StarFive 6.6 and 6.12) gives mmc1
  `interrupts = <75>`, and sdio1's handler is the one being called.
* **Why polling:** StarFive's own DTs, the Lite's included, leave `cap-sdio-irq` out of mmc1 (the
  CM board has it commented out). So their Linux runs the MMC core's polling sdio_irq_thread, never
  the host interrupt. On the JH7110 a masked raw status bit also holds the line up (see the RV
  "SDIO host interrupt disabled by the kernel" entry), which makes a mask-then-dispatch scheme storm.
* **Fix:** aic8800 no longer installs a card interrupt. A thread polls the chip's own status
  (fn1 0x04): every 10 ms when idle, halving to 1 ms while frames arrive, as Linux does without
  MMC_CAP_SDIO_IRQ. dw_mmc acks a raw SDIO bit while nobody uses the host SDIO interrupt, so a stale
  latch cannot hold the line up. The RV (bwfm, host interrupt in use) is unchanged.
  Files: aic8800/if_aic_sdio.c (aic_poll_thread), busses/mmc/dw_mmc/DwMmc.cpp (_HandleInterrupt).

### AIC8800 scan details — confirmed (vf2lite-16)
* Message 0x004f is MM_CHANNEL_SURVEY_IND: one per scanned channel (busy time, noise). Linux keeps it
  for nl80211 survey; it is now ignored without a log line.
* "7 results (firmware 5)": the firmware counts networks, but sends one SCANU_RESULT_IND per frame,
  and one network can answer with a beacon and a probe response. The log now shows frames and
  distinct BSSIDs. net80211 merges them into one node anyway.
* After a data CRC error on a 2-block FIFO read (RINTSTS 0xa8), the scan-done message was lost and
  the driver never scanned again ("scanning" stayed set, so later SCAN states sent nothing). A 15 s
  watchdog now ends a stuck scan, or a connect with no answer, and starts again.

## AIC8800D80 driver (aic8800), milestone 3 "join" (confirmed, vf2lite-16)

Same model as bwfm on OpenBSD: the firmware does 802.11 auth/assoc (SM_CONNECT_REQ, answered by
SM_CONNECT_IND), net80211 runs the WPA2-PSK 4-way handshake, and the keys go into the firmware
(MM_KEY_ADD). For WPA the connect request sets CONTROL_PORT_HOST, so the firmware passes only
EAPOL until ME_SET_CONTROL_PORT opens the port after the pairwise key. Queued frames are flushed
before a key is installed, so message 4 leaves unencrypted.
- RX data comes as the 802.11 MPDU after a 60-byte hardware header. It is already decrypted, but the
  CCMP/TKIP header is still in it, so 8 bytes are skipped before the LLC header. hw_rxhdr's
  decr_status is in the hwvect status word (byte 36, bits 4:2); is_80211_mpdu is bit 1 of the flags
  word at byte 48 (layouts computed from rwnx_rx.h with a host compiler).
- RX frames are queued to the same task as the indications, in FIFO order. So EAPOL message 1, which
  can follow SM_CONNECT_IND in the same FIFO read, is handled after the state reaches RUN.
- TX: struct hostdesc (28 bytes) after a 4-byte SDIO data header (type 0x01, CRC-8 on the D80), then
  the frame without its Ethernet header (Linux rwnx_start_xmit + aicwf_sdio_aggr).

## NSPR cross-build silently drops its Haiku code (confirmed on the board)

Cross-configuring NSPR 4.39 for riscv64-unknown-haiku sets OS_ARCH from the target triple in
lowercase ("haiku"), but HaikuPorts' Makefiles test `ifeq ($(OS_ARCH),Haiku)`. Result: prhaiku.cpp
(the BTimeZone wrapper) and -lbe are left out, and libnspr4.so fails to load with "Could not resolve
symbol '_PR_Haiku_GetLocalTimeOffset'". Fix: map `haiku*) OS_ARCH=Haiku ;;` in configure(.in).
NSS is not affected when built with OS_ARCH=Haiku OS_TARGET=Haiku. Found 2026-11-26 by the Firefox
library test on an Orange Pi RV; after the fix 15/16 checks pass (ffi, libevent, fontconfig/FreeType,
HarfBuzz, cairo/pixman, VP9, NSS, dlopen). The VP8 failure was a test bug (packets must be drained
after every vpx_codec_encode call; VP8 has no lag). With the bundled fonts.conf, bundle_v3 passes
16/16 on the RV, and sans-serif resolves to Noto Sans with HarfBuzz ligatures (17 glyphs for 19 chars).

**vf2lite-16 result (2026-11-26): MILESTONE 3 CONFIRMED ON HARDWARE (WPA2-PSK join + data).**
- connecting (WPA, channel 6), associated (aid 9, QoS), ASSOC -> RUN, four EAPOL messages, pairwise and
  group keys installed, link up. DHCP gave an address, the user pinged the internet from the Lite,
  and a laptop pinged the Lite with 0% loss. RX polling (no card interrupt) carries it.
- Two indications are now handled without a log line: 0x0044 = MM_CHANNEL_SWITCH_IND (the firmware moved
  the vif to its channel context, at connect), and 0x140b = ME_TX_CREDITS_UPDATE_IND (per-TID TX
  credits after a block-ack session; Linux resizes its queues, and we send one frame at a time).

### AIC8800 firmware as a separate package (Armbian-style) — pending
`aic8800_firmware.hpkg` carries the 15 unmodified files of StarFive's aic8800d80-sdio-wifi-firmware 2.2,
with NOTICE and PROVENANCE (md5s match the Debian package) in /boot/system/data/firmware/aic8800/.
The driver already searches there after non-packaged. The files stay out of the repository: the build
takes them from BEACON_AIC8800_FIRMWARE_DIR and skips the package without it. Boards without the chip
(Orange Pi RV, VF2) are unaffected: aic8800 does not match them.
Files: build/jam/packages/Aic8800Firmware, src/data/package_infos/any/aic8800_firmware,
data/beacon/aic8800_firmware/.

### package_daemon double free on first boot — fixed (unified-03, Orange Pi RV)
Every board's first boot showed a debug_server dialog: `double free` in package_daemon, stack
`free <- ~VolumeState <- ~CommitTransactionHandler <- Volume::_CommitTransaction <- Root::_JobRunner`
(also in older rv53/rv57 logs; not riscv-specific). Cause, in upstream code: the first-boot
transaction (posted by Volume::InitPackages when the administrative directory is new) fills
`fPackagesToActivate` with Package objects owned by the handler's cloned VolumeState. When any step
threw, the handler's destructor deleted those packages, then `delete fVolumeState` freed them again.
Fix: the destructor skips packages the state still owns. The thrown exception was never logged, so
`Volume::_CommitTransaction()` now logs it (error, package, paths, strings, system error, full message)
and first-boot processing logs its steps; the next first-boot syslog tells us which step fails.
The "Failed to get activated packages info" lines are normal on a fresh image (no activated-packages
file yet). QEMU note: Debian's EDK2 (`qemu-efi-riscv64`) with `-M virt,acpi=off` boots the loader
into the kernel, but the kernel is silent on QEMU's serial; U-Boot 2025.10 S-mode crashed in the loader.
Files: src/servers/package/CommitTransactionHandler.cpp, Volume.cpp.

### First boot processing stopped at HaikuPorts' less — fix pending hardware test
With the double free gone (unified-03 on the RV: no dialog), the new logging showed the real failure:
`less-451-1` declares included global writable files `settings/etc/sysless` and `sysless.src` but ships
no `settings/` at all, so opening the extracted source directory failed (ENOENT) and the exception ended
first boot processing. Every package after less in the (hash-ordered) list got no users, groups,
settings or writable files and no post-install scripts. The order differs per image, so which packages
lost out varied (on the RV, openssh came before less). Fix: skip a declared writable file the package
does not contain (warning), and in first boot mode log a failing package and continue with the rest
("First boot processing: N of M packages failed."). A scan of all downloaded .hpkg files found less to be
the only package with this defect. File: src/servers/package/CommitTransactionHandler.cpp.

## Firefox 160 on riscv64 Haiku: nsSystemInfo.cpp uses x86-only CPUID (pending)

*Status: fix applied in the Netfarer build, waiting for the first libxul link.*

The HaikuPorts Firefox patchset's Haiku CPU-information code in
`xpcom/base/nsSystemInfo.cpp` calls `get_cpuid()` and uses `cpuid_info`. These
exist only on x86 Haiku, so the file fails on riscv64 with 19 errors. The fix:
guard the CPUID block with `#if defined(__x86_64__) || defined(__i386__)`.
Other architectures still get the core count and frequency from
`get_cpu_info()`. The patch is in the Netfarer repository
(`firefox/patches/beacon-firefox-160.0.1-riscv64.patch`).

## Netfarer 160 on the Orange Pi RV: JIT reservation hint, then the window on HDMI

*2026-11-30. Confirmed on the board's HDMI display. The running binary uses mmapfix.so. The source fix is not rebuilt.*

`./netfarer --version` prints `Beacon Project Netfarer 160.0.1`. `run.sh shot` fails immediately: headless mode is not supported on this platform. `run.sh gui` died with SIGILL in `nsXPConnect::InitJSContext`. That instruction is SpiderMonkey's crash trap. `gMozCrashReason` was `js::jit::InitializeJit() failed`.

`InitProcessExecutableMemory` reserves about 2 GiB with a 46-bit mmap hint. Haiku on this Sv39 board returns EFAULT for a hint at or above `0x8000000000` instead of ignoring it. A null hint of the same size succeeds. The board has 8 GiB RAM.

Workaround on the board, not a rebuild: `~/nf/mmapfix.so` retries a failed non-MAP_FIXED mmap with a null hint. `~/nf/run.sh` sets `LD_PRELOAD` to it. With that loaded, the parent and content processes stayed up. The HDMI screenshot shows the window titled "YouTube — Webscape Netfarer" with `www.youtube.com` in the address bar. The page skeleton is up and the status line says it is transferring fonts; the video images were still gray placeholders. Screenshot: `docs/beacon/screenshots/beacon-netfarer-2026-11-30.png`. The source change for the next build is in `js/src/jit/ProcessExecutableMemory.cpp`: on Haiku, `ComputeRandomAllocationAddress` returns nullptr, same as OpenBSD.

The longer pickup, with commands and the media results, is `netfarer-pub_v1/docs/PICKUP.md` in the Webscape Netfarer tree. Use that file when another project wants the code.

## Netfarer: content script watchdog ignores user.js — confirmed, binary patched

* **Seen:** content scripts logged `Script terminated by timeout` while the Netfarer team stayed up. Rumble's media element then logged `AbortError`. `user.js` already had `dom.max_script_run_time` 0. After one integer in `libxul.so` was set to 0, `file:///boot/home/nf/slow.html` ran for 15 seconds and the tab read `SCRIPT-LIVED`.
* **Why:** the pref is static, `mirror: always`, compiled default 10. Content copies the parent's shared map at startup. A profile write does not change that copy.
* **Fix:** default the pref to 0 under `XP_HAIKU` in `browser/app/profile/firefox.js` (in `firefox/patches/beacon-firefox-160.0.1-riscv64.patch`). Not rebuilt. The 2026-11-30 board binary, 166126864 bytes, was patched at file offset 165164148 (`0x9d83474`) from `0a 00 00 00` to `00 00 00 00`. The 10 at offset 165165392 is a different pref. Revert the real one by writing `0a 00 00 00` back. No full-file backup.
* **Status:** confirmed on the Orange Pi RV. A rebuild still required for a clean binary.

## Netfarer: H.264, AAC, VP9, and Media Source — confirmed for local media

* **Seen:** plain files played on HDMI: silent VP9, silent baseline H.264, and H.264+AAC, all `err=0` with a painted frame. A fragmented baseline MP4 appended through `MediaSource` (`avc1.42C01E`, 150166 bytes) reached `readyState` 4 and moved from 1.56 s to 7.60 s. The user saw that clip. `isTypeSupported` was true for baseline, main, and high H.264, VP9, VP8, and one AV1 string. Native HLS `canPlayType` was empty.
* **Why:** ffvpx is audio-only off x86_64 and aarch64 (`MOZ_FFVPX_AUDIOONLY`). H.264 is system libavcodec 58 (FFmpeg 4.3) found through `LIBRARY_PATH`. VP9 is the linked `libvpx.so.12`. `LIBRARY_PATH` replaces Haiku's library search. `media.hls.enabled` is Android-only, which matches desktop Chrome, so a site player has to use Media Source.
* **Fix:** ship `libavcodec.so.58`, `libavutil.so.56`, `libavformat.so.58`, `libswresample.so.3`, and `libswscale.so.5` beside the app and include that directory in `LIBRARY_PATH`. Do not treat a `file://` `fetch()` failure as a decoder bug. Do not treat the Google sample URL `ForBiggerJoyrides.mp4` as one either: the board got HTTP 403 XML.
* **Not confirmed:** a Rumble or YouTube picture moving. AV1 decode. Audible AAC. Shots and the launch line are in `docs/PICKUP.md`.

## Netfarer emblem v5 — art confirmed, Firefox chrome not

`tools/make_emblem_v5.py` draws a fixed W over a turning Earth. Classic uses `art/emblem/emblem.gif`. The modern Qt bar uses `art/emblem/globe.gif`, toggled by View > Webscape globe (`QSettings` key `globe`, default on). The Qt shell compiled. The Firefox window on the board does not have this chrome yet.

## Netfarer: YouTube plays, and the riscv64 executable is posted

*2026-11-30, about 16:20 EST. This supersedes the "YouTube picture moving is not confirmed" line in the Media Source entry above.*

* **Seen:** the user said YouTube was working, reset the video, and the HDMI frame after the commercial is `docs/yt-action-retro-2026-11-30.png` in the public repo. The video is Action Retro, "NetBSD is Literally Magic," https://www.youtube.com/watch?v=sIerXVZZjLA. Playback is very slow. With AV1 left on, YouTube stayed on a black advertisement. With `media.av1.enabled` and `media.av1.use-dav1d` false, and WebM left on, the Action Retro picture appeared. Forcing WebM off brought the black advertisement back. Speakers were not checked on that YouTube opening. Do not publish the other site's frames.
* **Why:** advertising AV1 made YouTube pick a stream this build does not draw. WebM is how the picture that did draw was selected. The script watchdog is still the one integer at `libxul.so` offset 165164148.
* **Fix shipped:** release https://github.com/spacemonkeyboom/Webscape-Netfarer/releases/tag/netfarer-riscv64-2026-11-30 asset `netfarer-riscv64-2026-11-30.tar.gz`, 131361338 bytes, sha256 `d116ebd6e86736d6b9f323ef9de6fee8f0468129d6b6d60ca4364b2113026dd1`. Source commit 913393f, URL note follows it. `profile-template/user.js` turns AV1 off and does not turn WebM off. The bytes at offset 165164148 inside that archive are `00 00 00 00`. Offset 165165392 is still `0a 00 00 00`.
* **Next:** hardware acceleration, then the full themed Firefox chrome. Not a daily-driver video player yet.

## Netfarer stays out of Beacon until hardware video playback works

*User, 2026-11-30, after the GitHub post.* Netfarer does not go into a Beacon image, package set, or release screenshot until hardware acceleration is working and a video plays at a watchable rate. The slow software YouTube session does not qualify. The GitHub release may stay up.

*User, 2026-11-30.* Beacon always ships WebPositive. Do not remove it from `build/jam/DefaultBuildProfiles` or from an image. WebPositive already runs on the Orange Pi RV (HaikuWebKit 1.10.0, see [WEBKIT.md](WEBKIT.md)). Once Netfarer is integrated, Netfarer is the default browser and WebPositive stays installed. Integration is this hardware-video gate. It has not happened.

* **Seen:** JH7110 product brief lists a video decoder for H.264/H.265 up to 4K30 and an H.265 encoder. Vendor tree `JH7110_VisionFive2_6.6.y_devel` `jh7110.dtsi` has `vpu_dec@130a0000` (`starfive,vdec`, Wave511 clocks, interrupt 13, power domain `JH7110_PD_VDEC`), `jpu@13090000` (CODAJ12 JPEG), and `vpu_enc@130b0000` (Wave420L). No VP9 or AV1 block.
* **Why the current video is slow:** Netfarer decodes in software through FFmpeg 4.3 and libvpx. The Action Retro picture appeared only while WebM stayed on, so that frame was not an H.264 stream the Wave511 could take. Mesa 25.3.6 on this board is softpipe. The BXE-4-32 is unused.
* **Fix:** not started. Beacon needs a Wave511 decode driver before Firefox can hand it H.264 frames. Linux has the vendor `vdec` module with OpenMAX, and mainline `wave5` as V4L2 memory-to-memory. Haiku has neither. Forcing `media.webm.enabled` false is not the driver. It previously left YouTube on a black advertisement.
* **Status:** gate recorded. A read-only probe compiles and is not in an image. It does not decode. WebPositive stays in every image. Netfarer is the default browser only after it is integrated, which is after this gate.

## Video decode is one Wave511 driver, brought up on the Orange Pi RV

*User, 2026-11-30.* Optimize for the Orange Pi RV. Write down the VisionFive 2 and VisionFive 2 Lite work, and do not block the RV on those boards. The long note is [VIDEO.md](VIDEO.md).

* **Seen:** vendor `jh7110.dtsi` has `vpu_dec@130a0000` (`starfive,vdec`, interrupt 13) with `status = "disabled"`. The Orange Pi U-Boot `starfive_visionfive2.dts` does not enable it. The Lite vendor file includes that dts, sets compatible `starfive,jh7110s` only, and does not delete the node. The Linux VisionFive 2 board dtsi sets the node okay. The RV syslog on this day still logged GPIO62 as the Orange Pi RV Wi-Fi reset, so the bench board is the RV.
* **Why one driver:** the decoder is SoC IP. VF2 is the same JH7110. The Lite is the JH7110S, the same die at a lower CPU clock, and its product page claims the same H.264/H.265 decoder. VP9 and AV1 are not in the block.
* **RV work:** attach even when the node is disabled, the way `pwmdac_jh7110` does. Turn on the WAVE511 clocks and treat DMA as non-coherent from the first frame. Prove a local H.264 file, then a YouTube `avc1` stream. The posted Action Retro frame was software WebM.
* **Later:** VF2 should play that same file with no second driver. Lite must be checked for the node still existing, the VCE clock rate, and the non-coherent DMA path. The video driver must not touch GPIO62. On the Lite that pin is the USB switch.

## Wave511 probe driver, not a decoder yet

*2026-11-30. The armed image was booted on the Orange Pi RV. The chip answered. No frame was decoded.*

The boot log, in order: the read-only clock and reset dump, then `PMU VDEC power bit 3 is set`, then the six node clocks gated on, then resets 47, 48, 49, 50, and 53 released, then `product code 0x5110 expect 0x5110`, then `/dev/video/wave511/1` published. The parent clock word 69 was written and read back as `0x3`, so its gate bit did not stick. The product-code read still returned `0x5110`. Firmware was not loaded. `wave511_firmware_load()` is not linked into this image.

`src/add-ons/kernel/drivers/video/wave511_jh7110/` matches `starfive,vdec` and attaches when the node is disabled. It maps `0x130a0000` read-only. It does not touch GPIO.

Clocks and resets are raw SYSCRG words, same numbering as `pwmdac_jh7110` (PWMDAC_APB is 157 in that header). Wave511 clocks are words 70–73, plus parents 69, 75, and 76. Resets are 47–50, and vendor `rst_sram` is reset 53. The enable order that this boot ran is the VDEC power domain (PMU bit 3 at `0x17030000`), then clock 69 and the six clocks, then the five resets. That sequence is paraphrased in `WAVE511-LINUX.md`. Do not paste the Linux sources. DMA copies `DwmacDevice::_FlushPhys`, not the display alias `0x400000000`. The proof file, when a decode exists, is `/tmp/nf-vid/h264.mp4` (`avc1.42C01E`). Notes: `VIDEO.md`, `WAVE511-HAIKU-API.md`, `WAVE511-DMA.md`, `WAVE511-PROOF.md`, `WAVE511-FIRMWARE.md`, `WAVE511-LINUX.md`. The OpenMAX path names `chagall.bin` (949120 bytes). The StarFive `wave5` path requests `wave511_dec_fw.bin`. A 2026-11-28 VisionFive 2 report says a 952768-byte copy of that second name finished a stream that the 949120-byte file hung. `chagall.bin` and `LICENSE.txt` are on the laptop under `local-build/wave511-fw/` and are not in the running image. Do not commit the blob without `LICENSE.txt`.

## Wave511 firmware init and H.264 decode, polled, no IRQ — pending

*2026-12-03. Written and compiled; not yet run on hardware.*

* **Seen:** the November 30 firmware loader wrote only `CODE_BASE` and `CODE_SIZE` before `INIT_VPU`, wrote each remap page's control word after its addresses, and never checked `W5_RET_SUCCESS`. Linux `wave5_vpu_init()` also writes `CODE_PARAM`, `TEMP_BASE` (code buffer + 2 MiB), `TEMP_SIZE` (1 MiB), `HW_OPTION`, the backbone FIO words and `SEC_AXI_PARAM`, and writes the remap control word first.
* **Why it matters:** without a temp buffer the firmware may refuse or misbehave silently; a busy bit that clears does not by itself mean init succeeded.
* **Fix:** `firmware.cpp` now follows the wave5 order and register set (offsets taken under wave5's BSD-3-Clause option) and only marks the firmware running when `W5_RET_SUCCESS` is non-zero. `decode.cpp` adds a whole-stream H.264 decode (`CREATE_INSTANCE`, `INIT_SEQ`, `SET_FB` linear then compressed, `DEC_PIC`, `DESTROY_INSTANCE`) driven from an ioctl in the caller's thread, polling `W5_VPU_VPU_INT_STS` instead of installing a PLIC handler. Buffers are `B_32_BIT_CONTIGUOUS` areas flushed with SiFive Flush64 (the `DwmacDevice::_FlushPhys` stores) both before the VPU reads and before the CPU reads what it wrote. If an instance cannot be destroyed, its DMA areas are deliberately leaked rather than freed under a live DMA engine.
* **Proof to look for:** `wave511_h264_test` prints `MATCH` against `0xcda2a1b9`, FNV-1a 32 of frame 0 luma from ffmpeg's software decode of the 320x180 test clip (H.264 is bit-exact, so hardware must match). Notes: `WAVE511-DECODE.md`. Code: `src/add-ons/kernel/drivers/video/wave511_jh7110/decode.cpp`, `firmware.cpp`; `src/bin/wave511_h264_test/`.

## Wave511 firmware start at boot killed the SDIO Wi-Fi (Orange Pi RV, 2026-12-03)

* **Seen:** four boots of the test image that loaded `chagall.bin` inside the driver's attach. Each one timed out in INIT_VPU
  (`init still busy after 1000 ms`), and each one then lost the AP6256 Wi-Fi: `bwfm` found the SDIO card, but every CMD52 got
  a response error (`RINTSTS 0x6`) and attach failed. A full power-off did not help. The same image without the firmware load
  had working Wi-Fi.
* **Likely cause (not proven):** a half-started VCPU left out of reset making bus or DMA traffic.
* **Fix in the next image:** never start device firmware during boot. The load runs from an ioctl after the desktop is up, and
  a failed init puts the block back into reset right away. Other JH7110 ports should do the same with any co-processor
  firmware.
* **Also:** wired Ethernet (`dwmac`) works with a fixed address when no DHCP server is present:
  `ifconfig /dev/net/dwmac/0 10.42.0.2 netmask 255.255.255.0 up`.

## Orange Pi RV: wrong Wi-Fi password -> kernel panic (bwfm, 2026-12-03) — fix pending board test

* **Seen:** on the test-wave511-fw2-2026-12-03 image (the first boot in a while where the AP6256 attached), typing a wrong WPA
  password panicked the kernel. Serial showed nothing; no KDL text or syslog from that boot was saved, so the faulting
  instruction is **not known**. Not related to the Wave511 driver.
* **Most likely cause (from the code, not from a backtrace):** OpenBSD's bwfm and net80211 assume the kernel lock is held
  through a whole state change. On Haiku each firmware command waits for its reply with `tsleep()`, which drops Giant. So the
  ioctl path and the event task ran interleaved at every firmware command. A failed WPA join is the busiest case for this:
  the AP drops us (LINK down -> the task rescans), wpa_supplicant times out and leaves (`MLME_DEAUTH` -> ENETRESET ->
  `bwfm_stop()` + `bwfm_init()`), then the new password comes in as one more join, which is three ENETRESETs (NWID, WPAPSK,
  WPAPARMS), each one a stop + init. One thread freed every node and set INIT while the other was half-way through SCAN or
  AUTH and then finished it on the state that had just been torn down. Two BCDC control requests were also in flight at
  once (the firmware handles one; Linux brcmfmac uses a mutex). The resets also counted as "aborted scans", so a few
  retries could start the chip-restart thread, which had never run on hardware. That thread purged the tx queue without
  Giant and detached the chip while the ioctl or the task was still using it.
* **Fix:** a state gate in `dev/ic/bwfm.c` (`bwfm_state_lock()`/`bwfm_state_unlock()`). It is a sleeping flag under Giant,
  recursive for the thread that holds it, and taken by `bwfm_ioctl()`, `bwfm_task()` (events and async key commands),
  `bwfm_watchdog_task()` and the SDIO chip-restart thread. The SDIO bus thread never takes it, because it has to keep
  reading replies. While the gate is held, AUTH/ASSOC events go to the task instead of changing state on the bus thread,
  and the task now handles AUTH/ASSOC success itself. This also fixes a silent hang: an AUTH event that arrived before
  `ic_state` became AUTH was dropped, and the join never finished. A completed scan resets the aborted-scan counter, so a
  chip that is answering is not restarted. The restart thread (`dev/sdmmc/if_bwfm_sdio.c`) takes the gate before it sets
  `sc_restarting`, and purges the tx queue under Giant.
* **Missing evidence:** the KDL screen (photo) or `/var/log/syslog` (`bwfm: event ...` lines) from a panicking boot. If the
  panic comes back with this fix, those lines are needed.
* **Other ports:** any OpenBSD-net80211 driver on Haiku whose firmware commands sleep has the same problem: serialise the
  driver's entry points, because `tsleep()` does not keep the big lock.

## Orange Pi RV: no way to leave a Wi-Fi network, and no scan while associated (bwfm, 2026-12-04) — fix pending board test

* **Seen (test-next-2026-12-04, AP6256/BCM43456):** "I am unable to leave a network and then scan for available networks.
  There is no option to leave a network either." Joining, switching networks, wrong password then the right one, and
  disable/enable all worked. Serial during a switch: three `X -> INIT` lines, a few `bwfm: event 54` (BWFM_E_IF, 5 bytes of
  interface data, not a scan result) and two `bwfm: unexpected scan result (4)`, then `connect: join sent` and RUN.
* **Why, part 1 (UI):** Haiku has `BNetworkDevice::LeaveNetwork()` and `ifconfig <device> leave` (net_server ->
  wpa_supplicant -> `IEEE80211_IOC_MLME` DEAUTH -> empty NWID), but neither the Deskbar NetworkStatus menu nor the Network
  preferences offer it. Upstream Haiku has the same gap.
* **Why, part 2 (scanning):** with OpenBSD net80211 on Haiku a scan request (`IEEE80211_IOC_SCAN_REQ`) is a no-op in the
  wlan glue (`ieee80211_haiku.cpp`); it only reports whether the device happens to be in SCAN. Intel drivers rescan via
  their background-scan hook, but OpenBSD's bwfm has none. So once associated the node table is never refreshed, while the
  glue ages nodes out whenever results are read (`ieee80211_clean_inactive_nodes()`, 10 raises at >= 5 s): after about a
  minute the menus show only the current network, or nothing. Also, while joining (or failing to join) a named network,
  bwfm's escan asks only for that SSID (directed probe), and the firmware then reports only that network, so every other
  network vanished from the menus.
* **"unexpected scan result (4)" is (normally) harmless:** status 4 = BWFM_E_STATUS_ABORT. A join is three ENETRESETs
  (NWID, WPAPSK, WPAPARMS), each a `bwfm_stop()` + `bwfm_init()`; every stop aborts the escan the previous init started.
  The event task waits on the state gate meanwhile, so it sees those aborts only after the last init's scan is running
  (`ic_state` is SCAN again, not INIT, so the OpenBSD "abort after SCAN -> INIT" check doesn't match). The last scan then
  completes and the join goes on, as in the log. But if an abort ever *was* for the current scan, nothing restarted it and
  net80211 stayed in SCAN for good.
* **Fix:**
  * `src/apps/networkstatus/NetworkStatusView.cpp`: "Disconnect from wireless network" in the Deskbar menu when associated
    (`LeaveNetwork()`), and a scan request each time the menu opens.
  * `src/preferences/network/InterfaceView.{cpp,h}`: a "Disconnect" button for an associated wireless device; also asks
    for a scan every 30 s while networks are listed (before: only when the list was empty).
  * `src/libs/compat/openbsd_wlan/net80211/ieee80211_haiku.cpp`: `IEEE80211_IOC_SCAN_REQ` in RUN passes `SIOCS80211SCAN` to
    the driver (net80211 itself ignores it, so other OpenBSD drivers are unchanged).
  * `broadcomfullmac/dev/ic/bwfm.c`: `bwfm_list_scan()` handles `SIOCS80211SCAN` in RUN: a wildcard firmware escan
    without leaving the network, with `IEEE80211_F_BGSCAN` set so net80211 keeps the RSN IEs of the results; at most one per
    5 s, not during a WPA handshake; nodes are not freed first (the glue reads one node per ioctl); the end of that scan only
    clears the flag (no `ieee80211_end_scan()`, whose background path would roam). Escan requests with a wanted SSID also
    carry the wildcard SSID (as Linux brcmfmac gets from cfg80211). A scan watchdog (`bwfm_scan_watchdog()`, called from the
    SDIO poll thread in `dev/sdmmc/if_bwfm_sdio.c`) restarts a scan still running after 20 s and drops a stale list-scan flag.
* **Not changed:** after a leave the NWID is empty, so OpenBSD net80211 would join an *open* network on its own if one is in
  range (its normal "-nwid" behaviour; WPA networks are never joined without a password).
* **Reusable:** any OpenBSD-net80211 driver on Haiku without a bgscan hook needs a way to scan in RUN, or its network list
  empties a minute after associating; FullMAC firmware can scan while associated (Linux does it for every user scan).

## Wave511 mid-stream stall = firmware task buffer used linearly (2026-12-03) — cause and fix confirmed

* **Seen:** H.264 decode stops with one DEC_PIC queued but never started, at a point that fits "bitstream bytes + ~3 bytes per
  macroblock per picture ≈ free task-buffer space". A high-water scan shows the firmware writing the task buffer straight
  through and never reusing it; the param regions are never touched. Doubling the task buffer doubles the clip length that
  decodes (clean 1080p: 300/300 at 174 fps).
* **Not the cause:** cache flushing, bitstream ring layout/size, frame-buffer display flags, report queue, work buffer size.
* **Resolved:** the layout constants, see the next entry (vendor-SDK layout, confirmed on hardware).

## Wave511: chagall.bin needs the vendor-SDK task-buffer layout (2026-12-03) — confirmed

* **Seen:** H.264 decode on the Orange Pi RV stopped mid-stream (DEC_PIC queued, never started) once the firmware had
  written ~9.3 MB into a 15.5 MB task buffer. A high-water scan showed linear writes, no reuse; a 2x buffer doubled the run.
* **Why (confirmed on hardware, image test-wave511-cq4-2026-12-03):** `chagall.bin` is the StarFive vendor-SDK firmware (soft_3rdpart wave511: VLC_BUF_NUM 3,
  COMMAND_QUEUE_DEPTH 4). We used the Linux wave5 values (2, 2), which go with `wave511_dec_fw.bin`.
* **Fix:** task buffer vlc*3 + param*4 and CQ depth 4 (`decode.cpp`, ioctl v5). Any port pairing a Wave5 firmware blob with
  a driver must take the layout constants from the SDK that ships that blob.
* **Result:** long clips decode to the end: 1080p clean 10 s 300/300, 1080p Baseline 168.5 fps, High 152 fps, 720p
  ~290-304 fps, every first frame byte-exact with ffmpeg; `--linux-layout` (2/2) still stalls (control). Board log:
  `~/beacon/serial-logs/wave511-cq4-boot-2026-12-03/experiments.txt`. The streaming API (ioctl v6) uses the same layout.

### FFmpeg wrapper decoder with a software fallback aborts at decode.c:564 (fixed 2026-12-04)
- **Symptom:** Netfarer's `h264_wave511` wrapper (FFmpeg 4.3) called `abort()` as soon as its internal software h264 context returned a frame: `Assertion (frame->private_ref && ...sizeof(FrameDecodeData)) || !(avctx->codec->capabilities & AV_CODEC_CAP_DR1) failed at libavcodec/decode.c:564`.
- **Cause:** the outer codec sets `AV_CODEC_CAP_DR1`, so FFmpeg expects every frame it returns to carry per-frame decode data. Frames from the inner context's `avcodec_receive_frame()` have already had theirs freed. Hardware frames were fine because they come from `ff_get_buffer()`, which attaches it.
- **Fix:** call `ff_attach_decode_data(frame)` on every frame passed up from the inner context.

## Wave511 copy-out: 2 ms per MB from per-line Flush64 + a plain kernel memcpy, and a double copy in ffmpeg (2026-12-04) — v7 built, board split pending
* **Seen:** `STREAM_GET_FRAME` cost 6.1-6.6 ms per 1080p I420 frame (about 2.1 ms/MB at every size), while the VPU decodes at 157-199 fps. Through the ffmpeg wrapper the picture was copied a second time (bounce buffer -> `AVFrame`), so 1080p played at 70-75 fps.
* **Facts (from the source):** the DMA frame buffers are ordinary cached areas (not uncached). Each copy-out did one Flush64 store + `fence iorw` per 64-byte line of the whole buffer, then read every line from DRAM (455 us/MiB after a flush, v2 self-test). On riscv64, kernel `user_memcpy()` is setjmp + `generic_memcpy.c`, an 8-byte load/store loop with no unrolling, so a load miss stalls the in-order U74 on every line. (Since 2026-12-04 pending: the kernel uses the unrolled, alignment-safe `beacon_string_riscv64.h` copy instead; see the libroot `memcpy` entry.) A kernel add-on can use `user_access()` from `<arch/user_memory.h>`, because the kernel exports `setjmp`/`longjmp`.
* **Changed (ioctl v7):** flush only the cropped rows that get copied. Copy with an unrolled 64-byte loop plus a load 256 bytes ahead, inside one `user_access()` per plane. Added `WAVE511_STREAM_GET_FRAME_PLANES`, which copies straight into the caller's planes and strides, so ffmpeg wrapper v3 writes into Firefox's `get_buffer2` texture with one copy and no bounce buffer. `flush_usecs` splits the flush from the copy. Test switches: `--one-fence` and `--plain-copy`.
* **Reusable:** (1) For a big device-to-user copy on this SoC, flush only the range you read. Use an unrolled copy, not `user_memcpy`. Let the caller pass strides so userland needs no bounce buffer. (2) Versioned ioctls can stay compatible by buffer length: `GET_INFO` with the old 16-byte struct reports version 6, so clients that test `version == 6` keep working against a v7 driver.
* **Pending:** board numbers for Flush64 vs copy, and whether one fence per walk is safe (`board_v7.sh` in `~/beacon/local-build/ffmpeg-wave511_v3/tools/`).

## DC8200 overlay plane for video, and the real cost of the uncached frame buffer (2026-12-04) — pending (stage 1 built, not run)
* **Seen:** Netfarer shows 3-7 fps with hardware H.264 decode at ~5 % CPU. Drawing is the bottleneck: YUV->RGB, composite, app_server's back buffer, and `_CopyBackToFront` into a front buffer that, since rv61, is the **uncached** DDR alias. Every screen byte is an uncached store. The old 20 Hz ccache flusher thread no longer runs (`frame buffer is uncached, no flusher needed`).
* **Facts (StarFive Linux vs_dc_hw.c, board logs):** the JH7110 DC8200 is revision 0x5720 (6 layers). Overlay 0 at offset +0 (0x1540 config, 0x15c0/0x1840/0x1880 addresses, 0x17c0 size, 0x1640/0x1680 position) is on display 0 (HDMI), scales 1/3x..10x, and reads NV12, I420 (YV12 code), YUYV and RGB directly. Registers latch at vsync inside a bracket: 0x2518 bit0 hold, layer "valid" bit (0x1540 bit31 / 0x1cc0 bit12). Addresses are 32-bit (buffers below 4 GiB). The DC does not snoop the L2: Flush64 the picture first, and program the memory-port address, never the alias. The colour keys are source keys, so Haiku's destination-key overlay model needs a z swap (overlay z0, primary z1 with key transparency).
* **Changed:** new stage-1 test driver `src/add-ons/kernel/drivers/graphics/dc8200_overlay` (GPL-2.0, publishes `misc/dc8200_overlay`) and `src/bin/dc8200_overlay_test`, which shows a static picture, optionally scaled or keyed, and benchmarks uncached-alias writes vs cached+Flush64. Design and register map: `docs/beacon/DC8200-OVERLAY.md`.
* **Reusable:** any Haiku-family port on JH7110 (Renku, air/OS) can lift the register map and commit order. Wave511 linear frames are already DMA-contiguous below 4 GiB, so they can be scanned out with zero copy once the strides are 32-byte aligned.

### A Haiku shared library without a `.comment` section fails to load its dependencies (confirmed 2026-12-04)
- **Symptom:** a rebuilt Netfarer `libxul.so` would not load: `runtime_loader: ... Could not find .comment section`, `Failed to get gcc version`, then `Cannot open file libbe.so`, although libbe.so was in place and the old libxul (same NEEDED list) loaded fine.
- **Cause:** Haiku's runtime_loader reads the compiler version from `.comment` to pick the ABI library search paths. The new link had no `.comment` (stripped or never emitted), so the loader searched the wrong paths.
- **Fix:** add a `.comment` holding `GCC: (GNU) <version>`, e.g. `objcopy --add-section .comment=comment.bin --set-section-flags .comment=noload,readonly`, or make sure the link keeps it.

- **Root cause found (2026-12-04, nf-perf_v1):** the link does emit `.comment` (`Linker: LLD`, `GCC: (GNU) 13.3.0`, rustc, clang); `llvm-strip --strip-all` removes it. Strip with `llvm-strip --strip-all --keep-section=.comment` and nothing has to be added back.

### Netfarer: SpiderMonkey's riscv64 JIT saw no Zba/Zbb on Haiku (2026-12-04) — pending (built, not yet run on a board)
- **Seen:** the JIT is compiled in (`JS_CODEGEN_RISCV64`) and runs, but `ComputeRVExtensions()` in `js/src/jit/riscv64/Architecture-riscv64.cpp` only asks Linux `riscv_hwprobe`; on Haiku it returned nothing, so JIT code used plain RV64G although the JH7110 U74 has Zba and Zbb (OpenSBI `Base ISA: rv64imafdcbx`, U-Boot `rv64imacu_zba_zbb`).
- **Cause:** Haiku has no hwprobe, and user mode cannot read `misa`.
- **Fix:** probe once at JIT init with one instruction per extension (`sh1add`, `min`, `bset`, `czero.eqz`) under a temporary SIGILL handler + `sigsetjmp`. The riscv64 Haiku kernel (`arch_int.cpp` `SendSignal`) delivers SIGILL straight to an installed handler. `RISCV_EXT=rv64g` turns the extensions off again; `NETFARER_JIT_INFO=1` prints what was found.
- **Reusable:** any Haiku-family riscv64 port running SpiderMonkey (or another JIT) can use the same probe.

### Netfarer: quitting from outside crashed the parent with "You need to have a valid app_server connection first!" (2026-12-04) — pending (built, not yet run on a board)
- **Seen:** `quit application/x-vnd.Mozilla-Firefox` while YouTube loaded: debug_server stops the parent MainThread with that message.
- **Cause:** `HaikuApplication::QuitRequested()` returned true once `nsAppShell::Run()` had returned. Gecko only then closes windows, deletes BBitmaps and stops the compositor, but the BApplication (and its app_server link) was already gone.
- **Fix:** `QuitRequested()` now only asks Gecko to quit and returns false. Gecko ends the BApplication itself at the very end (`nsWidgetHaikuModuleDtor()` -> `HaikuApplication::Shutdown()`, which posts `_QUIT_` and never comes back through `QuitRequested()`). File: `widget/haiku/HaikuApplication.cpp`.

### JH7110 DC8200 overlay plane 0 shows YUV directly (confirmed 2026-12-04)
- `dc8200_overlay` (stage 1) displayed XRGB, NV12, I420 and YUY2 test bars and a 2x scaled picture correctly on the Orange Pi RV over HDMI; hiding restores every register. See docs/beacon/DC8200-OVERLAY.md.
- Measured on the board: writes to the uncached frame-buffer alias run at 741 MiB/s, faster than cached writes plus Flush64 (about 500 MiB/s combined), so the uncached frame buffer is the right choice; Flush64 costs 60.5 ns per 64-byte line.

### DC8200 destination colour keying works with a key RANGE; streaming video on overlay 0 (confirmed 2026-12-04)
- **Seen:** the stage-1 `show --keyed` test showed the bars only inside the key-coloured window, with the desktop intact (user confirmed on HDMI). Swapping the z order (overlay at z 0, primary at z 1 with source-key transparency, primary format forced to XRGB) gives Haiku's destination-key model on this source-key hardware.
- **Use:** the key registers 0x1508/0x1510 take a per-channel range. Netfarer fills the video rect with (16, 0, 16) and keys (1..16, 0, 1..16). That range also matches the key darkened by a translucent black overlay (player control gradients), but not pure black, so black windows over the video stay opaque. Set the background colour 0x1528 (U-Boot leaves 0xdeadbeef light blue) to black while keyed, so a stray key-range pixel outside the overlay shows black.
- **Streaming (driver version 2):** buffers come from one contiguous pool mapped through the uncached alias as a cloneable area. The client writes the frame with 64-bit stores (no flush), and FLIP swaps the address inside the 0x2518 hold bracket. The pool is never freed while a clone may exist, because a stale clone would otherwise write into reused RAM. Files: `src/add-ons/kernel/drivers/graphics/dc8200_overlay/`, Netfarer `gfx/webrender_bindings/HaikuVideoOverlay.cpp`. Board (1.5 GHz): `dc8200_overlay_test stream` 720p at 30 fps copies a frame in 3.4 ms (10% of one core), 1080p at 60 fps in 8.0 ms, flip 5-20 us. Moving and scaled planes were smooth with no tearing (user). Netfarer showed a 720p video on the overlay with the right placement and colours.
- **Gotcha (Netfarer):** WebRender reports the video rect in the `StartCompositing` dirty rects on every new picture. Unless that rect is dropped while the video is on the overlay, the window is repainted with the key every frame (21 ms present, app_server 14%). Dropping it brought presents from 27/s to 2/s.

## Storage / boot volume

### The SD image's boot volume never grew past 1.4 GiB; it now fills the card (2026-12-04) — pending (host-tested, not yet on a board)
* **Seen:** on a 32 GB card the BFS system partition stayed at 1.4 GiB, about 30 GB unused; the Orange Pi RV ran out of space installing libxul.
* **Why:** the SD image (build/jam/images/MMCImage) is written as is: MBR with EFI FAT (entry 1), BFS (entry 2) and the VisionFive 2 FAT (entry 3) physically *after* BFS, so nothing could grow. Nothing in Haiku grows a boot volume either, and the obvious tools do not work on a mounted one:
  * `resizefs` goes through `BPartition::Resize()`, which insists on resizing the content, and the BFS disk system offers no resize (`bfs_resize()` is `#if 0`).
  * The BFS back-door ioctl `BFS_IOCTL_RESIZE` (ResizeVisitor) can run on a mounted volume, but growing moves whatever sits behind the bigger bitmap (on our image: the index directory at block 4141) and changes inode IDs under live vnodes (the needed `change_vnode_id()` does not exist), and `Volume::ResizeBlockCache()` deletes and recreates the block cache while other threads may use it. Not safe on a running system.
  * After the disk device manager resizes a partition (`KPartition::SetSize()`), devfs keeps the size the partition node was published with (`devfs.cpp` `partition->info.size`), so a mounted volume cannot use the new space before a reboot anyway.
* **Fix (two steps, no data ever moves):**
  1. Image: the VF2 FAT keeps table entry 3 but sits *before* BFS (33 MiB), BFS is last at 65 MiB (1 MiB aligned) — `MMCImage`. The BFS volume is made with a new `grow_reserve <MiB>` initialize parameter (`HAIKU_IMAGE_GROW_RESERVE`, 262144 = 256 GiB on riscv64): the log starts after room for a 256 GiB bitmap (16 MiB). Everything up to the log end is reserved, so the format stays plain BFS — the log simply does not start right after the bitmap, which BFS always allowed.
  2. First boot: `beacon_growfs` (launch_daemon job) grows only MBR entry 2 to the card end via `_kern_resize_partition()` with the content size unchanged. On the next mount the BFS add-on (`Volume::_GrowToDevice()`, before the block cache/journal/allocator exist) writes zeroed bitmap blocks into the reserved gap and then commits the new size with one super block write. Volumes without the gap (every normal BFS volume) are never touched.
* **Tested on the laptop:** the real BFS code (bfs_shell) grows 1400 MiB -> 29800 MiB, checkfs clean before/after, 2 GB written past the old end and read back intact, a garbage-filled gap is ignored by the old volume and zeroed by the grow, second mount is a no-op, plain volumes untouched, cap at the reserve; whole-image chain test (new layout, MBR entry 2 grown by the tool's math, BFS grown at mount, EFI and VF2 FAT byte-identical). Tests: `src/tests/add-ons/kernel/file_systems/bfs/beacon_grow/`.
* **Also worth knowing:** BFS initialize parameters are driver-settings text: `"block_size 2048 grow_reserve 1"` is ONE parameter with three values; separate parameters with `;` or a newline.
* **Files:** `src/add-ons/kernel/file_systems/bfs/Volume.cpp` (`Initialize()`, `_GrowToDevice()`), `bfs_disk_system.cpp`, `src/bin/beacon_growfs.cpp`, `src/bin/beacon_growfs_math.h`, `build/jam/images/MMCImage`, `build/scripts/build_haiku_image`, `data/launch/system`, `data/launch/user`. How-to and recovery: `docs/beacon/FILL-CARD.md`.

### Fill-card step 2 never happened after an unclean shutdown: BFS skipped the grow when the log was dirty (2026-12-04) — pending (host-tested; fix not yet on a board)
* **Seen (Orange Pi RV, 32 GB card, test image test-wifi-scan-2026-12-04):** step 1 worked (`beacon_growfs.log`: `decision: resize`, MBR entry 2 = 60581888 sectors, `/dev/disk/mmc/0/1` 31017926656 bytes), but after the restart the volume was still 1.4 GiB, the state stayed `restart-pending` and the syslog had no `growing volume` line. Earlier the same day the 0.5.2 release and respin2 cards grew fine (serial log: `bfs: growing volume "System Disk" from 716800 to 15145472 blocks`).
* **Why:** the boot that grew the partition did not end cleanly: the serial log shows the Wi-Fi driver hanging on SDIO timeouts (`bwfm: SDIO ... Operation timed out`) and then a board reset, with no unmount. On the next boot the kernel saw the big partition (`partition 2 ... size 31017926656, content size 1468006400`) but BFS printed `Replay log, disk was not correctly unmounted...`. `Volume::_GrowToDevice()` runs before the journal exists and returns at once when `log_start != log_end` (a dirty log must be replayed with the old layout), silently, and `Mount()` never tried again after `Journal::ReplayLog()`. So every boot after an unclean shutdown skipped the grow; a board that never shuts down cleanly never grows. The loader splash, the panel cache and the CPU boost were not involved (the BFS code is unchanged since v0.5.2; the loader passes only the partition offset, not its size).
* **Fix:** `Volume::Mount()` remembers whether the log was dirty; after a successful replay (the log is clean then) it deletes the journal and the block cache, calls `_GrowToDevice()` again and recreates the cache (with the new block count) and the journal, all before the block allocator and the root node exist, so nothing else uses the volume. `_GrowToDevice()` now logs `bfs: grow: log not clean, growing after the replay`, and Mount logs `bfs: grow: done after replaying the log`. Cards already in this state (partition grown, volume not) fix themselves on the next boot with the new kernel, clean shutdown or not.
* **Tested on the laptop:** `run_host_test.sh` section 9 copies an image while `bfs_shell` is writing until the copy has a dirty log, enlarges it to 8000 MiB and mounts it: log replayed, volume grown, checkfs clean. All earlier sections still pass.
* **Correction (2026-12-04):** the "restart" in the Seen/Why points above was the user pulling the power (they never use software restart; restart hangs on these boards, see "Restart hangs"). The SDIO timeouts just before the reset in the serial log are the Wi-Fi chip losing power during the unplug, not a shutdown hang. The fix is unchanged and still right: an unplug leaves the BFS log dirty just the same, and growing after the replay covers it.
* **Also worth knowing:** any "do X at mount before the journal" code in BFS must handle a dirty log; boards are often switched off by pulling the power.
* **Files:** `src/add-ons/kernel/file_systems/bfs/Volume.cpp` (`Mount()`, `_GrowToDevice()`), `src/tests/add-ons/kernel/file_systems/bfs/beacon_grow/run_host_test.sh`.

## Image build / release

### Keys baked into an image were refused by sshd: files kept the build host's 0664 mode (2026-12-04) — pending (fix built into 0.5.2, not yet run on a board)
* **Seen:** on test images that carry `home/config/settings/ssh/authorized_keys` (git-ignored UserBuildConfig), sshd refused the key; on the board `ls -l` showed the file `-rw-rw-r--` (test-wave511-fw2-2026-12-03).
* **Why:** `build/scripts/build_haiku_image` copies files into the BFS image with `fs_shell cp`, which keeps the mode of the source file on the build host. With the usual umask 002 that is 0664. OpenSSH runs with `StrictModes yes` and ignores an `authorized_keys` that the group can write (and checks its folder too). Folders made by the image builder are 0755, so only files are affected.
* **Fix:** after "Populating image", `build_haiku_image` gives `home/config/settings/ssh` mode 0700 and `authorized_keys`, `authorized_keys2`, `config`, `known_hosts` and `id_rsa`/`id_ecdsa`/`id_ed25519` mode 0600, if that folder is in the image (`fs_shell chmod`; it fails silently when the folder is absent, so release images without a key are unchanged). Other Haiku-family projects that bake keys or other secrets into images should chmod them the same way: `fs_shell` has `chmod` (not recursive).
* **Files:** `build/scripts/build_haiku_image`.

### Wave511 firmware ships as its own package, like the AIC8800 firmware (2026-12-04) — pending (built, package path not yet run on a board)
* **What:** `chagall.bin` (Chips&Media Wave511, from starfive-tech/soft_3rdpart) may be redistributed in binary form with its licence text (conditions 1-2; no reverse engineering, condition 3). Beacon 0.5.2 ships it unmodified in `wave511_firmware.hpkg` (`build/jam/packages/Wave511Firmware`, `src/data/package_infos/any/wave511_firmware`), installed at `/boot/system/data/firmware/wave511/` with `LICENSE.txt` and `PROVENANCE`, and the licence also in `/boot/system/data/licenses/`. The blob is not in the repository: the package is built only when `BEACON_WAVE511_FIRMWARE_DIR` points at a folder holding `chagall.bin` and `LICENSE.txt` (same pattern as `BEACON_AIC8800_FIRMWARE_DIR`).
* **Driver:** `WAVE511_LOAD_FIRMWARE` now takes the first `chagall.bin` found in `/boot/system/data/firmware/wave511/`, `/boot/system/non-packaged/data/firmware/wave511/`, then `/boot/home/` (the old test location) — `wave511_firmware_find_chagall()` in `firmware.cpp`.
* **Files:** the ones above, `src/add-ons/kernel/drivers/video/wave511_jh7110/{firmware.cpp,firmware.h,kernel_interface.cpp,README.md}`, `data/beacon/wave511_firmware/PROVENANCE`, `build/jam/HaikuPackages`, `build/jam/images/HaikuImage`.

## JH7110: CPU ran at 1.0 GHz (Linux runs it at 1.5 GHz)

*Pending (test image test-cpufreq-2026-12-04, not yet flashed).* Measured
2026-12-04 with a cycle-counter tool: the Orange Pi RV's U74 cores ran at
1.000 GHz under Beacon, 1.5 GHz under StarFive's Debian. Cause: the board
firmware (StarFive / Orange Pi U-Boot 2021.10 SPL) leaves PLL0 at its
1.0 GHz reset value (24 MHz x 125 / 3) with cpu_root = PLL0 and cpu_core /1.
Linux raises it itself: mainline `jh7110-common.dtsi` has
`assigned-clock-rates` cpu_core 500 MHz then PLL0 1.5 GHz, the sys CRG driver
moves cpu_root to the oscillator while PLL0 changes (PLL0 rate notifier), and
cpufreq-dt then takes the 1.5 GHz OPP after raising vdd_cpu. Numbers:
`jh7110.dtsi` OPPs 375/500/750 MHz at 0.80 V and 1.5 GHz at 1.04 V;
VisionFive 2 Lite (JH7110S, `jh7110-starfive-visionfive-2-lite.dtsi`)
312.5/417/625 MHz at 0.80 V and 1.25 GHz at 1.00 V. vdd_cpu is AXP15060
DCDC2 (I2C5, address 0x36; register 0x14, 0.5-1.2 V in 10 mV steps, then
20 mV steps to 1.54 V). StarFive's U-Boot reads a per-chip binning word from
OTP offset 0x7fc (0xef0 = 1.02 V, 0xfff/default = 1.04 V, 0xff0 = 1.06 V,
0x8f0 = 1.00 V, which it treats as a 1.25 GHz part) and patches the 1.5 GHz
OPP voltage. The DT that U-Boot's `bootefi` hands to Beacon has no OPP table.
Other PLL0 children: perh_root (if muxed to PLL0), wave511_vce,
qspi_ref_src, usb_125m, gmac_src, gmac0/1_gtxclk, gclk0 (via pll0_div2).

Fix: `src/system/boot/platform/efi/arch/riscv64/arch_jh7110_cpufreq.cpp`
(MIT, own code) runs once in the EFI loader before ExitBootServices (so the
display snapshot/replay keeps the new values): checks PLL0 is the 1.0 GHz
integer setting, finds the AXP15060 under I2C5 in the DT, reads the OTP
binning, raises DCDC2 first (5 ms settle, read back), scales up the PLL0
children dividers so no peripheral clock rises, moves cpu_root to the
oscillator, reprograms PLL0 (1.5 GHz = 125/2; 1.25 GHz = 625/12 on the
JH7110S or a 1.00 V-binned chip), waits 1 ms, moves cpu_root back. Any error
before the PLL step keeps 1.0 GHz. Log lines "JH7110 cpufreq: before/after"
with measured clock and voltage are in the syslog; the kernel reports the
new clock (`arch_args.cpuFrequency`, `sysinfo -cpu`). Opt out: safe mode
menu "Keep CPU at firmware clock" or `beacon_no_cpu_boost true` in
`~/config/settings/kernel/drivers/kernel`. Side effect to watch: the loader
leaves the I2C5 clock on and out of reset (U-Boot had gated it: "clk
u5_dw_i2c_clk_* already disabled"); this may also matter for the open
"pmic_ops: cannot read pmic power register" restart hang, which needs I2C5.
(It turned out not to matter: U-Boot's ExitBootServices resets I2C5 and the
display replay releases it, see "Restart hangs"; the restart fix is in the
kernel.)

First board run (test-next-2026-12-04, Orange Pi RV): the fallback worked
(stayed at 1 GHz) but the PMIC read failed with "I2C5 read timed out
(status 0xa7)". Cause: the JH7110's DesignWare I2C5 is built with
IC_EMPTYFIFO_HOLD_MASTER_EN. When the TX FIFO runs empty the master holds
SCL low (IC_STATUS 0xa7 = ACTIVITY | TFNF | TFE | MST_ACTIVITY |
MST_HOLD_TX_FIFO_EMPTY) and waits for a command with the STOP bit
(IC_DATA_CMD bit 9). The data byte had already arrived; only the
wait-for-idle step timed out. Fix (test-cpufreq2-2026-12-04): STOP on the
last command of each transfer (as U-Boot's designware_i2c.c does), clear
STOP_DET, and on any error abort and disable the controller so the bus is
released. That run also read the OTP binning word as 0xfffffff0;
StarFive's U-Boot masks it to 0xff0, which it maps to 1.06 V.

Opt-in for 1.5 GHz on the JH7110S (added 2026-12-04, *pending*, not yet run
on a VisionFive 2 Lite): `beacon_jh7110s_allow_1500 true` (same settings file,
or the boot menu safe-mode item "JH7110S: allow 1.5 GHz (at own risk)") makes
the JH7110S, and JH7110 chips with the 1.25 GHz binning word 0x8f0, use the
JH7110's 1.5 GHz preset (125/2) at the JH7110 1.5 GHz voltage: 1.04 V, or the
chip's binned 1.02 V (0xef0) / 1.06 V (0xff0); a 0x8f0 binning (1.00 V) is
for 1.25 GHz, so it gets 1.04 V. Off by default; the loader logs
"JH7110 cpufreq: JH7110S running above its 1.25 GHz rating by user opt-in".
**At your own risk: above the chip's rating, may be unstable, runs warmer.**
Safe mode and `beacon_no_cpu_boost` still win. JH7110 boards are unchanged.
User-facing how-to: `docs/beacon/CPU-CLOCK.md`.

## Boot splash

### The boot splash window is drawn by app_server's own decorator, offscreen (2026-12-04) — pending (compiled and linked for riscv64, not yet run on a board)
* **Wanted:** the boot splash panel should look exactly like a Beacon window ("System Starting" in the user's decorator, tab colour and title font), but the boot loader cannot render fonts or read app_server settings.
* **Found:** app_server's decorators can be run outside app_server. They only need a `DrawingEngine`, a `DesktopSettings` and a font manager: `BitmapDrawingEngine` (already used by `DefaultDecorator` for its button bitmaps) draws into a heap bitmap with no screen, and `GlobalFontManager` works in any process as an un-run `BLooper` (it stays locked by the creating thread; fonts are scanned on demand). The decorators never call into `Desktop`, so a forward declaration is enough; Stack & Tile's `SATDecorator` (base of the built-in Default and of BeDecorator) only adds a drag highlight, so a 10-line shim replaces it. The only other app_server code the drawing libraries pull in is picture clipping (`Canvas`, `ServerPicture`) and client shared memory (`ClientMemory`), which are stubbed. A real `BWindow` read back with `BScreen::GetBitmap()` would have to be visible on screen.
* **Also worth knowing:** the two decorator add-ons export the same `instantiate_decor_addon`; to link both into one program, rename it per object (`ObjectDefines ... : instantiate_decor_addon=...`). `libpainter.a` needs `drawing_support.cpp` from `libasdrawing.a`, which is linked before it; compile that file into the program (or repeat the library). Titled-window tabs use the **bold** font setting, not the plain one (`TabDecorator::_UpdateFont()`).
* **Files:** `src/bin/beacon_splash_render/` (README.md there), `data/launch/user` (`beacon-splash-render`), contract and loader side in `docs/beacon/SPLASH.md`.

### The boot loader can show a userland-rendered window: panel cache + kernel_args field (2026-12-04) — pending (host-tested, not yet on a board)
* **Wanted:** a boot splash that looks like a real window in the user's own tab colour and UI font, although the loader cannot read app_server settings or render fonts.
* **How:** userland renders the window once and stores it as `/boot/system/settings/beacon/splash/panel.bsp` (32-byte "BSPL" header + BGRA rows). The loader reads it after the boot volume is registered as `/boot` (`platform_switch_to_logo()` runs then, also on the riscv64 deferred path), checks it strictly, converts it to 24 bit and blits it with the existing blitters (32/24/16/15 bit). Any failure means the built-in panel. Checks and pixel steps are header-only (`headers/private/kernel/boot/beacon_splash_panel.h`) so a host test runs exactly the same code (`src/tests/system/boot/beacon_splash/`).
* **Opaque icons on a new background:** the built-in stage icons are opaque pictures on the desktop colour. Instead of colour keys in the kernel blitter, the loader moves near-desktop-colour pixels (background, ghost, shadows) onto the panel pixel underneath, once, in the icon buffer it hands to the kernel. The kernel's plain column copies then blend in.
* **kernel_args without breaking old kernels:** new last field `boot_splash_panel` (geometry only, 32 bytes via `kernel_args_malloc()`). The loader sends the bigger `kernel_args_size` only when it actually drew a cached panel, otherwise Haiku's two old sizes (`kernel_args_size_v1`, `kernel_args_size_v1_ucode`), so booting an older kernel keeps working unless a cache is present. Old kernels refuse unknown sizes ("Version mismatch"); pick "show debug output" in the boot menu (no splash, no cache) to boot one anyway.
* **Reusable:** any Haiku-family loader can show userland-made boot art the same way; the size-gated field is a pattern for adding kernel_args data without locking out older kernels.
* **riscv64 deferred path, no new gap (2026-12-04):** the cache is read in `beacon_prepare_deferred_splash()` while the RISC-V screen is still up (efi/video.cpp no longer calls GOP.SetMode for the current mode, so nothing blanks it). With a valid cache the built-in logo is not decompressed at all, so loader work before the splash grows by the file read only (minus ~0.6 MB of inflate). `video_draw_deferred_splash()` now fills the desktop colour *around* the panel and icon row instead of under them, so the centre of the RISC-V screen is never blanked before the panel lands (same lesson as the RISC-V-screen tear).
* **Files:** `src/system/boot/platform/generic/video_splash.cpp`, `headers/private/kernel/boot/{beacon_splash_panel.h,kernel_args.h}`, `src/system/boot/loader/main.cpp`, `src/system/kernel/{main.cpp,boot_splash.cpp}`, `headers/private/kernel/boot_splash.h`, `src/system/boot/platform/{efi/start.cpp,riscv/start.cpp,bios_ia32/long.cpp}`, `data/artwork/beacon/splash_v1/src/{make_splash.py,flat_tab.py}`. Design: `docs/beacon/SPLASH.md`.

## Desktop / launch_daemon

### No tray icons on first boot: launch_daemon only ever handled the first job waiting on a service (2026-12-04) — cause confirmed on the board, fix pending
* **Seen (Orange Pi RV, 0.5.2 and respin2):** on first boot Deskbar had no sound or network icons. `launch_roster log --user` showed "Skipped job beacon-fill-card-notice" **twice** and nothing at all for `first-login` (the upstream job that adds the tray replicants); `launch_roster start first-login` by hand worked and the icons appeared.
* **Why:** both jobs `requires x-vnd.Be-TSKB` (Deskbar). When the desktop target starts, Deskbar's event (`initial_volumes_mounted`) has not fired yet, so `_CanLaunchJobRequirements()` adds each job to Deskbar's pending list. When Deskbar launches, `LaunchDaemon::_LaunchJob()` walks that list; for each job it launched (or skipped) it does `index--; count--` "to remove the job from the pending list", but never removes the entry. So the next turn handles entry 0 again: with pending = {beacon-fill-card-notice, first-login}, the skipped notice job was handled twice and the loop ended before first-login. This hits any service with two or more pending requirers (jobs are kept sorted by name, so a Beacon job named before `first-login` was enough). Upstream Haiku has the same code; it only stayed hidden because stock Haiku has one job requiring Deskbar.
* **Fix:** `job->Pending().Remove(index)` before `index--; count--` (`src/servers/launch/LaunchDaemon.cpp`). Belt and braces: the Beacon jobs `beacon-fill-card-notice` and `beacon-splash-render` no longer `require` Deskbar (`data/launch/user`); `beacon_growfs --notify` (`src/bin/beacon_growfs.cpp`, only when a restart is pending) and `beacon_splash_render --watch` (`src/bin/beacon_splash_render/beacon_splash_render.cpp`) run `waitfor -m application/x-vnd.Be-TSKB` themselves. `data/system/boot/first_login/default_deskbar_items.sh` keeps its earlier `waitfor` + `sleep 3` (harmless).
* **Reusable:** in a Haiku launch file, don't let more than one job wait on the same service until this is fixed in your launch_daemon; or wait in the program (`waitfor -m <signature>`).

### Restart with Wi-Fi joined left the boot volume dirty: bwfm kept hammering a silent chip, and the kernel reset the board right after one sync (2026-12-04) — pending (built into test-shutdown-2026-12-04, not yet on a board)
* **Correction (2026-12-04, after the user's report):** the premise of this entry was wrong. There was no software restart at serial line ~14164: the user unplugged the board (they never use software restart, and agents may not restart it), and the SDIO timeouts just before were the AP6256 losing power during the unplug. The other "restarts" listed below were unplugs too. The dirty volume came from the unplug. The only real software restart that day (test-shutdown, line ~21220) showed the kernel part working (`bwfm: system shutting down: Wi-Fi chip left alone`, `shutdown: all teams gone after 64 ms`, `shutdown: file systems synced, restarting`) and then the firmware restart hang (see "Restart hangs"). The changes below are still sound hardening (a dead chip no longer blocks anything; the kernel waits for killed teams and syncs before the reset) and stay in. The loader's `i2c5_keep_usable_for_firmware()` has no effect on the restart: U-Boot resets I2C5 at ExitBootServices after it runs.
* **Seen (Orange Pi RV, test-wifi-scan-2026-12-04, Wi-Fi joined, user restart after fill-card step 1):** serial log `serial-logs/wifi-panic-2026-12-04_v1/serial-161712.log` lines ~14140-14164: with no driver activity just before (no `-> INIT`, no `wlan_control` lines; the last `bwfm: stats` line shows normal traffic), every SDIO command to the AP6256 suddenly times out (`sdio: ERROR: CMD53 read fn1 addr 0xc020 ... Operation timed out; aborting`, `bwfm: SDIO read_4 fn 1 reg 0xc020 failed`, then 0xc04c, 0xc040, the 0x1000a-c window, fn2 0x8000). That is the SDIO poll thread's service pass (`bwfm_sdio_task()`), repeated every 10 ms. The board reset in the middle of a line (`...; abor`) and the next boot printed `bfs: Replay log, disk was not correctly unmounted...` (line 15105). Every other restart in the same log (several with Wi-Fi joined, lines 2031, 3672, 5312, 6891, 8506, 10333, 12202) printed nothing at shutdown and came back clean.
* **How Haiku shuts down (this is the order that matters):** the registrar quits user apps, then system apps, then background apps (net_server, wpa_supplicant: its BSD driver deinit marks the interface down, i.e. `bwfm_stop()`), kills what is left, then calls `_kern_shutdown()`. `system_shutdown()` (`src/system/kernel/shutdown.cpp`) then, for a restart, only *sends* SIGKILL to every team, calls `sync()` once and immediately calls SBI SRST (OpenSBI "pm-reset" -> AXP15060 over I2C5). No driver is detached and nothing is unmounted. A killed team is still closing its files when `sync()` returns; a BFS close can start a transaction (size / last_modified index update, freeing a deleted-while-open file), so anything slowing the dying teams down leaves a non-empty log at the reset.
* **Why Wi-Fi made that likely (from the code):** once the chip stops answering, (1) the poll thread kept serving it every 10 ms, ~12 failing commands per pass, each printing `sdio: ERROR` lines (not rate-limited in the bus manager) synchronously to the serial port with interrupts off, so CPUs were busy printing during the final phase; (2) every firmware command waited 1 s for a reply that could not come, and a `bwfm_stop()` + `bwfm_init()` is ~30 commands: ~30 s per state change with the state gate held, with net_server / wpa_supplicant stuck in the ioctl (a team in a driver call cannot die, so its files stay open past the sync); (3) after 30 timeouts the chip-restart thread could power-cycle the card in the middle of the shutdown. What made the chip go silent at that moment is not in the log (Haiku prints nothing during shutdown); note that on the Orange Pi RV WL_REG_ON (GPIO62) is driven by the SDIO0 controller's `RST_N` output (DOUT 19 = GPOUT_SYS_SDIO0_RST_N, boot log "jh7110_gpio: GPIO62"), so anything that resets mmc0 or its RST_N register cuts the chip's power.
* **Fix:**
  * `bwfm` (`broadcomfullmac/dev/ic/bwfm.c`, `dev/ic/bwfmvar.h`, `dev/sdmmc/if_bwfm_sdio.c`): `bwfm_bus_unusable()` = `sc_dying` (set first thing in detach) or `sc_bus_dead` (the poll thread sets it after 8 SDIO timeouts in a row, clears it when the chip answers or after a chip restart) or the kernel's `gKernelShutdown`. Then firmware commands fail at once (`bwfm_proto_bcdc_txctl()`, which also waits in 50 ms steps and stops waiting when the bus goes bad), `bwfm_stop()` only takes net80211 to INIT, the link/scan watchdogs don't queue work, the chip restart never starts, the poll thread serves a dead chip every 250 ms instead of 10 ms, and once shutdown or detach began it does not touch the card at all (`bwfm: system shutting down: Wi-Fi chip left alone`). Same idea as Linux brcmfmac (`brcmf_sdio_bus_txctl()` returns -EIO unless the bus state is DATA; `brcmf_sdio_remove()` sets the state DOWN first) and OpenBSD's `bwfm_activate(DVACT_QUIESCE)`.
  * MMC bus manager (`src/add-ons/kernel/bus_managers/mmc/sdio.cpp`, `sdio.h`): CMD53 and INT_PENDING errors are shown for the first 16 failures in a row, then one "further errors are not shown" line until a command works again.
  * Kernel (`src/system/kernel/shutdown.cpp`): `gKernelShutdown` first, `sync()` before killing anything, then after the kills wait up to 3 s until all teams are gone (logs `shutdown: all teams gone after N ms` or lists the ones still alive), then `sync()` twice, log `shutdown: file systems synced, restarting|powering off`, then SRST.
  * EFI loader (`src/system/boot/platform/efi/arch/riscv64/arch_jh7110_cpufreq.cpp`): `i2c5_keep_usable_for_firmware()` turns the I2C5 clock on and releases its reset on every JH7110 boot, also when the CPU boost is opted out or gives up early, so OpenSBI's PMIC restart (the open "pmic_ops: cannot read pmic power register" hang) does not depend on the boost running.
* **Test:** several restarts and shutdowns with Wi-Fi joined; next boot's syslog must not contain `Replay log`; serial must show `shutdown: all teams gone ...` and `shutdown: file systems synced`, and no endless SDIO error stream.
* **Reusable:** on Haiku, never rely on a driver uninit at shutdown (there is none); a driver can read `gKernelShutdown`. Any firmware-command driver should fail fast once its bus is known dead instead of waiting out a timeout per command.

### beacon_splash_render showed up in Deskbar's application list (2026-12-04) — pending
* **Seen:** after every login Deskbar listed "beacon_..._render" as a running
  application, next to Tracker and the user's apps.
* **Why:** the launch job starts `beacon_splash_render --watch`, a BApplication
  that stays running to refresh the boot splash cache when the colours or
  decorator change. Without an `app_flags` resource Deskbar treats any
  BApplication as a normal app.
* **Fix:** a resource file marks it `B_EXCLUSIVE_LAUNCH | B_BACKGROUND_APP`
  (same as launch_daemon and keymap), so it runs but is not listed.
* **Files:** `src/bin/beacon_splash_render/beacon_splash_render.rdef`,
  `src/bin/beacon_splash_render/Jamfile` (`AddResources`).
