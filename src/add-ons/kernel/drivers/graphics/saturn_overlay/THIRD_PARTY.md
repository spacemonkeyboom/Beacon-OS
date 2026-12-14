<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# Third-party sources: saturn_overlay

The driver is **GPL-2.0-only**, because its register facts come from the
SpacemiT Linux Saturn DRM driver. The ioctl contract it implements
(`headers/private/drivers/video_overlay_ioctl.h`) is Beacon's own and MIT.

Sources (local copies in `~/beacon/research/k1-video_v1/sources/`, each
with a `COMMIT` file):

1. **SpacemiT Linux 6.6**, mirror `liberodark/spacemit-linux-6.6`, commit
   `ae466622b2c5661bdb2aba8b46bdfb9df6cdff27`,
   `drivers/gpu/drm/spacemit/` (`dpu/dpu_saturn.c`,
   `dpu/saturn_fbcmem.c`, `dpu/saturn_regs/*.h`, `spacemit_dmmu.c/.h`,
   `spacemit_planes.c`): **GPL-2.0**, `Copyright (C) 2023 Spacemit Co.,
   Ltd.`
2. **RT-Thread**, `RT-Thread/rt-thread` commit
   `46587195ef37c5208eafcec66be52f9441d3f7ad`,
   `bsp/spacemit/dm/graphic/framebuffer/fb-spacemit.c` and
   `hdmi-spacemit.c`: **Apache-2.0**. Used to check absolute offsets (RDMA3,
   composer 2, CTL2, ONL2 interrupt, CFG_READY trigger).
3. **SpacemiT U-Boot 2022.10**, `spacemit-com/uboot-2022.10` branch
   `k1-bl-v2.2.y` commit `3b5dc97b7e4909fe434405d222353553b2124b6a`,
   `drivers/video/spacemit/spacemit_dpu.c`: **GPL-2.0**. The exact register
   values of the desktop this driver must leave alone (RDMA3, composer 2
   layer 0, CTL2, output timing).

| File | License | What came from where |
|------|---------|----------------------|
| `saturn_regs.h` | GPL-2.0-only | Register offsets and bit fields, computed with gcc from the bitfield structs of (1) `saturn_regs/*.h` (cmps_x, rdma_path_x, prepipe_layer_proc_x, scaler_x, dpu_ctl, dpu_int, mmu, outctrl_top_x) and checked against (2) and (3). RDMA format codes and the YUV->RGB limited-range coefficient rows (`spacemit_yuv2rgb_coefs`), the RDMA layer-control word (`spacemit_plane_update_hw_channel()`), the Saturn-LE fbc line-memory sizes (`saturn_fbcmem.c`) and the TBU id rule (`spacemit_dmmu.c`) from (1). Names are Beacon's. |
| `saturn_overlay.cpp` | GPL-2.0-only | Beacon code (Haiku driver glue, pool, keyed mode, register save/restore, commit wait, watchdog, capture, FDT walk). The scaler delta/initial-phase formula follows `saturn_conf_scaler_x()` (1); the CFG_READY commit follows (2)/(3). Structure and ioctl handling follow Beacon's `dc8200_overlay.cpp` (GPL-2.0). |
| `saturn_overlay_debug.h` | MIT (Beacon) | Developer register-access ioctl, no third-party facts. |
| `Jamfile`, `README.md`, `THIRD_PARTY.md` | MIT (Beacon) | |
| `headers/private/drivers/video_overlay_ioctl.h` | MIT (Beacon) | Contract only, no register facts. |
| `src/bin/video_overlay_test/*` | MIT (Beacon) | Test tool, derived from Beacon's `dc8200_overlay_test`; uses only the ioctl header. |

Consulted, nothing copied: the vendor U-Boot and Linux device trees (`dpu`
node with `reg-names = "dsi", "hdmi"`; `spacemit,dpu-online2` with
interrupts 139/138), the SpacemiT MPP and buildroot trees.
