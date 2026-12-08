<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# jh7110_clock_reset: StarFive JH7110 clocks and resets

Kernel module `generic/jh7110_clock_reset/v1` (interface
`headers/private/drivers/fdt_clock_reset.h`), from RenkuOS (MIT, see
`THIRD_PARTY.md`). It knows the SYS, AON and STG clock generators and the
PLLs: enabling a clock enables its parents, disabling never touches a
shared parent, muxes are never changed; resets wait for their status bit
(1 ms). One spinlock serialises every register write it does.

* `get_clock()` / `get_reset()` resolve device-tree `clocks` / `resets`
  entries of mainline-style device trees (`starfive,jh7110-syscrg`, ...).
* Beacon: the vendor U-Boot device trees use `starfive,jh7110-clkgen`;
  drivers build handles with `JH7110_CLOCK_RESET_HANDLE(controller, index)`
  instead (index = the clock's register index or the reset's bit number,
  the mainline dt-binding numbers).

Users in Beacon: `jh7110_thermal` (sensor clocks, CPU thermal guard),
`powervr_jh7110`, `wave511_jh7110` and `pwmdac_jh7110` (SYS CRG resets,
so their read-modify-writes of the shared reset words do not race).
