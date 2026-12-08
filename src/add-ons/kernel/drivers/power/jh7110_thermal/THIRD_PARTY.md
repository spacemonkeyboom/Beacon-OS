<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# Third-party sources: jh7110_thermal

`jh7110_thermal.cpp` and `Jamfile` come from **RenkuOS**
(<https://github.com/RenkuOS/Source>, tree
`9cf5267739df2bc32b8f3803a4504a0d2c57ba48`, PR #539, commit `c25faa9c48`),
MIT, "Copyright 2026, The RenkuOS authors". RenkuOS checked the sensor's
power-up sequence and conversion formula against Linux
`drivers/hwmon/sfctemp.c`.

## Beacon changes (MIT, marked "Beacon" in the file)

* Vendor device trees: the StarFive / Orange Pi U-Boot 2021.10 device
  trees have no `starfive,jh7110-temp` node; the driver then attaches to
  their `starfive,jh7110-clkgen` node and uses the sensor's fixed address
  (0x120e0000) and the hardware indices of its clocks (SYS 129/130) and
  resets (SYS 123/124), through `jh7110_clock_reset`.
* CPU thermal guard: a kernel thread reads the sensor once a second; at or
  above 70 C it halves `cpu_core` (divider only, PLL0 untouched), below
  65 C it restores the clock the boot loader set. The idea of a divider-only
  throttle with hysteresis is from RenkuOS' cpufreq module (#527, #689,
  MIT); the code is Beacon's.
* The device text also reports the guard state, the CPU clock and the
  number of throttles; `B_KEEP_DRIVER_LOADED` keeps the guard running.
* Temperature module (2026-12-07): `drivers/power/jh7110_thermal/temperature_v1`
  (`headers/private/drivers/jh7110_thermal.h`, Beacon's, MIT) gives other
  drivers the temperature; `powervr_jh7110` limits the GPU clock with it.
