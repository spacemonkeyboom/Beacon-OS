<!-- SPDX-License-Identifier: MIT -->
# Beacon Vulkan userspace (PowerVR BXE-4-32): third-party code and credits

Everything here is cross-built for Haiku riscv64 on the Linux laptop. Build
scripts: `notes/` (WSI ones in `wsi/` here). Beacon's own scripts and test apps are MIT.

| Component | Version / source | Licence | Notes |
|---|---|---|---|
| Mesa | 26.2.8 release tarball, archive.mesa3d.org, sha256 `58878dba…cbcf` (= RenkuOS recipe), GPG-signed by Eric Engestrom (key 57551DE15B968F6341C248F68D8E31AFC32428A6), signature verified | MIT (most files; see Mesa docs/license.rst) | headers kept unchanged |
| RenkuOS Mesa patchsets | RenkuOS/Source draft PR #730 head `cfc30217122e`, `3rdparty/haikuports/sys-libs/mesa/patches/`: mesa-26.2.8, -zink, -pvr-performance, -gl-direct (in research/renku-mars_v1/mesa-pr730/) | MIT ("Copyright 2026 The RenkuOS authors", winsys files `SPDX-License-Identifier: MIT`; based on Imagination's MIT pvr code) | author atomozero; renderdoc Haiku patch by Augustin Cavalier (HaikuPorts) |
| Haiku winsys | `src/imagination/vulkan/winsys/haiku/*` from the patchset above | MIT | carries a copy of the powervr_jh7110 ioctl header (ABI v2) |
| libglvnd | 1.7.0 tarball (gitlab.freedesktop.org), sha256 `2b6e15b0…2f3d` | MIT-style (NVIDIA) | + HaikuPorts patch (Alexander von Gluck), + RenkuOS rev 5 patch 2 (atomozero, PR #726 head `33c1ec8b6553`; its meson.build hunk with a local path dropped), + Beacon riscv64 patch |
| Vulkan-Headers | 1.4.367 (KhronosGroup), sha256 `0df7d58b…6f70` | Apache-2.0 OR MIT | HaikuPorts patchset (Joachim Mairböck) |
| Vulkan-Loader | 1.4.367 (KhronosGroup), sha256 `f70da1e3…02b7` | Apache-2.0 | HaikuPorts patchset (Haiku port, FindDirectory search paths) |
| Vulkan-Tools (vulkaninfo) | 1.4.367 (KhronosGroup), sha256 `fcef91ae…8879` | Apache-2.0 | unmodified |
| Haiku Vulkan WSI (Mesa) | haiku-pi project's Mesa fork <https://github.com/haiku-pi/mesa>, branch `rpi4`, commit `7ecda74bc02d`: `src/vulkan/wsi/wsi_common_haiku.cpp`, `vk_haiku_surface.h` and the hooks in `wsi_common*.{c,h}`, `wsi_common_headless.c`, `src/vulkan/meson.build` | MIT (file headers "Copyright 2026, Haiku, Inc. ... MIT License") | Beacon changes: bitmap area `B_FULL_LOCK` (POWERVR_IMPORT_AREA needs it), pvr `PVR_USE_WSI_PLATFORM` for `VK_USE_PLATFORM_HAIKU_MESA`; tree `src/mesa-26.2.8-wsi_v1`, patch `notes/mesa-haiku-wsi.patch` |
| Vulkan-Loader Haiku view surface copy | Beacon patch `notes/vulkan-loader-haiku-view-surface.patch` (same idea as the haiku-pi loader patch) | Apache-2.0 (loader) | lets `VkHaikuSurfaceCreateInfoMESA` through `vkCreateHeadlessSurfaceEXT` |
| vkcube (stock) | Vulkan-Tools 1.4.367 `cube/` + Beacon Haiku platform (`--wsi haiku`, `cube_haiku.{h,cpp}`, gettime/main guards); patch `notes/vulkan-tools-cube-haiku.patch` | Apache-2.0 (cube), MIT (Beacon files) | |
| Sascha Willems Vulkan samples | <https://github.com/SaschaWillems/Vulkan> commit `4415c09b08f3` (built with `USE_HEADLESS`) + Beacon Haiku window (`base/haiku_window.{h,cpp}`, view surface chain); patch `notes/sascha-vulkan-haiku.patch` | MIT (samples); Beacon files MIT | assets from <https://github.com/SaschaWillems/Vulkan-Assets> `a27c0e584434` (Roboto-Medium Apache-2.0; glTF sample models / textures per that repo's README) |
| GLTeapot | Haiku `src/apps/glteapot` (unchanged) | see its LICENSE | built with a gluPerspective shim (testapp/glteapot) |

Host-only build tools (not shipped): mesa_clc, vtn_bindgen2, pco_clc from the
same patched Mesa tree, linked against Debian trixie LLVM/clang 19 and
LLVMSPIRVLib 19.1 / SPIRV-Tools / glslang .debs extracted in user space
(`notes/host-debs.sha256`).

Credit: the PowerVR Vulkan-on-Haiku work (kernel driver, winsys, Zink EGL path,
performance patches) is by **RenkuOS** (atomozero), <https://github.com/RenkuOS/Source>.
