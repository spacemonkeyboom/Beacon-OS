<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# powervr_jh7110: Imagination PowerVR BXE-4-32 GPU (StarFive JH7110)

Kernel driver for the GPU of the StarFive JH7110 (Orange Pi RV,
VisionFive 2, Milk-V Mars). From RenkuOS (MIT; the `rogue/` files are
`GPL-2.0-only OR MIT` from Linux drm/imagination, used under MIT); see
`THIRD_PARTY.md`. Beacon notes: `docs/beacon/POWERVR.md`.

* Legacy-style driver, publishes `/dev/gpu/powervr_jh7110`; no device tree
  node needed. Loads on boards whose device tree says `starfive,jh7110`,
  but not on a JH7110S (VisionFive 2 Lite) yet.
* The GPU is powered (PMU GPUA domain, SYS CRG clocks 46-50, resets 27/21/22),
  clocked (gpu_core = PLL2 / 2 = 594 MHz with the thermal limit below,
  PLL2 / 3 = 396 MHz without a temperature) and its MIPS firmware
  started on the first `open()`, and stopped on the last `close()`.
* Firmware memory (8 MiB, contiguous, below 4 GiB): taken on the first
  start from the Beacon DMA pool (`docs/beacon/DMA-POOL.md`; else a
  contiguous area) and kept until the driver unloads; every start clears
  and reuses it. Syslog: `firmware memory: 8192 KiB at 0x... (Beacon DMA
  pool), kept until the driver unloads`, once per driver load.
* Firmware: `rogue_36.50.54.182_v1.fw` from
  `/boot/system/non-packaged/data/firmware/powervr/` or
  `/boot/system/data/firmware/powervr/` (the `powervr_firmware` package).
* Interface: `headers/private/drivers/powervr_jh7110.h` (API version 3;
  3 = Beacon's client-synced imports and `POWERVR_SYNC_MEMORY`):
  buffers in a per-client GPU address space, compute / render / transfer
  contexts, free lists, HWRT data sets, `POWERVR_SUBMIT_JOBS`, waits,
  statistics, performance counters, `POWERVR_IMPORT_AREA`. The userspace
  for it is Mesa's `imagination` Vulkan driver with a Haiku winsys (not in
  Beacon yet).
* IRQ 82 (PLIC source, hard-coded).
* `POWERVR_IMPORT_AREA` of a physical map (2026-12-07, built, not yet
  run on a board): an area with no pages of its own (`ram_size` 0), such
  as `dc8200_overlay`'s scan-out buffers (a clone of its uncached-alias
  map), is accepted when every page lies in the uncached DDR alias
  (0x4_4000_0000..0x5_0000_0000). The GPU gets the DDR addresses (alias
  minus 0x4_0000_0000). Such buffers are never wired here (the owning
  driver keeps them) and never cache-synced (uncached). Every other
  physical map is still refused. This is how a fullscreen GL app renders
  straight into the display's overlay plane.

## Thermal limit (2026-12-07)

A kernel thread reads the SoC temperature once a second through
`jh7110_thermal`'s temperature module (`headers/private/drivers/jh7110_thermal.h`)
and keeps the GPU clock limit:

* one step down, 594 -> 396 -> 297 -> 198 MHz, at or above 70 C (at most
  every 5 s); straight to 198 MHz at 80 C;
* one step up below 62 C, after 15 s at a level;
* no temperature (no sensor driver, sensor not attached): 396 MHz, the
  earlier default.

A running GPU gets the new clock between jobs: the thread holds the device
lock (no new submits) until every queue is idle, then changes the gpu_core
divider alone and gives the firmware the new rate (runtime configuration,
`core_clock_speed`, as the IMG DDK does after a clock change). After 3 s
without an idle moment it changes it at once. A stopped GPU starts at the
current limit. Syslog, at most one line per 30 s:
`powervr_jh7110: GPU clock limit 396 MHz at 70.3 C (GPU running at 396 MHz,
0 changes not logged)`. `powervr_test` shows the clock in its first line.

## Settings

`~/config/settings/kernel/drivers/powervr_jh7110`:

    core_clock_mhz 396      # highest clock (100..600; PLL2 / 2..7 at or
                            # below it); also used without a temperature
    thermal_limit false     # no thermal limit: core_clock_mhz, else 396

Read again every 10 s.

## Test

`powervr_test` (src/tests/add-ons/kernel/drivers/powervr_jh7110):

    powervr_test            # 1000 compute jobs, MMU fault + recovery, render objects
    powervr_test 3000       # more jobs
    powervr_test import     # POWERVR_IMPORT_AREA only
    powervr_test stats      # device counters
    powervr_test perf 10    # GPU performance counters, once a second

Syslog lines start with `powervr_jh7110:`.

## SYS CRG resets

The SYS CRG reset words (0x2f8..0x304) hold 32 resets each. Beacon routes
this driver's resets through `generic/jh7110_clock_reset` so they do not
race with other drivers' read-modify-writes (see THIRD_PARTY.md).
