# linlon_k1: third-party code and facts

## Licence of the add-on

The add-on is **GPL-2.0-only**. Its decode core (MMU, firmware loader,
firmware protocol v2/v3, sessions, scheduler) is ported from the Linux
`mvx` driver for Arm China Linlon video codecs, which is the only driver
for this hardware anywhere (mainline Linux, the BSDs, Haiku, Zephyr,
NuttX, RT-Thread and U-Boot have none; survey
`~/beacon/research/k1-video_v1/REPORT.md` section 1.4).

Files and their licences:

| File | Licence | Origin |
|---|---|---|
| `linlon_ioctl.h` | MIT | Beacon; semantics of `wave511_ioctl.h` (MIT, Beacon) |
| `k1_vpu_power.cpp`, `k1_vpu_power.h` | MIT | Beacon; register facts only (below) |
| `linlon_pool.cpp`, `linlon_pool.h` | MIT | Beacon (VPU memory: NC page pool, frame/bitstream buffers) |
| `driver.cpp` | GPL-2.0-only | Beacon code; register offsets and reset order are facts from mvx `dev/mvx_hwreg.c`, `dev/mvx_dev.c` |
| `linlon_mmu.cpp`, `linlon_mmu.h` | GPL-2.0-only | port of mvx `if/mvx_mmu.{c,h}` |
| `linlon_fw.cpp`, `linlon_fw.h` | GPL-2.0-only | port of mvx `if/mvx_firmware.c` (fw_map), `if/mvx_firmware_cache.{c,h}` (header, page counts), `if/mvx_firmware_v2.c` (message queues), `if/mvx_firmware_v3.c` (regions) |
| `linlon_hw.cpp`, `linlon_hw.h` | GPL-2.0-only | port of mvx `dev/mvx_hwreg.h`, `dev/mvx_lsid.c`, `dev/mvx_dev.c` (irq_top, reset_hw) |
| `linlon_session.cpp`, `linlon_session.h` | GPL-2.0-only | port of mvx `if/mvx_session.c`, `if/mvx_firmware_v2.c` (put/get message, buffers, RPC), `dev/mvx_scheduler.c` |
| `mve_protocol_def.h` | GPL-2.0-only | verbatim copy of mvx `external/fw_v3/mve_protocol_def.h` (firmware host protocol v3) |
| `tools/linlon_host_test.cpp` | GPL-2.0-only | Beacon host test; links the ported MMU/firmware files |

Userland (`linlon_test`, the FFmpeg `*_linlon` wrappers, the Media Kit
add-on) includes only `linlon_ioctl.h` and is not bound by the GPL.

## Source of the ported code

- SpacemiT Linux 6.6 vendor tree, `drivers/media/platform/spacemit/vpu_k1x/`,
  read from the mirror https://github.com/liberodark/spacemit-linux-6.6 at
  commit ae466622b2c5661bdb2aba8b46bdfb9df6cdff27 (local copy
  `~/beacon/research/k1-video_v1/sources/spacemit-linux-6.6/`).
  The same code ships in CIX's https://github.com/cixtech/cix_opensource__vpu_driver.
- Copyright (C) 2021 Arm Technology (China) Co., Ltd.; SpacemiT changes.
- Ported: `dev/` (hwreg, lsid, scheduler), `if/` (mmu, firmware,
  firmware_cache, firmware_v2/v3, session, the NV12 part of buffer), and
  the firmware host protocol `external/fw_v3/mve_protocol_def.h`
  (protocol v2 files are not shipped by SpacemiT for this core: all 16
  firmware files report protocol 3.5). Dropped: V4L2 (`if/v4l2/`), DVFS
  (`mvx_dvfs.c`), DDR QoS, logging (`mvx_log*`), the secure path
  (`mvx_secure.c`, `mvx_mmu` dma-buf/external L2), debugfs, PCI probe,
  the encoder and AFBC paths, and the multi-session scheduler (Beacon runs
  one stream on LSID 0).
- Changes made while porting: Haiku areas instead of `alloc_page()`, kernel
  pointers kept beside bus addresses (no `phys_to_virt()`), all firmware
  memory non-cacheable instead of `dma_sync_*`, bounded waits (the Linux
  driver polls `TERMINATE` forever), a core reset when an LSID does not
  terminate, an interrupt-storm guard. Each ported file names its source
  functions in its header comment.

## The contradictory licence preamble

Every mvx file starts with this Arm China notice:

> The confidential and proprietary information contained in this file may
> only be used by a person authorised under and to the extent permitted
> by a subsisting licensing agreement from Arm Technology (China) Co., Ltd.
> ... ALL RIGHTS RESERVED ...

followed in the same comment by `SPDX-License-Identifier: GPL-2.0-only`
and the GPL notice text, which itself says "either version 2 of the
License, or (at your option) any later version". The files were
published by SpacemiT (and CIX) as part of a GPL-licensed Linux kernel
tree, and were built into a Linux kernel that is distributed under
GPL-2.0, which requires the source to be available under GPL-2.0 terms.
Beacon reads the SPDX line and the GPL text as the licence actually
granted, uses the code under **GPL-2.0-only** (the narrower of the two
GPL statements), keeps the Arm China copyright line in every ported file,
and records the contradiction here. If Arm China or SpacemiT state
otherwise, the ported core must be removed or replaced.

## Firmware

Not part of the add-on: package `k1x_vpu_firmware` (BSD-3-Clause,
SpacemiT), see `data/beacon/k1x_vpu_firmware/PROVENANCE`.

## Register facts (no code copied)

- Power domain SPT_PD_VPU: vendor `k1-x.dtsi` (`reg_pwr_ctrl = <0xa8>`,
  `bit_sleep2 = <3>`, `bit_sleep1 = <2>`, `bit_isolation = <1>`,
  `bit_pwr_stat = <1>`) and the order of vendor `x1-pm_domain.c`.
- VPU clock and reset: mainline Linux `drivers/clk/spacemit/ccu-k1.c`
  (`vpu_clk` at APMU 0xa4: divider 15:13, FC bit 21, mux 12:10, gate bit 3),
  `drivers/reset/spacemit/reset-spacemit-k1.c` (`RESET_VPU` bit 0), MPMU_ACGR
  pll1 tap bits; RT-Thread `clk_ccu-spacemit-k1x.c`, `reset-spacemit-k1x.c`
  (Apache-2.0) agree.
- VPU window 0xc0500000 + 0x10000, PLIC source 74: vendor `k1-x.dtsi`
  `linlon-v5@c0500000`.
