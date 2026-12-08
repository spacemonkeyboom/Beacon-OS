<!-- SPDX-License-Identifier: MIT -->
# PowerVR GPU on JH7110 boards

## What it is

The StarFive JH7110 (Orange Pi RV, VisionFive 2, Milk-V Mars) has an
Imagination PowerVR BXE-4-32 GPU (Rogue, BVNC 36.50.54.182). Until now
Beacon drew everything on the CPU (app_server, Mesa softpipe).

Beacon now has the **kernel side**: `powervr_jh7110`, a driver that powers
and clocks the GPU, loads and starts its MIPS firmware, gives every client
its own GPU address space and runs compute, render (geometry + fragment) and
transfer jobs. Device: `/dev/gpu/powervr_jh7110`, interface
`headers/private/drivers/powervr_jh7110.h` (API version 3 since
2026-12-06: client-synced imports; version 2 clients unchanged).

Userspace (step B) is built and runs on the Orange Pi RV from a test
folder, not yet in an image: Mesa's `imagination` Vulkan driver with
RenkuOS' Haiku winsys, and OpenGL through Zink. See "Vulkan and OpenGL"
below.

## Where it comes from

* Driver and `powervr_test`: **RenkuOS** (<https://github.com/RenkuOS/Source>,
  tree `9cf5267739`, PRs #712 and #719), MIT. The `rogue/` files are ports
  of Linux `drivers/gpu/drm/imagination`, dual `GPL-2.0-only OR MIT`, used
  under MIT. The `RGX_CR_POWER_EVENT` power-up of Rascal/Dust is from
  Icenowy Zheng and Dominique Belhachemi. Details and Beacon's changes:
  `src/add-ons/kernel/drivers/gpu/powervr_jh7110/THIRD_PARTY.md`.
* Firmware `rogue_36.50.54.182_v1.fw`: Imagination, proprietary,
  redistributable unmodified (`LICENSE.powervr`), from
  <https://gitlab.freedesktop.org/imagination/linux-firmware> branch
  `powervr`, commit `8a58f81883f7be458daa34e418cc4079f995b279`
  (sha256 `59127d3a02e48876310a520b7dc355f7430d3748d2940caaa33f39237d517abb`).
  It is not in the repository; the `powervr_firmware` package is built when
  `BEACON_POWERVR_FIRMWARE_DIR` points at a folder holding the `.fw` and
  `LICENSE.powervr` (`build/jam/packages/PowervrFirmware`,
  `data/beacon/powervr_firmware/PROVENANCE`).

## Beacon differences from RenkuOS

* Default GPU clock **396 MHz** (PLL2 / 3). RenkuOS defaults to 594 MHz.
  `core_clock_mhz 594` in `~/config/settings/kernel/drivers/powervr_jh7110`
  selects 594 MHz. There is no GPU thermal limit; the CPU thermal guard in
  `jh7110_thermal` only slows the CPU.
* Loaded on the **JH7110S** (VisionFive 2 Lite) too from 0.7 (same BXE-4-32; one image for all three boards).
* SYS CRG resets go through `generic/jh7110_clock_reset` (one lock shared
  with wave511_jh7110 and pwmdac_jh7110).

## How to test (board)

Needs a test image with the driver, `powervr_firmware` and `powervr_test`
(test images put it in `/boot/system/non-packaged/bin`).

    powervr_test            # opens the GPU (firmware start), 1000 compute jobs,
                            # an MMU fault + firmware recovery, render objects
    powervr_test 3000       # more jobs
    powervr_test import     # POWERVR_IMPORT_AREA
    powervr_test stats      # counters
    powervr_test perf 10    # performance counters, 10 s

Expected: `GPU BVNC 36.50.54.182, 396 MHz, firmware 1.1 build 6976702`,
`all checks passed`. Syslog lines start with `powervr_jh7110:`. Also check:
open/close loops; several `powervr_test` at once; `kill -9` of one in the
middle; Wave511 video still decodes with the GPU in use (both need
contiguous memory below 4 GiB); restart and power-off afterwards.

## Vulkan and OpenGL (step B, 2026-12-04, pending: not in an image yet)

### What is built
Work tree `~/beacon/vulkan` (scripts and test apps copied to
`docs/beacon/vulkan/`, credits in `docs/beacon/vulkan/THIRD_PARTY.md`):

| Piece | Source | Result |
|---|---|---|
| Mesa 26.2.8 + RenkuOS PR #730 patchsets (pvr Haiku winsys, Zink, pvr performance, gl-direct) | archive.mesa3d.org tarball (sha256 = RenkuOS recipe, GPG signature verified) | `add-ons/vulkan/icd.d/libvulkan_powervr_mesa.so` + `powervr_mesa_icd.riscv64.json`; `add-ons/opengl/egl_vendor.d/libEGL_mesa.so.0` (softpipe + Zink) |
| libglvnd 1.7.0 rev 101 | HaikuPorts patch + RenkuOS rev 5 (transparent BGLView, `-Dtls=false`) + Beacon riscv64 patch | libGL (BGLView), libEGL, ... |
| Vulkan-Loader 1.4.367 | Khronos + HaikuPorts patches | `libvulkan.so.1` |
| vulkaninfo 1.4.367 | Khronos Vulkan-Tools | |
| `vkcube_beacon` | Beacon (MIT) | offscreen cube blitted into a BWindow; `--headless N`, `--clear N` |
| GLTeapot | Haiku `src/apps/glteapot`, gluPerspective shim | |

Build order (each script takes a NEW build dir and a NEW stage dir):
`build-host-tools.sh` (mesa_clc, vtn_bindgen2, pco_clc for the laptop,
same patched tree, Debian LLVM 19, no root) -> `build-libglvnd.sh` (copy the
stage into `~/beacon/vulkan/sysroot`) -> `build-vulkan-loader.sh` ->
`build-mesa.sh` (`-Dvulkan-drivers=imagination
-Dgallium-drivers=softpipe,zink -Dmesa-clc=system -Dprecomp-compiler=system
-Dllvm=disabled`, 1175 steps, ~25 min at -j3) -> `build-vulkaninfo.sh`,
`testapp/*` -> `make-vktest-tarball.sh` -> `make-packages.sh`.
No target LLVM, so no llvmpipe/lavapipe.

Outputs: test tree `~/beacon/vulkan/pkg/vk-test_v3.tar.gz` (sha256
`6942b2a6…a5cf9`); hpkgs (untested: the board's /boot is full)
`~/beacon/vulkan/pkg/hpkg_v2/`: libglvnd-1.7.0-101, vulkan_loader-1.4.367-100,
mesa-26.2.8-100, mesa_powervr-26.2.8-100, vulkan_beacon_tests-1.4.367-100.

### Results on the Orange Pi RV (test-renku-2026-12-04, GPU 594 MHz, new cooler)
* `vulkaninfo`: `PowerVR B-Series BXE-4-32 MC1`, apiVersion 1.2.354,
  driver Mesa 26.2.8, conformanceVersion 1.4.3.3 (Mesa still calls it
  non-conformant), 76 device extensions incl. `VK_EXT_external_memory_host`,
  one 5.99 GiB device-local heap, 3 memory types, no geometry/tessellation
  shaders, ETC2, maxComputeSharedMemorySize 16384. Full output:
  `~/beacon/vulkan/board-logs/vulkaninfo_full_v1.txt`.
* `vkcube_beacon --clear 100`: pixel-exact. `--headless 600`: all frames
  correct, 268 fps at 512x512 (render + copy back + wait).
* `vkcube_beacon` windowed: correct cube, ~110 fps (no vsync; blit to BBitmap).
* GLTeapot, `GALLIUM_DRIVER=zink`: 178-184 fps at the default window size,
  99-103 fps at 800x600, steady for 60 s, SoC 53.0 -> 53.8 C. Softpipe at the
  default size: 27 fps. Quits cleanly (`hey GLTeapot quit`).
* Syslog: no GPU context resets or faults from these runs.

### Install for testing (no system files touched)
The board's /boot was full, so the tree went into a RAM file system
(gone at reboot):

    mkdir -p ~/vk-test && mount -t ramfs ~/vk-test
    # from the laptop:
    cat ~/beacon/vulkan/pkg/vk-test_v3.tar.gz | ssh <board> 'cd ~ && tar xzf -'
    # on the board, in a Terminal:
    . ~/vk-test/env.sh
    vulkaninfo --summary
    vkcube_beacon --clear 100; vkcube_beacon --headless 300; vkcube_beacon
    GLTeapot          # Zink; GALLIUM_DRIVER=softpipe GLTeapot for comparison

`env.sh` sets `LIBRARY_PATH`, `VK_DRIVER_FILES`,
`__EGL_VENDOR_LIBRARY_FILENAMES`, `PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1` and
`GALLIUM_DRIVER=zink` for that shell only. With space on /boot the hpkgs can
go into `~/config/packages` (or the image) instead.

### Vulkan in a Haiku window: WSI (2026-12-05, pending: RAM test tree, not in an image)
Stock Vulkan apps now present into Haiku windows. There is no Khronos Haiku
surface extension, so Beacon reuses the **haiku-pi project's Mesa WSI**
(<https://github.com/haiku-pi/mesa>, branch `rpi4`, commit `7ecda74bc02d`,
MIT): `src/vulkan/wsi/wsi_common_haiku.cpp` + `<vulkan/vk_haiku_surface.h>`.
An app chains a `VkHaikuSurfaceCreateInfoMESA { sType = 1000256900, pNext,
flags, void *view }` (a `BView *` attached to a window) to
`VkHeadlessSurfaceCreateInfoEXT` and calls `vkCreateHeadlessSurfaceEXT`.
No new entry points, so the loader's trampolines work unchanged. Without the
struct the surface is an ordinary headless one. The same API is used on Haiku
for the Raspberry Pi 4 (V3DV), so apps ported for one work on the other.

How it presents: swapchain images are ordinary pvr images. On present the
common WSI code copies the image on the GPU into a linear buffer whose memory
is a `BBitmap`'s own area (`VK_EXT_external_memory_host` ->
`POWERVR_IMPORT_AREA`, so no CPU copy). A presenter thread waits for the
copy's fence, locks the window (100 ms, else the frame is dropped) and does
`DrawBitmap` + `Sync`. FIFO, MAILBOX and IMMEDIATE are offered; FIFO is
paced by app_server, not vblank. View resize -> `VK_SUBOPTIMAL_KHR`.
`HAIKU_VK_FPS=1` prints the drawn rate every 5 s; `HAIKU_VK_NO_IMPORT=1`
forces the CPU-copy path.

Beacon changes and pieces:
* Mesa tree `~/beacon/vulkan/src/mesa-26.2.8-wsi_v1` (patch
  `docs/beacon/vulkan/wsi/mesa-haiku-wsi.patch`): the haiku-pi WSI and hooks;
  pvr advertises `VK_KHR_surface`/`VK_KHR_swapchain` (and present_id/wait)
  when `VK_USE_PLATFORM_HAIKU_MESA` is set; the bitmap area is
  `B_FULL_LOCK` (haiku-pi uses `B_NO_LOCK`; our `POWERVR_IMPORT_AREA` only
  imports wired areas). Also an opt-in `PVR_SHMEM_SPILL_THRESHOLD` knob in
  `pco_nir.c` (see computenbody below; default unchanged).
* Loader: `vulkan-loader-haiku-view-surface.patch`. Loader 1.4.367 copies
  surface create infos and fails with `VK_ERROR_EXTENSION_NOT_PRESENT` on a
  struct it does not know, so it must know `VkHaikuSurfaceCreateInfoMESA`.
* Stock **vkcube** (Vulkan-Tools 1.4.367 `cube.c`): `--wsi haiku` platform
  (`cube_haiku.{h,cpp}`: BApplication in its own thread, Esc/Q quit, space
  pause, `hey vkcube quit`), `vulkan-tools-cube-haiku.patch`.
* **Sascha Willems samples** (commit `4415c09b08f3`, `USE_HEADLESS`): the
  headless surface gets the view chained and a window
  (`base/haiku_window.{h,cpp}`); tinygltf without `wordexp`;
  `sascha-vulkan-haiku.patch`. Run with `-rp <dir with assets/ and shaders/>`.
* Test tree `~/beacon/vulkan/pkg/vk-test_v4.tar.gz` (sha256
  `52b97e62…f0c1`, unpacks to `~/vk-test/wsi`, own `env.sh`,
  `vk-wsi-board-test.sh`); hpkgs `~/beacon/vulkan/pkg/hpkg_v3/`:
  vulkan_loader-1.4.367-101, mesa_powervr-26.2.8-101 (+ `vk_haiku_surface.h`),
  vulkan_beacon_tests-1.4.367-101 (+ vkcube, samples in
  `apps/vulkan-samples`); libglvnd and mesa stay at hpkg_v2. hpkgs untested
  (/boot full).

Results (Orange Pi RV, test-renku-2026-12-04, GPU 594 MHz, RAM test tree;
screenshots `~/beacon/vulkan/board-logs/wsi_v1/`):

| App | Window | fps (WSI drawn rate) | Result |
|---|---|---|---|
| vkcube (stock) | 500x500 | 175 -> 166 (first run), 151 -> 130 (second) | correct cube, quits with `hey` |
| triangle | 1280x720 | 68 -> 64 | correct |
| gears | 1280x720 | 55 -> 51 (overlay says 52 fps) | correct, UI overlay fine |
| computenbody | 1280x720 | 0.5 | renders, extremely slow (see below) |
| occlusionquery | 1280x720 | - | GPU page fault at 0x0, `VK_ERROR_DEVICE_LOST` |

At most 1 frame dropped per 5 s; no crash dialogs; `hey <app> quit` ends
the apps cleanly (the window's close box takes the same path but was not
clicked: no one at the board).

### System packages for the 0.7 image: no environment variables (hpkg_v4, 2026-12-05, pending: built, fallback path board-checked, GPU path not yet run)
Work tree `~/beacon/vulkan/pkg/hpkg_v4/` (scripts and PackageInfos in
`docs/beacon/vulkan/v4/`): libglvnd-1.7.0-102, mesa-26.2.8-101,
mesa_powervr-26.2.8-102, vulkan_loader-1.4.367-102,
vulkan_beacon_tests-1.4.367-102. Installed, they need none of the test
`env.sh` variables:
* **pvr loads without `PVR_I_WANT_A_BROKEN_VULKAN_DRIVER`** on Haiku for
  BVNC 36.50.54.182 only (`pvr_physical_device.c`, "Beacon" comment); one
  `INFO: powervr: ... Beacon's system Vulkan driver` line per process,
  silenced by `MESA_VK_IGNORE_CONFORMANCE_WARNING=1`. Patch:
  `v4/mesa-beacon-system-driver.patch` (source tree `mesa-26.2.8-wsi_v2`).
* **Default paths, no variables:** ICD in `add-ons/vulkan/icd.d` (the loader
  searches that under every `B_FIND_PATH_ADD_ONS_DIRECTORY`: home and system,
  non-packaged and packaged; seen with `VK_LOADER_DEBUG=driver`), EGL vendor
  JSON + `libEGL_mesa` in `add-ons/opengl/egl_vendor.d` (libglvnd's built-in
  Haiku list), `drirc.d` in `data/` (Mesa built `--datadir=data`).
* **GL default = Zink on the JH7110:** Mesa's Haiku EGL (`egl_haiku.cpp`)
  tries zink first when `GALLIUM_DRIVER` and `LIBGL_ALWAYS_SOFTWARE` are unset
  and `/dev/gpu/powervr_jh7110` exists; if zink finds no usable Vulkan
  device it prints `EGL: zink found no usable Vulkan device, using softpipe`
  and uses softpipe. Without the node (VF2 Lite / JH7110S, other boards) it
  goes straight to softpipe and never loads Vulkan. Opt out per program:
  `GALLIUM_DRIVER=softpipe` or `LIBGL_ALWAYS_SOFTWARE=1`.
* **Board check 2026-12-05** (`v4/vk-v4-noenv-board-test.sh`, RAM folder,
  only `LIBRARY_PATH` + links from `~/config/non-packaged/add-ons`): the
  loader found the ICD by itself; the GPU could not start on that boot
  (`start failed: Out of memory`, the firmware heap issue below; running
  kernel predates the fix), so vulkaninfo found no GPU, and GLTeapot fell
  back to softpipe as designed (also with Netfarer's bundled libGL first).
  Still to check after a reboot into a fixed kernel: vulkaninfo/vkcube/
  GLTeapot-on-zink without variables.
* **Netfarer:** see FINDINGS "Vulkan/GL system packages": the system
  libEGL makes Netfarer's WebGL start working (through Mesa, zink on the
  GPU).

### Presentation speed: frames synced once per frame, not around every job (2026-12-06, confirmed on the board)
**Seen (games agent, Orange Pi RV):** chocolate-doom on SDL2's GL renderer
(Zink) at 1920x1080 was slow, and a 5 s `profile` put nearly all its time in
the kernel: Zink's flush-queue thread `zfq0` 947 ms kernel / 18 ms user, the
game thread 767 ms kernel / 168 ms user, app_server ~200 ms.

**Why (from the source):**
* The winsys submits **synchronously**: every `POWERVR_SUBMIT_JOBS` is followed
  by a `POWERVR_WAIT` for it (`pvr_haiku_submit_and_wait()`), and the kernel
  runs `sync_mapped_buffers()` at **both**: a Flush64 store (60.5 ns) for every
  64-byte line of every buffer that `needs_sync()`.
* Driver-own buffers are uncached and HOST_CACHED Vulkan memory is synced only
  while mapped (that part was already right), but **imported** areas
  (`POWERVR_IMPORT_AREA`) were always synced. Those are exactly the presented
  frames: EGL's shared GL frames (`haiku_create_color()`, up to 4) and the WSI
  swapchain bitmaps, 8 MiB each at 1080p. With 2-4 frames imported, each
  submit and each wait walked 16-32 MiB (1 MiB = 16384 lines = ~1 ms), so
  ~32-64 ms of kernel time per job (submit + wait), several jobs per frame. GL paid this in `zfq0` (submits+waits)
  and the WSI/EGL threads.
* EGL already presented without a CPU copy (GPU renders into the linear frame
  that is the BBitmap's own area); the WSI already blits on the GPU into the
  bitmap. No CPU copy of the frame is left on either path (the CPU-copy
  fallbacks stay for drivers without host-memory import).

**Change (kernel API version 3, compatible; Mesa hpkg_v5):**
* `POWERVR_IMPORT_CLIENT_SYNC` (in the former `reserved` field of
  `powervr_import_area`): the import is synced once at import time and then
  left out of the per-job sync; the client syncs it.
* `POWERVR_SYNC_MEMORY`: write back + invalidate a range, either of a buffer
  (handle) or of wired memory of the caller's team (address; works on any open
  file of the device, outside the device lock).
* `powervr_statistics` gains `submits`, `waits`, `client_sync_megabytes`,
  `client_sync_milliseconds` (from `reserved`); `powervr_test sync` checks the
  new calls and times an 8 MiB sync.
* Mesa (`src/mesa-26.2.8-wsi_v3`, patch `docs/beacon/vulkan/v5/mesa-gpu-present.patch`):
  the pvr winsys passes `POWERVR_IMPORT_CLIENT_SYNC` when the area's name holds
  `[pvr-csync]` and the kernel is version 3; pvr's
  `vkFlushMappedMemoryRanges`/`vkInvalidateMappedMemoryRanges` now sync such
  buffers (`buffer_sync` winsys op; no-ops for everything else, which the
  kernel keeps in step). The WSI names its bitmap areas
  `vulkan frame [pvr-csync]` (it already called vkInvalidateMappedMemoryRanges
  after each copy). EGL names its shared frames `GL frame [pvr-csync]` only
  when it could open the device with interface 3, and invalidates the frame
  (`POWERVR_SYNC_MEMORY` by address) after the frame's fence, before
  `SetBitmap()`. Result: one 8 MiB walk per presented frame (~8 ms of CPU at
  1080p) instead of 16-32 MiB per submit and per wait.
* Old kernel + new Mesa: the flag is ignored (old kernels never read the
  field), frames stay kernel-synced, behaviour as before. New kernel + old
  Mesa: no area is marked, behaviour as before.
* Opt-out: `HAIKU_EGL_KERNEL_SYNC=1` (EGL leaves syncing to the kernel).
  `HAIKU_EGL_FPS=1` prints swaps/s and ms per swap every 5 s.
* Limitation: a CPU read of the window's own back buffer through Zink
  (glReadPixels mapping the linear frame directly) between rendering and the
  swap could see stale cache lines; screenshots through app_server are fine.

**Outputs:** Mesa build `~/beacon/vulkan/build/mesa_wsi_v3` (stage
`stage/mesa_wsi_v3`); packages `~/beacon/vulkan/pkg/hpkg_v5/` (mesa-26.2.8-102,
mesa_powervr-26.2.8-103; libglvnd, vulkan_loader and vulkan_beacon_tests copied
from hpkg_v4); test image
`~/beacon/images/test-gpupresent-2026-12-06/beacon-test-gpupresent-2026-12-06-riscv64.mmc.image`
(sha256 `981279910b2be8b8f1e1f5d630071f7ca6c17ed93df736950686b0b45343c42b`,
script `~/beacon/local-build/test-gpupresent_v1/build-test-gpupresent.sh`).
Board measurement: `~/beacon/vulkan/pkg/gp-test_v1.tar.gz` unpacks to
`~/gp-test` (new pvr ICD + libEGL_mesa, `powervr_test_v3`,
`board-present-measure.sh <label> [sys|dir]`: GLTeapot and vkcube at
1920x1080, 5 s `profile -a -k`, `powervr_test stats` before and after, logs in
`~/gp-logs/<label>`). On the old kernel, `dir` mode is the "before" figure
(the flag is ignored there, so frames are still synced per job) and adds
the swap counters.

**Measured (test-gpupresent image, 2026-12-06/07):** the kernel time is gone,
but Doom at 1080p was still 18 fps windowed and 0.1-8 fps fullscreen. The
next section has the causes that were found after that.

### Presentation speed, part 2: SDL warp loop, punch-through shaders, pipelining, 594 MHz (2026-12-07, test-gpu594 image)
Measured on the Orange Pi RV with the chocolate-doom 1080p `-timedemo demo3`
and `HAIKU_EGL_FPS=1` / `PVR_HAIKU_JOBLOG=1`:

| Step | Doom 1080p window | Doom fullscreen |
|---|---|---|
| test-gpupresent image (hpkg_v5, libsdl2-100) | 18 fps (render pass 43 ms) | 0.1-8 fps |
| libsdl2 2.32.10-102 (warp loop fix) | 18 fps | 16.4 fps |
| + pvr opaque fragment shaders (mesa_powervr-104) | 28 fps (render pass 23.5 ms) | |
| + pipelined EGL + asynchronous winsys (hpkg_v6) | 34 fps | 26.7 fps |
| same, GPU at 594 MHz | 47.7 fps | |

Other numbers (1080p): `sdlfill rect` 33.6 -> 6.2 ms per frame, `sdlfill
tex` 61 -> 34 ms, vkcube render pass 13.1 -> 9.9 ms (37 fps; the WSI copy
adds 10.5 ms of transfer jobs).

* **SDL relative mouse warp loop** (fullscreen only): Doom grabs the mouse in
  relative mode; SDL's Haiku backend warps the pointer back to the centre on
  every mouse move, and the warp itself arrives as a (0,0) move, which warps
  again. The window thread then spent its time on warps. Fix: ignore (0,0)
  moves in relative mode (`src/main/haiku/SDL_BApp.h`; 101 patched a stale
  copy in `src/video/haiku/` and changed nothing).
  `docs/beacon/games/patches/libsdl2-2.32.10-beacon-mouse-warp-loop.patch`.
* **Every draw was punch-through.** pco adds run-time sample-mask and
  alpha-to-coverage code plus ISP feedback to every user fragment shader, so
  every object is `ROGUE_TA_PASSTYPE_PUNCH_THROUGH` and loses the hidden
  surface removal of opaque objects. Fix: `pco_fs_data.trivial_ms`, set by
  `pvr_arch_pipeline.c` when the multisample state is static and trivial (one
  sample, no sample shading, mask bit 0 set, no alpha-to-coverage/one); then
  no a2c lowering, no sample check, and no feedback when the shader has no
  discard and writes no depth. `PVR_BEACON_FULL_MS_CHECKS=1` restores the old
  shaders.
* **VK_EXT_color_write_enable made Zink read the framebuffer.** Zink makes
  color write enable dynamic whenever the extension is there; pvr implements
  that with a framebuffer fetch (translucent pass). The extension and feature
  are off on Haiku unless `PVR_BEACON_COLOR_WRITE_ENABLE=1`.
* **Pipelined EGL presentation:** a presenter thread per window surface waits
  for the frame's fence, syncs it and calls `SetBitmap()`, while the app
  renders the next frame into a third shared frame. The st does not create a
  new back buffer when `textures[BACK_LEFT]` is NULL, so swap creates the
  third one itself (without that, the window stayed black).
  `HAIKU_EGL_SYNC_PRESENT=1`: synchronous as before. Depth/stencil are
  invalidated at swap (`HAIKU_EGL_KEEP_ANCILLARY=1` keeps them; no measurable
  gain, kept because it is allowed by the spec).
* **Asynchronous winsys submits:** jobs are queued without waiting; the
  submit's vk_syncs stay pending on the last job and a wait on them is a
  `POWERVR_WAIT` in the kernel (polled with timeout 0 for `is_signaled`).
  A render waits for the previous render that used the same HWRT data (Mesa
  alternates two); contexts and datasets wait for their last job before they
  are deleted; `B_WOULD_BLOCK` (128 jobs in flight) retries every 1 ms.
  `PVR_HAIKU_SYNC_SUBMIT=1`: synchronous as before. `PVR_HAIKU_JOBLOG=1`
  prints jobs per second, their GPU time and the CPU time spent in waits
  before submits.
* **Where the time goes now:** at 396 MHz the GPU is the limit (render pass
  ~23.5 ms and busy most of the time, Zink still waits ~840 ms/s before
  submits for earlier work). Fullscreen is slower than the window because
  app_server copies the 1080p frame twice; the scan-out path (GPU renders
  into DC8200 buffers, flip at vsync) is next. Texture sampling is still
  slow (~13 ns per pixel, 22-temp `smp` with a nullDescriptor branch).
* **594 MHz with a thermal limit** (kernel, see the driver README "Thermal
  limit"): the GPU starts at 594 MHz; a thread reads the SoC temperature
  from jh7110_thermal (new module `drivers/power/jh7110_thermal/temperature_v1`)
  and steps 594 -> 396 -> 297 -> 198 MHz at >= 70 C (held 5 s; >= 80 C goes
  straight to 198), back up one step below 62 C after 15 s. The divider is
  changed only while the GPU is idle (forced after 3 s), the firmware's
  `core_clock_speed` follows. No temperature: 396 MHz. `core_clock_mhz` in
  the driver settings still sets the clock (and the top level);
  `thermal_limit false` turns the limit off. Clock changes go to syslog, at
  most one line per 30 s. Temperature reading reuses RenkuOS's jh7110_thermal
  (MIT, credited in THIRD_PARTY.md). Board soak test (10 min of vkcube/Doom
  with temperature + clock logging) pending after the image is flashed.

**Outputs:** Mesa `~/beacon/vulkan/src/mesa-26.2.8-wsi_v4`, build
`build/mesa_wsi_v4`, stage `stage/mesa_wsi_v4`; packages
`~/beacon/vulkan/pkg/hpkg_v6/` (mesa-26.2.8-103, mesa_powervr-26.2.8-104,
the rest copied from v5); patch against v3
`docs/beacon/vulkan/v6/mesa-gpu-present-v6.patch`, script
`docs/beacon/vulkan/v6/make-packages_v6.sh`; games `~/beacon/games/pkg_v4`
(libsdl2-102); image script
`~/beacon/local-build/test-gpu594_v1/build-test-gpu594.sh`. Backups:
`~/beacon/archive/gpu-present_2026-12-06/`.

### Fullscreen scan-out: the GPU renders into DC8200 overlay buffers (2026-12-07, board-tested on test-scanout-2026-12-07)
* **When:** a pipelined EGL window surface of a BGLView whose view covers the
  screen of the active window (same size as the screen mode) gets its frames
  from `dc8200_overlay`'s scan-out pool. The GPU renders into them, and the
  presenter thread FLIPs the overlay plane (above the desktop, not keyed)
  instead of `SetBitmap()`. app_server copies nothing.
* **Switching:** frames change kind at swaps (the next back buffer is made
  in the wanted kind), so going in or out takes two swaps.
  * The overlay hides as soon as the window may have lost the screen: libGL's
    BGLView window filter calls EGL's listener on deactivation, move, resize,
    screen, workspace or minimize, from the window thread.
  * libGL is also asked every 30 swaps (`beacon_hgl_scanout_query`, never
    blocks).
  * Back in a window, the overlay goes after the first shared frame is shown.
* **Safety:**
  * Closing the device (team exit, crash, kill -9) hides the overlay and
    restores the registers in the driver.
  * A hung client is caught by the driver's 2 s flip watchdog, and the next
    FLIP shows the overlay again.
  * A buffer is reused only after `WAIT_FLIP` saw the flip that replaced it
    latched, so frames never tear and are paced to the display.
* **Fallback (normal path):**
  * `/dev/misc/dc8200_overlay` missing (other boards) or busy (a video player
    has it);
  * driver older than version 3, or the scan-out pool not allocatable;
  * old powervr_jh7110 (import refused) or a stride mismatch;
  * libGL without the scan-out functions;
  * a surface that is not pipelined;
  * `HAIKU_EGL_NO_SCANOUT=1`.
  Any failure while making a scan-out frame turns scan-out off for the
  surface.
* **Costs and limits:**
  * The 25 MiB scan-out pool comes from the Beacon DMA pool at the first
    fullscreen GL app and stays.
  * The software cursor and other apps' popups that do not take the focus are
    hidden while the overlay is up.
  * While scan-out is lost but the app has not swapped yet, the window shows
    the last shared frame.
* **Outputs:**
  * libGL: `~/beacon/vulkan/src/libglvnd-v1.7.0-scanout_v1`, build
    `build/libglvnd_scanout_v1`, stage `stage/libglvnd_scanout_v1` (two new
    exported C functions, no other ABI change).
  * Mesa: `~/beacon/vulkan/src/mesa-26.2.8-wsi_v5` (EGL only; build
    `build/mesa_wsi_v5`, the v4 build dir moved).
  * Kernel: `dc8200_overlay` v3 and `powervr_jh7110` (import of alias maps).
  * Not packaged yet; needs an image with both kernel drivers.
* **Board test plan:**
  1. Doom fullscreen 1080p, with syslog showing `line counter: bits ...`
     and `scan-out pool`.
  2. Measure fps.
  3. Alt-tab or an alert while Doom runs: the overlay must go at once.
  4. `kill -9` Doom: the desktop comes back.
  5. SIGSTOP Doom: the overlay goes after 2 s.
  6. Netfarer video open, then Doom: falls back.
  7. GLTeapot windowed: unchanged.

* **Board results (test-scanout-2026-12-07, 594 MHz, Chocolate Doom
  `-timedemo demo3`, swaps/s from `HAIKU_EGL_FPS=1`):** scan-out engages
  (syslog: no usable line counter, timed `WAIT_FLIP` fallback).

  | Run | before the two fixes below | with them (test libraries) |
  |---|---|---|
  | fullscreen `-nosmoothscale`, scan-out | 46 | 48.9 |
  | fullscreen `-nosmoothscale`, copy path (`HAIKU_EGL_NO_SCANOUT=1`) | 34 | 50.5 |
  | fullscreen, default smooth scaling, scan-out | 10.4 | 23.0 |
  | window 1920x1080 `-nosmoothscale` | 38.5 | 55.8 |
  | window 1920x1080, smooth scaling | 12 | 24.2 |

  Fullscreen scan-out then waited ~17.9 ms per swap for the previous frame:
  the presenter held one frame at a time and waited for the GPU fence, the
  FLIP and `WAIT_FLIP` before taking the next.
* **Presenter rework (mesa-26.2.8-106):** the presenter frees its slot right
  after the FLIP (`scanout_flip_pending`), and the swap waits for the latch
  only just before flushing a frame whose back buffer is still on screen, so
  the game's CPU work overlaps the latch wait. Fullscreen `-nosmoothscale`:
  51.8 swaps/s on scan-out vs 50.6 on the copy path. Per swap: flush
  0.02 ms, previous frame 1.6 ms, scan-out latch 15.1 ms. Caveat: an app that
  flushes in the middle of a frame lets the GPU write the old buffer before
  the latch (at most one torn frame).
* **What limits scan-out now (kernel):** this board has no usable line
  counter, so `WAIT_FLIP` waits a frame period + 1 ms (17.7 ms) after every
  flip. With 3 scan-out buffers, frame N+2 cannot start rendering until
  17.7 ms after flip N, which caps it near 52.
* **Four scan-out buffers (maintainer's choice, test-60fps-2026-12-07,
  confirmed: 53.2 swaps/s, up from 51.8; not yet 60):** `dc8200_overlay`'s
  scan-out pool holds four 1920x1088 frames (31.9 MiB of the Beacon DMA
  pool, still taken at the first fullscreen GL app; on that image the
  syslog shows a 33,423,360-byte pool and DMA high water of 39 of 256 MiB). Mesa
  26.2.8-107 (hpkg_v10) asks for four and turns a second spare (`spare2`)
  while scan-out runs with four, so frame N+3 draws into the buffer flip N
  replaced: a frame of slack for the GPU. An older driver hands out three
  (still works, ~52 fps); `HAIKU_EGL_SCANOUT_BUFFERS=3` asks for three; the
  copy path is unchanged. "egl_haiku: fullscreen scan-out on (N buffers)"
  tells which. Packages: `~/beacon/vulkan/pkg/hpkg_v10`
  (`notes/make-packages_v10.sh`, stage `stage/mesa_wsi_v8`).
* **Presenter without WAIT_FLIP (pending, built, not on the board):** on
  test-60fps, fullscreen Doom (-nosmoothscale -timedemo demo3, 60 s) logged
  "scan-out on (4 buffers)", a 0.00 ms latch wait and 16.5 ms per swap, all
  of it waiting for the previous frame. That wait was the presenter: after
  every flip it slept in the timed `WAIT_FLIP` (one period + 1 ms = 17.7 ms)
  before it took the next frame, so it could never show 60. Mesa
  26.2.8-108 (hpkg_v11, `notes/make-packages_v11.sh`, stage
  `stage/mesa_wsi_v9`) drops that sleep. The buffer a flip replaces is
  never scanned out after the next vsync, so the presenter records "free at
  flip time + period + 1 ms" for it (the period comes from the driver through
  `WAIT_FLIP` with a timeout of 0). A swap snoozes until that time only
  before flushing into that buffer. `HAIKU_EGL_SCANOUT_WAIT_FLIP=1` restores
  the old presenter.

### Presentation speed, part 3: SPM scratch buffer reuse and asynchronous swap flush (2026-12-07, test libraries on the board; packaged in hpkg_v8)
* **SPM scratch buffer (Mesa pvr, `src/imagination/vulkan/pvr_spm.c`):**
  pvr keeps one partial-render scratch buffer and reused it only for the
  exact same size. Zink makes a render state per render, so Chocolate Doom's
  smooth scaling (upscaled texture, then the window: two sizes per frame)
  freed and allocated a 6-8 MiB buffer twice per frame (strace: ~15
  `CREATE_BUFFER` per frame; profile: kernel memset, `pvr_mmu_map`,
  `CacheSync`). Now a big enough buffer is reused. 10.4 -> 20.8 swaps/s
  fullscreen smooth scaling.
* **Asynchronous swap flush (`st_manager.c`, `frontend/api.h`,
  `egl_haiku.cpp`):** Zink's flush waited until its submit thread had
  submitted, and the powervr winsys waits for job dependencies (upload
  transfer before the render) on the CPU while submitting, so each swap
  blocked for the whole GPU frame (~20 ms in a pthread condition). A private
  `ST_FLUSH_ASYNC` maps to `PIPE_FLUSH_ASYNC`; the EGL swap uses it for
  pipelined frames, and the presenter waits for the fence as before.
  `HAIKU_EGL_SYNC_FLUSH=1` turns it off. `MESA_VK_ENABLE_SUBMIT_THREAD=1`
  alone did not help.
* **Where the rest goes:** the GPU is the limit now. `powervr_test perf`
  shows the fragment unit 57-75% busy; one full-screen 1080p pass costs about
  5-6 ms of fragment time (vkcube 1080p: 12.7 ms per frame, scaling with
  pixels; window-size sweep with smooth scaling: 68 / 46 / 31 / 20 swaps/s at
  640x400 / 960x600 / 1280x800 / 1920x1080). Doom's two transfers per frame
  are only 320x200 (upload and blit; `PVR_HAIKU_CMDLOG=1`).
* **New diagnostics (environment, off by default):** `PVR_HAIKU_BOLOG=<KiB>`
  logs GPU buffer allocations of at least that size with the caller offset;
  `PVR_HAIKU_CMDLOG=1` logs the first 400 transfer commands with sizes.
* **Outputs:** `~/beacon/vulkan/src/mesa-26.2.8-wsi_v5` (pvr_spm.c,
  pvr_blit.c, pvr_bo.c, pvr_device.c, winsys/haiku/pvr_haiku_bo.c,
  st_manager.c, frontend/api.h, egl_haiku.cpp), build `build/mesa_wsi_v5`.
  Board test copies in `~/gp6` (`VK_ICD_FILENAMES`,
  `__EGL_VENDOR_LIBRARY_FILENAMES`).
  Packages: `~/beacon/vulkan/pkg/hpkg_v8` (mesa-26.2.8-106,
  mesa_powervr-26.2.8-105; libglvnd-1.7.0-103, vulkan_loader and
  vulkan_beacon_tests copied from hpkg_v7), made by
  `~/beacon/vulkan/notes/make-packages_v8.sh` from `stage/mesa_wsi_v6`
  (copy in `docs/beacon/vulkan/v8/`). Backups in
  `~/beacon/archive/gpu-present_2026-12-06/scanout_orig/`.

### Presentation speed, part 4: GPU memory leak in transfer jobs; board checks (2026-12-07, hpkg_v9)
* **Leak (Mesa pvr):** transfer jobs are built at submit time and their GPU
  memory (PDS programs, general suballocations) went on the command buffer's
  `bo_list`, freed only at reset/free. The Haiku WSI's copy-to-linear command
  buffers are recorded once and submitted every frame, so vkcube leaked ~28
  suballocator pages of 128 KiB per second (~3.6 MB/s). The kernel's
  per-client buffer list grew with it: every ioctl got slower (SUBMIT 176 ->
  449 us, MAP 233 -> 1222 us in 4 min), `sync_mapped_buffers()` walked
  thousands of buffers per submit (cache-sync time +3-4 s per 30 s at a flat
  byte count) and vkcube's rate halved in 10 minutes at a flat 56 C.
* **Fix:** each transfer sub-command keeps what its last submission
  allocated (`submit_bo_list`) and frees it at its next submission (a command
  buffer without SIMULTANEOUS_USE is never resubmitted while pending) or with
  the sub-command. `pvr_arch_job_transfer.c`, `pvr_cmd_buffer.h`,
  `pvr_arch_cmd_buffer.c`, `pvr_job_transfer.h`. After 10 s of vkcube: live
  suballocations 1361 -> 121, 128 KiB pages 414 -> 8; 4 minutes at 96-100
  fragment jobs/s (was 96 -> 69).
* **Found with:** `PVR_HAIKU_LEAKLOG=1` (allocations and final frees of
  `pvr_bo`, suballocations, control streams and command-buffer owners, with
  caller offsets and the library base; off by default), strace `-T` timings
  per ioctl, `powervr_test stats` over time.
* **Doom (Zink) was not affected:** a 10-minute fullscreen Chocolate Doom
  session (scan-out, attract demos at the 35 fps cap) stayed at 59.4% GPU
  busy, ~105 fragment jobs/s and 606 ms/s of CPU waits throughout.
* **Thermal soak:** 10 minutes of vkcube 1920x1080 at 594 MHz: 54.9 -> 56.5
  C peak, no clock step (limit at 70 C).
* **Scan-out failure tests (hpkg_v8 code, logs; visual check by the
  maintainer):** alert over fullscreen Doom hides the overlay and closes the
  device, scan-out returns after it; `kill -9` -> "overlay hidden, registers
  restored"; SIGSTOP -> "watchdog: no flip for 2000 ms, overlay hidden",
  shown again after SIGCONT; overlay busy (`dc8200_overlay_test stream`) ->
  copy path, scan-out taken once the device is free (30-swap re-check);
  GLTeapot windowed unchanged.
* **Packages:** `~/beacon/vulkan/pkg/hpkg_v9` (mesa_powervr-26.2.8-106 new;
  the others copied from hpkg_v8), `~/beacon/vulkan/notes/make-packages_v9.sh`
  from `stage/mesa_wsi_v7` (copy in `docs/beacon/vulkan/v9/`).

**Left (next):** app_server still copies each frame (DrawBitmap into the back
buffer, then back->front into the uncached frame buffer at ~741 MiB/s, ~11 ms
per 1080p frame), and the invalidate costs ~8 ms per 1080p frame. 60 fps
full-screen at 1080p needs a direct path: GPU writes into DC8200 overlay
buffers (`dc8200_overlay` streaming pool) and flips at vsync, no CPU touch.
Also: asynchronous submits (the winsys waits for every job; a timeline-based
vk_sync would let the CPU run ahead).

### Known issues
* ~~WSI: the rate falls slowly during a run~~ fixed in
  mesa_powervr-26.2.8-106 (hpkg_v9): a GPU memory leak, see "Presentation
  speed, part 4".
* **GPU start fails with "Out of memory" after a while** (seen 2026-12-05
  after ~10 app runs, with Wave511 streams running in another test):
  `FirmwareHeap::Init` allocates 8 MiB `B_32_BIT_CONTIGUOUS` every time the
  first client opens the GPU; once memory below 4 GiB is fragmented, no new
  Vulkan app starts (vulkaninfo finds no GPU) until it frees up. Fix idea:
  allocate the firmware heap once at driver load and keep it (kernel change,
  needs an image).
* **computenbody** (Renku's "hang with 16 KB shared memory"): not a hang
  here, 0.5 fps. 16 KB of shared memory plus the 8 bytes the barrier
  lowering adds is more than 75% of `cdm_max_local_mem_size_regs` (capped at
  16 KB in the Haiku winsys), so pco moves shared memory to global memory
  (`should_spill_shmem`, `PCO_SHMEM_THRESHOLD 0.75`); the n-body inner loop
  then reads DRAM 600 M times per frame. Vulkan requires
  `maxComputeSharedMemorySize >= 16384`, so the limit can't simply be
  lowered. Experiment pending: `PVR_SHMEM_SPILL_THRESHOLD=1.01` keeps 16 KB
  on chip if the coefficient store holds it.
* **occlusionquery**: reproduced; fragment job (data master 3) faults at GPU
  VA 0, context reset, `VK_ERROR_DEVICE_LOST`. The query result buffer is in
  the vis-test heap and the kernel/Mesa stream layouts for
  `isp_oclqry_base` match; next lead: the sample's `vkCmdClearAttachments`
  inside the queried render pass and sub-commands whose
  `CR_ISP_OCLQRY_BASE` is `PVR_DEV_ADDR_INVALID` (0) while ISP visibility
  tests are on.
* Upstream (RenkuOS, Mesa side): no cross-process fences.
* Zink warns `rectangularLines` unsupported (wide-line rendering differs).
* Not tested yet: Qt Quick/RHI on GL, GPU + Wave511 video
  together, long soaks, hpkg install, VF2 / VF2 Lite.

### Netfarer WebGL through EGL as OpenGL ES (2026-12-07, confirmed on the board with mesa -110 / hpkg_v12b via override; not installed)
WebGL on desktop GL needs GLSL 1.50, and Zink on PowerVR gives GL 2.1 (GLSL
1.20). So Netfarer makes its WebGL contexts as OpenGL ES 2.0 through EGL
instead: `MOZ_WEBGL_FORCE_EGL=1` plus the pref `gfx.egl.prefer-gles.enabled`
= true. That needed Mesa's Haiku EGL to honour ES requests: mesa 26.2.8-109
in hpkg_v12; details in FINDINGS "Mesa's Haiku EGL ignored OpenGL ES
requests".
* **Board (gles_b test library, override via
  `__EGL_VENDOR_LIBRARY_FILENAMES`):** the WebGL 1 check page runs at
  ~47-55 fps with err 0. Renderer string "PowerVR SGX 540, or similar"
  (Firefox's masked name), GLSL ES 1.0. get.webgl.org shows the cube.
  Reload, iframe teardown/recreate and 60 live contexts all work; memory
  is released afterwards.
* **Limits:** WebGL 1 only (no ES 3, so no WebGL 2). No MSAA (the glvnd
  stub issue in FINDINGS).
* **Context churn:** the parent died once when Firefox terminated and
  re-initialized its EGL display (Mesa EGL stale driver pointer, then the
  runtime_loader TLS bug on the Vulkan driver reload). Fixed in mesa -110;
  the zink screen is now kept across terminate/initialize, which also saves
  the Vulkan start-up. 15-min soak, YouTube + SIGTERM, Doom/GLTeapot/vkcube
  all clean (2026-12-07).
* **Shipping:** both settings go in the Netfarer launcher (netfarer.env +
  default prefs), proposed as a new Netfarer package version.

## What's next

* **Step B follow-ups:** put the hpkgs (hpkg_v2 + hpkg_v3) into a test
  image and check them; firmware heap allocated once (start OOM);
  occlusionquery fault; computenbody spill threshold; SDL2 Vulkan on Haiku
  (haiku-pi has a patch) for games; Qt Quick on GL; WebGL in Netfarer;
  GPU + Wave511 at once.
* WSI zero-copy is in (imported bitmap). Further: present without the
  GPU blit (render straight into imported linear images) and a DC8200
  overlay/flip path for full-screen apps.
* VF2 Lite (JH7110S): test, then allow it (capped at 396 MHz).
* A GPU thermal limit, if 594 MHz is ever the default.
* Known open issues: compute shaders with 16 KB shared memory are very slow
  (spilled to global memory), occlusion queries fault at GPU VA 0, no
  cross-process fences.
