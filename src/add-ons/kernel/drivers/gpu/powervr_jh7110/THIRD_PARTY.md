<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# Third-party sources: powervr_jh7110

This driver is **not Beacon's own code**. It was copied from **RenkuOS**
(<https://github.com/RenkuOS/Source>, tree
`9cf5267739df2bc32b8f3803a4504a0d2c57ba48`; driver PRs #712
`2432adf88dcba8b859d08a515b2e6638308e651c` and #719
`cd67ef0506bdfffdf0fa94771fe8a0581c8e4e0c`, firmware image check
`dd332ae2f7`), written by the RenkuOS contributor atomozero on a Milk-V
Mars. File headers, copyright lines and SPDX tags are kept as they were.

| Files | Licence | Origin |
|-------|---------|--------|
| `driver.cpp`, `PowerVRDevice.cpp`, `PowerVRDevice.h`, `rogue/linux_compat.h`, `Jamfile`, `../Jamfile`, `headers/private/drivers/powervr_jh7110.h`, `src/tests/add-ons/kernel/drivers/powervr_jh7110/*` | MIT, "Copyright 2026, The RenkuOS authors" | RenkuOS (new code) |
| `rogue/pvr_*.cpp`, `rogue/pvr_*.h` | `GPL-2.0-only OR MIT`, "Copyright (c) 2023 Imagination Technologies Ltd." (+ RenkuOS for the ported files) | Ported by RenkuOS from Linux `drivers/gpu/drm/imagination` (pvr_fw*.c, pvr_mmu.c, pvr_context.c, pvr_queue.c, pvr_free_list.c, pvr_hwrt.c, pvr_job.c, pvr_stream*.c, firmware interface headers). Beacon uses them **under MIT**; the dual SPDX tag stays in every file. |
| `fdt.c`, `fdt_ro.c`, `fdt_strerror.c` (built from `src/libs/libfdt`) | BSD-2-Clause OR GPL-2.0+ | libfdt, already in the tree |

The power-up of Rascal and Dust through `RGX_CR_POWER_EVENT` before the
reset is released (`PowerVRDevice::_StartFirmware()`) comes from **Icenowy
Zheng** and **Dominique Belhachemi** ("drm/imagination: power up
rascal+dust via RGX_CR_POWER_EVENT on BXE-4-32",
<https://github.com/domibel/linux/tree/powervr_on_jh7110_visionfive2_v7.3-rc5>),
as credited in the RenkuOS source.

## Beacon changes (MIT)

Marked "Beacon" in the files:

* `PowerVRDevice.cpp`: the SYS CRG resets (21, 22, 27) go through the
  `jh7110_clock_reset` module (`set_sys_resets()`), under its spinlock, so
  they no longer race with the other drivers that read-modify-write the
  same reset words (wave511_jh7110, pwmdac_jh7110, ...). Without the module
  it falls back to RenkuOS' local read-modify-write.
* `PowerVRDevice.cpp`: default GPU clock 396 MHz (PLL2 / 3) instead of
  594 MHz; `core_clock_mhz 594` in `~/config/settings/kernel/drivers/powervr_jh7110`
  selects 594 MHz.
* `PowerVRDevice.cpp`, `PowerVRDevice.h` (2026-12-05): the 8 MiB firmware
  memory (`FirmwareHeap`) is allocated once, from the Beacon DMA pool
  (`BEACON_DMA_LONG_LIVED`) when it is there, else a `B_32_BIT_CONTIGUOUS`
  area as before, and kept across GPU power-down/up until the driver
  unloads. `FirmwareHeap::Clear()` (new) forgets the allocations at
  power-down; `Init()` reuses and zeroes the memory at power-up. RenkuOS
  took a fresh contiguous run on every first `open()`, which failed with
  `start failed: Out of memory` once low memory was fragmented.
* `driver.cpp`: `init_hardware()` also refuses a JH7110S (VisionFive 2
  Lite) until it is tested there.
* `driver.cpp`, `headers/private/drivers/powervr_jh7110.h`,
  `powervr_test.cpp` (2026-12-06, API version 3): `POWERVR_IMPORT_CLIENT_SYNC`
  imports are left out of the cache sync around every job and synced by
  the client with the new `POWERVR_SYNC_MEMORY` (buffer range or wired user
  range); four more statistics; `powervr_test sync`. Version 1/2 clients
  are unchanged (the flag lives in the former reserved field).

* `driver.cpp`, `PowerVRDevice.cpp`, `PowerVRDevice.h` (2026-12-07): GPU
  thermal limit. 594 MHz by default, lowered step by step when the SoC is
  hot and raised when it cools, with the temperature from RenkuOS's
  `jh7110_thermal` sensor driver (MIT, in this tree; Beacon added a
  temperature module to it). The idea of a divider-only clock step with
  hysteresis follows that driver's CPU guard and RenkuOS' cpufreq module;
  the code is Beacon's. Telling the firmware the new rate follows the IMG
  DDK's post-clock-change step (`core_clock_speed` in the runtime
  configuration); no DDK code.

## Firmware

`rogue_36.50.54.182_v1.fw` is **not** in this tree. It is Imagination's
proprietary binary, redistributed unmodified in the separate
`powervr_firmware` package (`build/jam/packages/PowervrFirmware`,
`data/beacon/powervr_firmware/PROVENANCE`, licence `LICENSE.powervr`),
from <https://gitlab.freedesktop.org/imagination/linux-firmware>, branch
`powervr`, commit `8a58f81883f7be458daa34e418cc4079f995b279`.
