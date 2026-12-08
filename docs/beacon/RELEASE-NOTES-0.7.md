**SHA-256** `beacon-0.7-riscv64.mmc.image.xz`: `13dea138e924d7d63e5c15423a4d92d765112f844462517cb54bc90cc66e4dc1`

Beacon aims to be **a daily-drivable Haiku distribution for a wide range of
hardware**, starting with small RISC-V boards. It is an independent,
AI-assisted fork of [Haiku](https://www.haiku-os.org/). It stays
binary-compatible with Haiku, so Haiku and BeOS-style applications run
unchanged. Beacon's own code is MIT. Beacon never submits code to Haiku and is
not affiliated with or endorsed by Haiku, Inc.

One SD card image runs on the **Orange Pi RV**, the **VisionFive 2 Lite** and
the **VisionFive 2** (StarFive JH7110 / JH7110S). The board's own U-Boot
starts Beacon, and nothing on the board is changed.

Image: `beacon-0.7-riscv64.mmc.image.xz`, SHA-256 `13dea138e924d7d63e5c15423a4d92d765112f844462517cb54bc90cc66e4dc1`
(also in the `.sha256` file next to it).
Download: [beacon-0.7-riscv64.mmc.image.xz](https://github.com/spacemonkeyboom/Beacon-OS/releases/download/v0.7/beacon-0.7-riscv64.mmc.image.xz) (about 690 MiB;
the release page is [v0.7](https://github.com/spacemonkeyboom/Beacon-OS/releases/tag/v0.7)).

## In short

* **The GPU is switched on.** The JH7110's PowerVR BXE-4-32 now runs
  **Vulkan** (Mesa's `pvr` driver) and **OpenGL 2.1** through Zink, at
  594 MHz with a thermal limit.
* **WebGL works in Netfarer, on the GPU**: about 55 fps on the WebGL 1 test
  page, and get.webgl.org shows its cube. There is no WebGL 2 and no
  antialiasing yet.
* **A new Games menu** in Deskbar, with real icons: TekWar, Rise of the Triad
  (shareware downloaded on first launch, never bundled), Chocolate Doom with
  the DOOM shareware and Freedoom, and OpenTTD. Chocolate Doom runs
  fullscreen at 1080p at about 51 fps.
* **Choose headphones or HDMI** from the Deskbar speaker icon. The choice is
  remembered across reboots and power cuts. HDMI audio works on all three
  boards.
* **Netfarer 0.2-7** starts faster on a fresh profile (YouTube full page
  about 60 → 48 s). The first YouTube load is still slow; see Known issues.
* **Important fixes:** the YouTube freeze in Netfarer, two kernel panics, a
  stock Haiku bug that **lost file data after a crash or power cut**, Wi-Fi
  that now rejoins your network by itself after a restart, and apps that
  hung when started from some Deskbar entries.

GPU features (Vulkan, OpenGL on the GPU, WebGL on the GPU, fast games) work on
all three boards: the VisionFive 2 Lite (JH7110S) has the same PowerVR GPU as
the JH7110 boards, and the same image enables it everywhere.

## Screenshots

Captured on an Orange Pi RV running Beacon 0.7, each game in a window.

<p align="center">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7/tekwar.jpg" alt="TekWar on Beacon 0.7" width="420">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7/rott.jpg" alt="Rise of the Triad title screen on Beacon 0.7" width="420">
</p>
<p align="center">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7/doom.jpg" alt="Chocolate Doom, DOOM shareware episode, on Beacon 0.7" width="420">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7/freedoom1.jpg" alt="Freedoom Phase 1 on Beacon 0.7" width="420">
</p>
<p align="center">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7/freedoom2.jpg" alt="Freedoom Phase 2 on Beacon 0.7" width="420">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7/openttd.jpg" alt="OpenTTD 14.1 on Beacon 0.7" width="420">
</p>

## What's new in 0.7

### Graphics

* **PowerVR GPU driver** (`powervr_jh7110`, based on RenkuOS's driver, MIT).
  It powers and clocks the GPU, loads its firmware and runs compute, render
  and transfer jobs, each client in its own GPU address space.
  * **Vulkan 1.2** through Mesa 26.2.8's `pvr` driver with the Haiku window
    system integration from RenkuOS / haiku-pi. Stock `vkcube` and the
    Sascha Willems samples run in Haiku windows.
  * **OpenGL 2.1** through Zink (OpenGL on top of Vulkan). Without the GPU
    (other boards), Mesa falls back to software (softpipe) as
    before.
  * **594 MHz** by default, stepping down to 396, 297 and 198 MHz as the chip
    warms up (down at 70 °C, lowest at 80 °C). A 10-minute fullscreen Doom
    soak peaked at 56.5 °C with no throttling. `core_clock_mhz` in
    `~/config/settings/kernel/drivers/powervr_jh7110` sets another clock.
  * The GPU firmware (Imagination, proprietary) is redistributed unmodified
    with its licence, in the `powervr_firmware` package.
* **Fullscreen games draw straight into the display's buffers.** In
  fullscreen, the GPU renders into buffers that the display controller shows
  directly (DC8200 scan-out), instead of app_server copying each 8 MiB frame
  twice. There are now **four** scan-out buffers (three before), which lifted
  1080p from about 52 to about 53 frames per second in the test. Anything
  unusual (a video player using the overlay, a window that is not
  fullscreen, an old kernel) falls back to the normal path; a hung game
  never freezes the screen (2 s watchdog). Opt-out: `HAIKU_EGL_NO_SCANOUT=1`.
* **Much faster presentation.** Presented frames are no longer cache-flushed
  around every GPU job; frames are pipelined so the CPU and GPU work at the
  same time; and several Mesa `pvr` slowdowns are fixed (every fragment
  shader ran as "punch-through", a scratch buffer was reallocated twice per
  frame, and transfer jobs leaked GPU memory on every resubmission).
  Chocolate Doom at 1080p went from 18 to 56 fps in a window.
* **WebGL 1 in Netfarer, on the GPU.** Zink on this GPU offers OpenGL 2.1,
  which is too old for Firefox's desktop-GL WebGL. So Netfarer makes its
  WebGL contexts as OpenGL ES 2.0 through EGL instead. About 47-55 fps on the
  WebGL 1 test page, get.webgl.org works, 60 live contexts work, and memory
  is released afterwards. A 15-minute soak (reloads, page hops, YouTube)
  ran clean. **No WebGL 2** (needs OpenGL ES 3) and **no antialiasing** yet.

### Netfarer

* **Webscape Netfarer 0.2-7** (based on Firefox 160, bundles uBlock Origin).
  On a fresh profile, uBlock Origin no longer holds every request until its
  filter lists are compiled, and the studies, telemetry upload and
  new-tab extras that cost CPU time on first launch are off.
  * Fresh profile, YouTube full page: **about 60 → 48 s.**
  * **YouTube itself sets a floor of about 36-42 s** on this CPU, even with a
    warm profile: that is the time YouTube's own JavaScript needs here.
  * **The first launch right after boot is slower**: Netfarer is read in from
    the SD card (about 14 s), so YouTube's search box appears after about
    60 s and the full page after about 78 s. Later launches are faster.
  * We are stating this plainly: a fast first YouTube load is not reachable
    with package changes alone on this CPU. Remaining options (trimmed or
    precompiled filter lists, a pre-seeded profile, JIT and SD speed) are
    being looked at.
* **WebGL on the GPU** (see Graphics).
* **No more freeze on the YouTube home page** (see Fixes).
* Netfarer 0.2-7 ships in this image; its own release on the
  [Webscape Netfarer](https://github.com/spacemonkeyboom/Webscape-Netfarer)
  page follows separately.

### Games

Games now have **their own top-level Deskbar menu**, next to Applications,
Demos and Preferences. Each game carries its own project's icon.

* **TekWar** (JFTekWar, a Build engine port) with the freely distributed
  1995 shareware demo data. Full screen by default, sharp 2x scaling at
  1080p; Options > Video mode chooses the size and window or full screen,
  and **Alt+Enter** switches between them. Music plays through the Midi Kit.
  Modern WASD + mouse controls on first run. Retail files placed in
  `~/config/non-packaged/data/tekwar` switch it to the full game.
* **Rise of the Triad** (Taradino). **No game data is bundled.** On first
  launch it offers to download Apogee's official, unmodified shareware
  release (v1.3, `1rott13.zip`, from the classicdosgames.com archive),
  checks its SHA-256 and installs only the
  shareware files into `~/config/non-packaged/data/rott`. Offline or on a
  bad download, it tells you and installs nothing. Music, mouse capture
  (Ctrl+G toggles it in a window), full screen with Alt+Enter.
* **Chocolate Doom** with **the DOOM shareware episode** (id's unmodified
  `doom1.wad`) and **Freedoom Phase 1 and 2**. On the GPU it runs at about
  51 fps fullscreen at 1080p (55.8 in a window; in play it holds the game's
  35 fps cap). Modern WASD controls on first run.
* **OpenTTD 14.1** with OpenGFX, OpenSFX and OpenMSX music. A small patch
  lets its OpenGL driver run on OpenGL 2.1. The automated survey is off by
  default and it does not ask on first run; nothing is sent unless you turn
  it on.
* A General MIDI soundfont (`timgmsoundfont`, public domain) is included,
  so Midi Kit music works out of the box.
* **Emilia Pinball was dropped from 0.7:** with Mesa 26 its table no longer
  draws.
* **UZDoom was dropped from 0.7.** It needs OpenGL 3.2 or Vulkan features the
  driver doesn't offer yet; that work is planned after 0.7.

### Audio

* **Headphones or HDMI from Deskbar.** Right-click the speaker icon >
  **Output** > Headphones or HDMI. Playback continues without restarting the
  app. The choice is **remembered across reboots and also after a power
  cut** (the driver's own settings file wins over the media add-on's older
  copy). Media preferences and the `audio_output` command set the same
  control.
* **HDMI audio works and is tested on all three boards.**
* **No automatic switching when you plug in headphones:** none of these
  boards wires a headphone-detect line to the chip (the VisionFive 2
  schematic shows the jack's switch pins unconnected; the Orange Pi RV's
  device tree has none; the Lite has no jack). Details in
  [AUDIO.md](https://github.com/spacemonkeyboom/Beacon-OS/blob/v0.7/docs/beacon/AUDIO.md).

### Wi-Fi

* **Your Wi-Fi network is joined again automatically after a restart.**
  Three causes, all in inherited code: the password dialog's "Store this
  configuration" box started unticked (now ticked by default); with the
  OpenBSD-derived Wi-Fi drivers the network was never stored even when
  ticked; and the system never auto-joined stored networks with those
  drivers, because the "scan finished" notice was switched off. All three
  are fixed. *Confirmed on the Orange Pi RV (rejoined by itself after
  restarts, twice).*
* **Wi-Fi no longer stops working after about 36 hours** (Orange Pi RV). The
  driver's 16-bit command id overflowed after 65,536 commands; from then on
  every command timed out until reboot (see "Fixes worth sharing").

### Fixes

* **Netfarer froze while loading the YouTube home page** (deadlock between
  `mmap()` and the runtime loader lock). Fixed in libroot for all apps, and
  in Netfarer's own preload.
* **Two kernel panics fixed:** `fork()` made device-memory mappings
  copy-on-write (GPU writes lost, then a panic when the program quit; hit by
  closing Netfarer with WebGL loaded), and a failed `fork()` on riscv64
  panicked in `FreePageTable`. *Confirmed on the board: 252 forks racing
  buffer deletes, Netfarer quit and SIGTERM runs, no leaks, no panic.*
* **File data lost after a crash or power cut.** Files written up to the
  moment of a crash came back with the right size but old contents or
  zeros. Since an upstream Haiku change (commit `3bfaa91290`, April 2026)
  the kernel's page writer only wrote when at least 1 MiB was waiting, so
  small files and the tail of every write could stay in RAM indefinitely.
  Beacon now writes such data out after 30 seconds (like Linux), so at most
  about 33 seconds of file data are at risk. The extra SD writes on an idle
  desktop are about 10 MB a day.
* **Threads lost their first TLS writes** after a library with thread-local
  storage was unloaded (runtime loader). This crashed WebGL in Netfarer
  when the Vulkan driver was reloaded.
* **Mesa EGL fixes:** OpenGL ES requests were ignored (every context was
  desktop GL), `eglTerminate()` left a dangling pointer that crashed the next
  `eglInitialize()`, a pbuffer crash, and destroyed drawables never
  unregistered.
* **Apps that hung when started from Deskbar.** A launcher script started
  through a Deskbar link that `exec`s an application left that application
  waiting forever (it lost its "ready to run" message). Fixed in libbe
  (`Roster.cpp`); the game launchers also no longer use `exec`.
* **Midi Kit soft synth crash.** `BSoftSynth` called its synthesizer from two
  threads without a lock, which crashed on song changes. Now locked.
* **SDL fixes:** SDL2_mixer's native MIDI on Haiku played no music and is
  rewritten (correct timing, loops, pause); relative mouse mode got no
  motion when the pointer started outside the window; a mouse-warp loop
  made fullscreen games crawl; quitting a GL game ended in the debugger.
* **SDL error boxes** now float above fullscreen game windows instead of
  hiding behind them.
* **Programs that quit with sound playing no longer hang.** A program that
  exited with SDL audio open (without `SDL_Quit()`) stayed running, hidden,
  forever: a deadlock in libmedia's shutdown. SDL now closes its audio
  first; the libmedia fix itself follows after 0.7.
* **OpenTTD opens from the Games menu.** Started through the menu link it
  looked for its data in the wrong folder and quit at once; it now has a
  small launcher like the other games.
* **Hardware video decoding (Wave511):** a hang after a seek or flush, a
  full timestamp queue, unpaced (stuttering) playback with FFmpeg 4.3, and a
  recovery reset when the decoder hangs. *Confirmed on the Orange Pi RV:
  600/600 runs, recovery 10/10.*
* **Restart now resets the board.** The 0.6 fix is confirmed on the Orange
  Pi RV: a software restart (`shutdown -r`) came back in about 30 s. The
  menu entry uses the same path; it was not re-checked for 0.7.
* Boot loader crash when the first candidate boot partition does not mount
  (GitHub issue #1, VisionFive 2 UEFI boot). *Compiled, not yet board-tested.*
* JPEG and GIF decoding no longer crash on riscv64 (`__swap_float` /
  `__swap_double` ignored their argument).
* `poll()` no longer writes error bits into the requested events (programs
  using libevent could spin at a full core on closed files).
* Tracker video thumbnails are no longer blank.

## Fixes worth sharing

These bugs come from code that Beacon shares with other projects. Other
projects and forks may have the same bugs, so we describe each one plainly,
with the cause and the fix. Full details are in
[FINDINGS.md](https://github.com/spacemonkeyboom/Beacon-OS/blob/v0.7/docs/beacon/FINDINGS.md)
under the names given.

* **The kernel page writer never writes a small tail of modified pages
  (stock Haiku, all platforms).** Since commit `3bfaa91290` ("Per-KDiskDevice
  modified queues and page writers"), `_PageWriter()` in
  `src/system/kernel/vm/vm_page_writer.cpp` only writes when 256 pages
  (1 MiB) are queued, a writer is over quota, or memory is short; its 3 s
  timeout does `continue` instead of writing. Anything under 1 MiB per disk
  stays dirty until `sync`, unmount or memory pressure. BFS journals the
  metadata at once, so after a crash files have the right size over blocks
  that were never written. Fix: remember when pages were first seen queued
  and write the whole queue after 30 s (`PAGES_DIRTY_EXPIRE_INTERVAL`).
  VM-tested with a hard kill: stock kernel lost the last 110 of 324 pages of
  a file; patched kernel lost nothing. FINDINGS: "File data lost on a hard
  lockup / power cut".
* **libroot `mmap()` takes the runtime loader lock (stock Haiku, any app
  with its own allocator).** `mmap()` names every area after the calling
  image with `get_nearest_symbol_at_address()`, which takes the loader lock,
  and `pthread_create()` does the same for thread names. `dlopen()` runs
  library initialisers with that lock held. When an initialiser calls
  `malloc()` while an allocator such as mozjemalloc holds its own lock and is
  inside `mmap()`, the two threads deadlock. Fix: a non-blocking image-name
  lookup (`get_image_name_at_address_nonblocking`, appended to
  `rld_export`); `mmap()` and `pthread_create()` fall back to a generic
  name when the lock is busy. FINDINGS: "libroot mmap() and the runtime
  loader lock".
* **`fork()` makes physical-memory mappings copy-on-write (stock Haiku VM).**
  `vm_copy_area()` COW-splits any area that is not `B_SHARED_AREA`, including
  `map_physical_memory()` mappings of device memory. After a fork, the
  parent's writes land in private RAM pages instead of device memory, their
  wired counts are never dropped, and team exit panics in
  `VMCache::Delete()`. Fix: device-cache areas are shared on fork. FINDINGS:
  "fork() makes physical-memory mappings copy-on-write".
* **riscv64: a failed `fork()` panics in `FreePageTable(0)` (stock Haiku).** An
  address space deleted before anything was mapped has no root page table,
  but the destructor frees one anyway. `fork_team()` also failed whenever
  another thread deleted an area during the copy; it now skips vanished
  areas. FINDINGS: "riscv64: a failed fork() panics".
* **runtime_loader: threads lose their first TLS writes after a TLS library
  was unloaded (stock Haiku).** A new thread's DTV generation started at 0
  instead of the current generation, so after any `dlclose()` of a TLS
  library, the second TLS access of every new thread discarded the blocks of
  libraries loaded later, including what it had just written. Reproduced:
  20 of 20 threads. Fix: one line in `elf_tls.cpp`. FINDINGS:
  "runtime_loader: threads lose their first TLS writes".
* **BRoster: an app exec'd by a script started through a symlink hangs
  (stock Haiku).** `_TranslateRef()` resolves the link in `docRef` but keeps
  the link in `appRef`, so the script is not recognised as a script and is
  pre-registered. When it `exec`s a BApplication, the pre-registered port and
  its queued `B_READY_TO_RUN` are deleted, and the app waits forever.
  Reproduced on x86_64 with a two-line StyledEdit script. Fix in
  `Roster.cpp`. FINDINGS: "App hangs on launch when a launcher script
  started via a symlink exec()s it".
* **Midi Kit `BSoftSynth` calls fluidlite from two threads without a lock
  (stock Haiku).** The sound player thread renders while note and control
  calls come from the caller's thread; a voice turned off meanwhile is
  dereferenced as NULL. Fix: one lock around every fluidlite call in
  `SoftSynth.cpp`. FINDINGS: "Midi Kit soft synth crashes".
* **SDL2_mixer's Haiku native MIDI played nothing** (event ticks used as
  milliseconds, busy re-sending of looping songs, the song reported as
  finished once queued). Rewritten; patch in `docs/beacon/games/patches/`.
  **SDL2 Haiku relative mouse mode** got no motion when the pointer was
  outside the window, and warped in a loop on its own (0,0) moves.
  FINDINGS: "Games and SDL ports".
* **Wi-Fi command request id overflow (bwfm, from OpenBSD).** The BCDC
  request id is an `int`, but the wire field is 16 bits. After 65,536
  firmware commands (about 36 hours with the network status polled every
  2 s) replies never match, and every command times out until reboot
  (rekeys, rejoins, ioctls). Fix: wrap at 16 bits like Linux brcmfmac. **The
  same code is in OpenBSD's `sys/dev/ic/bwfm.c` (v1.118) and NetBSD's
  (v1.40)**, for SDIO and USB chips; FreeBSD uses Linux brcmfmac and is not
  affected. FINDINGS: "BCDC request id overflow".
* **Stored Wi-Fi networks never auto-joined with the OpenBSD wlan glue.** The
  glue had the `B_NETWORK_WLAN_SCANNED` notification under `#if 0`, so
  net_server never started its auto-join, and wpa_supplicant's Haiku GUI
  returned before storing the network on that path. FINDINGS: "A Wi-Fi
  network joined from the Deskbar is not joined again after a restart".
* **Mesa's Haiku EGL ignored OpenGL ES requests** (Mesa 26.2.8 with the
  RenkuOS / haiku-pi Haiku patches): every context was desktop GL, a pbuffer
  `eglMakeCurrent()` crashed, a failed `eglCreateContext()` left
  `EGL_SUCCESS`, and `eglTerminate()` left a dangling `disp->DriverData`.
  Also, hgl never unregistered destroyed drawables. FINDINGS: "Mesa's Haiku
  EGL ignored OpenGL ES requests", "Netfarer: parent died in WebGL context
  churn".
* **Mesa `pvr` (upstream):** the SPM scratch buffer is reused only on an
  exact size match (reallocated twice per frame when render sizes
  alternate), and transfer jobs put their allocations on the command
  buffer's list, so resubmitted command buffers leak until reset. Every
  fragment shader was punch-through in `pco`. FINDINGS: "Mesa pvr" entries.
* **Firefox + libglvnd: WebGL antialiasing silently off.** glvnd's
  `eglGetProcAddress()` returns stubs for any name, so Firefox picks a dead
  ANGLE-suffixed `RenderbufferStorageMultisample` and the multisample
  framebuffer is incomplete. Not fixed in 0.7. FINDINGS: "WebGL antialiasing
  (MSAA) silently off with libglvnd".
* **Boot loader: candidate boot partitions double-linked in two lists**, a
  crash when the first candidate fails to mount (inherited loader code, all
  platforms). GitHub issue #1.
* **Wave511 (Linux-derived driver):** seek/flush kept stale ring pointers
  (garbage, then a hang); the timestamp queue dropped entries when full;
  FFmpeg 4.3 lacks `best_effort_timestamp` for pacing.
* **riscv64 libroot `__swap_float` / `__swap_double` ignored `fa0`**, and
  **`poll()` wrote `POLLNVAL`/`POLLERR`/`POLLHUP` into `events`**; Tracker
  video thumbnails used `B_BITMAP_NO_SERVER_LINK` and
  `status = Translate(...) == B_OK` (the same line is upstream).

## Tested on hardware / not tested yet

The fixes above marked *confirmed* were checked on an Orange Pi RV on
December 6-7, 2026, on test images built from the same code, and on 0.7
release candidate 1 (7 of 7 checks passed). Release candidate 2 is tested on
all three boards with one card moved between them.

### Board results (release candidate 2)

One SD card, moved from board to board without reflashing, on December 7,
2026. The release image is built from the same code and packages, without
the test SSH key.

| Item | Orange Pi RV | VisionFive 2 | VisionFive 2 Lite |
|---|---|---|---|
| Boots to the desktop, fills the card | ✓ | ✓ | ✓ |
| GPU driver loads | ✓ | ✓ | ✓ |
| Netfarer WebGL on the GPU (get.webgl.org cube) | ✓ | ✓ | ✓ |
| Netfarer YouTube with sound | ✓ | ✓ | ✓ (hardware decode, 0 dropped frames) |
| HDMI audio | ✓ | ✓ | ✓ |
| Audio Output menu (Deskbar speaker icon) | ✓ | – | – |
| Games menu: TekWar, Rise of the Triad, DOOM, Freedoom 1 and 2, OpenTTD start and quit | ✓ | ✓ | ✓ |
| Rise of the Triad first-run download (SHA-256 checked) | ✓ | – | – |
| Small files survive a power cut (written, 60 s, power pulled): 21 of 21 | ✓ | – | – |

"–" means not re-checked on that board in this round.

If you try it, please tell us what works and what doesn't (see "Reporting
bugs" in the ReadMe). A serial log helps a lot.

## Known issues

* **The first YouTube load in Netfarer is slow.** About 60 s to a usable page
  (78 s to the full page) on the first launch after boot, about 48 s on a
  fresh profile afterwards, and never under about 36-42 s on this CPU.
* **WebGL renders without antialiasing (MSAA)**, and there is **no WebGL 2**.
* **Screenshots don't capture hardware video.** Video playing on the display
  controller's overlay (Netfarer/YouTube, MediaPlayer) shows as a dark
  rectangle in `screenshot` captures. Fix planned for 0.8.
* **One hard lockup, not reproduced and unresolved.** During testing, the
  Orange Pi RV locked up hard once while several Rise of the Triad
  instances were open at the same time (left over from a test loop). We
  could not reproduce it and do not know the cause yet. That lockup is how
  the "file data lost after a crash" bug was found; that bug is fixed, but
  the lockup itself is not explained. If it happens to you, a serial log
  is very welcome.
* **Images were tested only from the SD card. Booting from USB or through
  GRUB is untested.**
* Anything not ticked in the board results above was not re-checked on
  that board for 0.7.
* **Rise of the Triad's first-run download box** closed once without
  downloading during testing; the download itself worked when retried.
* The Vulkan `occlusionquery` sample faults the GPU (device lost). Compute
  shaders that use 16 KB of shared memory are very slow. There are no
  cross-process GPU fences.
* Zink on this GPU offers OpenGL 2.1 only, so programs that need OpenGL 3
  (UZDoom, SuperTux's default renderer) don't run on the GPU yet.
* Hardware H.264 decoding showed one unexplained 70-frame corruption in about
  1,700 test passes; not reproduced since. H.265 hardware decoding stays
  opt-in.
* OpenTTD aborted once in five runs on quit (a libroot mutex assertion); not
  reproduced since.
* Chocolate Doom's default smooth scaling costs a full extra GPU pass; the
  Deskbar launchers turn it off on the GPU (`-nosmoothscale`).
* The first boot unpacks packages and takes a few minutes; `package_daemon`
  may show a crash dialog then (click *Terminate*).
* **Time zone at first login:** Beacon looks up a suggested time zone once,
  from your internet address, with one HTTPS request to ipapi.co, and asks
  you to confirm it or choose another. Nothing else is sent, and it does not
  run again.
* Carried over from earlier releases, not re-checked for 0.7:
  * Occasional kernel panic "Failed to acquire spinlock".
  * Some keyboards with gaming "N-key rollover" reports may not type.
  * The boot loader still restores the HDMI picture from U-Boot's setup; a
    proper display driver is planned.
  * Wi-Fi round trips are never under about 10 ms on the Orange Pi RV (the
    SDIO interrupt never fires, so the driver polls).

## Coming next

* OpenGL 3.2 / GLSL 1.50 on the GPU (for UZDoom, SuperTux and desktop
  WebGL), and WebGL antialiasing.
* A faster first YouTube load (filter lists, a pre-seeded profile, JIT).
* Bluetooth, and a proper display driver.

## Flashing

1. Download `beacon-0.7-riscv64.mmc.image.xz` and its `.sha256` file, and
   check the SHA-256 (`13dea138e924d7d63e5c15423a4d92d765112f844462517cb54bc90cc66e4dc1`).
2. Write it to a microSD card of 2 GB or more. **This erases the card.**
   * Windows / macOS: use Raspberry Pi Imager (*Use custom*, then pick the
     `.xz` file) or balenaEtcher. If Windows offers to format the card
     afterwards, click *Cancel*.
   * Linux:

     ```
     xz -d beacon-0.7-riscv64.mmc.image.xz
     sudo dd if=beacon-0.7-riscv64.mmc.image of=/dev/disk/by-id/<your-card> bs=4M conv=fsync status=progress
     ```
3. Put the card in the board, connect HDMI, a USB keyboard and a mouse, and
   power on. On the VisionFive 2, set both boot switches to **L** (QSPI).
4. The first boot takes a few minutes. Afterwards a notification asks you to
   **restart once**, so that Beacon can use the whole card.

## Credits and licences

* Beacon's own code is MIT. Haiku's code keeps its licences (mostly MIT).
  Some drivers adapted from Linux or U-Boot are GPL-2.0, including
  `dc8200_overlay`; each one says so in its files and in a `THIRD_PARTY.md`.
* **PowerVR driver:** based on RenkuOS's `powervr_jh7110` (MIT); its `rogue/`
  files are ports of Linux `drivers/gpu/drm/imagination` (dual GPL-2.0-only
  OR MIT, used under MIT). The thermal driver is based on RenkuOS's
  `jh7110_thermal` (MIT). **Mesa** 26.2.8 (MIT) with the RenkuOS / haiku-pi
  Haiku patches, libglvnd and the Vulkan loader.
* Firmware packages in the image are proprietary and redistributed
  unmodified with their notices: `powervr_firmware` (Imagination),
  `wave511_firmware` (Chips&Media) and `aic8800_firmware` (AICSemi).
* Webscape Netfarer: based on Mozilla Firefox; not affiliated with or
  endorsed by Mozilla. It bundles **uBlock Origin** by Raymond Hill and
  contributors (GPL v3, unmodified).
* **Games:** JFTekWar (JFBuild, JFAudioLib) by Jonathon Fowler, Taradino,
  Chocolate Doom, Freedoom, OpenTTD with OpenGFX, OpenSFX
  and OpenMSX, SDL2 and its add-on libraries, and timgmsoundfont. The GPL
  and LGPL programs ship with their complete source (upstream archives plus
  Beacon's patches in `docs/beacon/games/patches/`). Full list, versions and
  licences: `docs/beacon/games/THIRD_PARTY.md`.
* Game data: id Software's DOOM shareware `doom1.wad` (unmodified, with id's
  licence) and the 1995 TekWar shareware demo data (unmodified) are
  included. Rise of the Triad's shareware is **not** included; it is
  downloaded (Apogee's unmodified v1.3 shareware zip, checked by SHA-256)
  only when you agree to it on first launch.
* **Not affiliated:** DOOM is a trademark of id Software; TekWar is a
  trademark of its owners; Rise of the Triad is a trademark of Apogee
  Software, Ltd. These packages are not made, endorsed or supported by id
  Software, ZeniMax, Capstone, IntraCorp, the TekWar rights holders or
  Apogee.
* Game icons are each project's own icon, converted to Haiku's vector
  format (no redrawing).
* The Christmas wallpapers and the boot splash art were made with Grok (xAI)
  image generation. Full list: `data/artwork/beacon/CREDITS.md`.
* System sounds: Kenney "Interface Sounds" (CC0).
* "Haiku" is a trademark of Haiku, Inc. RISC-V is a registered trademark of
  RISC-V International. Beacon is not affiliated with either.
