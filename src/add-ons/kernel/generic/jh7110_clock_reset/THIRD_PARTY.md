<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# Third-party sources: jh7110_clock_reset

Copied unchanged from **RenkuOS** (<https://github.com/RenkuOS/Source>,
tree `9cf5267739df2bc32b8f3803a4504a0d2c57ba48`, PR #492
`390c1c83011e93636e6fb0d7d42d5bd3efbec443`). Headers kept.

| Files | Licence | Origin |
|-------|---------|--------|
| `jh7110_clock_reset.cpp`, `Jh7110ClockTree.cpp`, `Jh7110ClockTree.h`, `Jamfile`, `headers/private/drivers/fdt_clock_reset.h` | MIT, "Copyright 2026, The RenkuOS authors" | RenkuOS. The clock structure follows the JH7110 TRM and the upstream binding, cross-checked (their words) with the U-Boot and Linux JH7110 clock drivers; RenkuOS labels it new code. |
| `dt-bindings/clock/starfive,jh7110-crg.h`, `dt-bindings/reset/starfive,jh7110-crg.h` | GPL-2.0 OR MIT, Emil Renner Berthing / StarFive | Linux `include/dt-bindings`, used under MIT |

## Beacon changes (MIT)

* `headers/private/drivers/fdt_clock_reset.h`: appended
  `JH7110_CLOCK_RESET_HANDLE()` and the controller numbers, so drivers that
  know a hardware index (the vendor U-Boot device trees Beacon boards boot
  with use the old `starfive,jh7110-clkgen` binding, which this module
  cannot resolve) still go through the module and its lock. The module
  itself is unchanged.
