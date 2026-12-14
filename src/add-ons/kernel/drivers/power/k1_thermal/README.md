<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# k1_thermal: SpacemiT K1 temperature sensor + CPU thermal guard

Beacon's own code (MIT); register facts only from Linux, see `THIRD_PARTY.md`.

* Publishes `/dev/power/k1_thermal/0` with the text and ioctl interface of
  `pch_thermal` / `jh7110_thermal` (`drvOpGetThermalType`; ActivityMonitor's
  temperature graph reads it). `cat /dev/power/k1_thermal/0`:

      Critical Temperature: 115.0 C
      Current Temperature: 52.0 C
      Sensor 0 (SoC): 50.0 C
      ...
      Sensor 4 (cluster 1): 52.0 C
      CPU thermal guard: on (>= 95 C: 1228.8 MHz, >= 110 C: 614.4 MHz, back up below 85 C)
      CPU clock: cluster0 1600 MHz, cluster1 1600 MHz (full speed), throttled 0 times since boot

  "Current" is the hotter of the two cluster sensors (3 and 4).
* Binds to `spacemit,k1-tsensor` (mainline) / `spacemit,k1x-tsensor`
  (vendor Linux) or, on the vendor U-Boot device trees (no sensor node), to
  the clock controller node (`spacemit,k1x-ccu`, `ky,x1-ccu`) using the
  sensor's fixed address 0xd4018000. K1 only.

## CPU thermal guard

The loader (`arch_k1_cpufreq.cpp`) runs both clusters at 1.6 GHz with
vdd_cpu at 1.05 V. A thread reads the sensors every second:

* at or above 95 C: clusters at 1.6 GHz go to 1228.8 MHz (pll1_d2);
* at or above 110 C: both clusters to 614.4 MHz (pll1_d4), loud log;
* below 85 C: one step back up per second, never above the clock the
  cluster had when the driver started;
* a cluster sensor unreadable: down to 1228.8 MHz, no step up.

The voltage is never changed. Every change is the vendor SPL sequence
(core mux, then bit 12 change request, bounded 100 ms wait), done by the
one guard thread. If a change request times out the guard stops changing
clocks and says so. There is no setting to switch the guard off; to run
without it, switch the boost off instead (`beacon_k1_no_cpu_boost`).

## Temperature module

`drivers/power/k1_thermal/temperature_v1` (`headers/private/drivers/k1_thermal.h`):
`read_temperature(&deci)`, tenths of a degree Celsius, `B_DEV_NOT_READY`
when no sensor is attached or the cluster sensors read nonsense.
