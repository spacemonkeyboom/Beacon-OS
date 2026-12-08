<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# jh7110_thermal: JH7110 temperature sensor + CPU thermal guard

From RenkuOS (MIT), with Beacon changes; see `THIRD_PARTY.md`.

* Publishes `/dev/power/jh7110_thermal/0` with the text and ioctl interface
  of `pch_thermal` (`drvOpGetThermalType`). `cat` it:

      Critical Temperature: 125.0 C
      Current Temperature: 52.3 C
      CPU thermal guard: on (above 70.0 C: 750 MHz, back below 65.0 C)
      CPU clock: 1500 MHz (full speed), throttled 0 times since boot

  ActivityMonitor's temperature graph reads it.
* Binds to a `starfive,jh7110-temp` device-tree node (mainline device
  trees) or, on the vendor U-Boot device trees, to the
  `starfive,jh7110-clkgen` node.
* Needs `generic/jh7110_clock_reset`.

## CPU thermal guard

Beacon's loader runs the cores at 1.5 GHz (JH7110) with no thermal limit.
The guard halves `cpu_core` (SYS CRG clock 1, divider only: PLL0 and the
other PLL0 clocks keep their rate, `cpu_bus` follows `cpu_core` as with
Linux cpufreq) at or above 70 C and restores it below 65 C. Each change is
logged (`jh7110_thermal: throttle at 70.4 C: CPU 750 MHz ...`), at most
one line a minute; later lines count the events in between.

Settings, `~/config/settings/kernel/drivers/jh7110_thermal`:

    cpu_guard false     # no guard
    throttle_c 75       # throttle temperature (50..100)
    resume_c 68         # resume temperature (below throttle_c)

## Temperature module

Other kernel drivers read the temperature through the module
`drivers/power/jh7110_thermal/temperature_v1`
(`headers/private/drivers/jh7110_thermal.h`): `read_temperature(&deci)`
returns tenths of a degree Celsius, or `B_DEV_NOT_READY` while no sensor
is attached. `powervr_jh7110` uses it for its GPU thermal limit (594 MHz
down to 198 MHz, see its README).
