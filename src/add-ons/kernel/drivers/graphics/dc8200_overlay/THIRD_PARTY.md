<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# Third-party sources: dc8200_overlay

Source: the VeriSilicon DRM driver in the StarFive Linux tree
(`https://github.com/starfive-tech/linux`, branch
`JH7110_VisionFive2_6.12.y_devel`, commit
`4cecf169f38eb94b40e307f5f870055e4d9d64f1`,
`drivers/gpu/drm/verisilicon/`), **GPL-2.0**, `Copyright (C) 2020
VeriSilicon Holdings Co., Ltd.` A copy, with SHA256SUMS, is in
`~/beacon/refs/dc8200-vs-drm-2026-12-04/`.

| File | License | What came from where |
|------|---------|----------------------|
| `dc8200_regs.h` | GPL-2.0-only | Register offsets and bit positions (`vs_dc_hw.h`; bits from `plane_commit()`, `plane_ex_commit()`, `dc_hw_enable_shadow_register()` in `vs_dc_hw.c`), format codes (`enum dc_hw_color_format`), blend values, the `YUV601_2RGB`/`YUV709_2RGB` tables and the `horKernel`/`verKernel` scaler tables (copied value for value). Names are Beacon's. |
| `dc8200_overlay.cpp` | GPL-2.0-only | Beacon code. The commit bracket and write order follow `vs_dc_commit()` (`vs_dc.c`) and `plane_ex_commit()`/`plane_commit()`; the scale-factor formula follows `calc_factor()` (`vs_dc.c`). Haiku driver glue, Flush64 handling, the keyed (z-swap) mode, register restore and the benchmark are Beacon's. |
| `dc8200_overlay_ioctl.h` | MIT (Beacon) | ioctl contract, no third-party facts. |
| `Jamfile`, `README.md`, `THIRD_PARTY.md` | MIT (Beacon) | |
| `src/bin/dc8200_overlay_test/*` | MIT (Beacon) | Test app; uses only the ioctl header. |

Also consulted, nothing copied: vendor U-Boot `drivers/video/starfive/sf_vop.c`
(GPL-2.0+, `refs/jh7110/u-boot-orangepi-full`). It confirmed the plane
z/display layout that the loader's `BEACON_DC_REPLAY` already sets up.
