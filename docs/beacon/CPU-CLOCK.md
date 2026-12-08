<!-- SPDX-License-Identifier: MIT -->
# CPU clock on StarFive JH7110 boards

The board firmware leaves the CPU at 1.0 GHz. Beacon's boot loader raises it
once at boot, to the chip's rated clock, after first raising the CPU voltage
(AXP15060 DCDC2):

| Chip | Boards | Beacon default |
|---|---|---|
| JH7110 | Orange Pi RV, VisionFive 2 | 1.5 GHz at 1.04 V (or the chip's own binned 1.02 / 1.06 V) |
| JH7110S, or a JH7110 binned as a 1.25 GHz part (OTP word 0x8f0) | VisionFive 2 Lite | 1.25 GHz at 1.00 V |

The loader writes what it did to the syslog (lines starting
`JH7110 cpufreq:`); `sysinfo -cpu` shows the clock.

Both settings below go in `~/config/settings/kernel/drivers/kernel`
(create the file if it is missing; one setting per line) and take effect at
the next boot. Both are also in the boot menu (press Space early while
booting) under the safe mode options.

## Keep the firmware clock (opt out)

    beacon_no_cpu_boost true

Boot menu: **Keep CPU at firmware clock**. Safe mode does the same. The CPU
stays at 1.0 GHz and the voltage is not touched.

## JH7110S at 1.5 GHz (opt in, at your own risk)

    beacon_jh7110s_allow_1500 true

Boot menu: **JH7110S: allow 1.5 GHz (at own risk)**. Off by default.

Runs a JH7110S (VisionFive 2 Lite), or a JH7110 binned as a 1.25 GHz part,
at the JH7110's 1.5 GHz at the JH7110 1.5 GHz voltage (1.04 V, or 1.02 /
1.06 V if the chip's binning says so). **This is above the chip's 1.25 GHz
rating: at your own risk. It may be unstable, and the chip runs warmer.**
The syslog then says
`JH7110 cpufreq: JH7110S running above its 1.25 GHz rating by user opt-in`.
If the system crashes or freezes with it, remove the line (or boot with the
boot menu's safe mode, which also turns the boost off). JH7110 boards are not
affected by this setting. `beacon_no_cpu_boost` wins over it.

Restart and power-off: the boost uses the same PMIC (AXP15060 on I2C5) that
the firmware uses to restart and power off the board. That does not
interfere: U-Boot resets I2C5 when it hands over to Beacon, and the kernel
puts I2C5 into a clean state and does the PMIC restart write itself just
before restarting (`jh7110 restart:` lines on the serial console;
`src/system/kernel/arch/riscv64/arch_jh7110_restart.cpp`).

Technical details: `docs/beacon/FINDINGS.md` ("JH7110: CPU ran at 1.0 GHz"),
`src/system/boot/platform/efi/arch/riscv64/arch_jh7110_cpufreq.cpp`.

## Thermal guard

Beacon has no runtime cpufreq. Instead the `jh7110_thermal` driver watches
the SoC temperature once a second: at or above 70 C it halves the CPU clock
(the `cpu_core` divider only, e.g. 1.5 GHz -> 750 MHz; PLL0 and the
peripheral clocks are not touched), and restores it below 65 C. Each change
is logged as a `jh7110_thermal:` line (at most one a minute).
`cat /dev/power/jh7110_thermal/0` shows the temperature, the guard and the
current CPU clock. Settings in `~/config/settings/kernel/drivers/jh7110_thermal`:
`cpu_guard false` (off), `throttle_c 75`, `resume_c 68`. Details:
`src/add-ons/kernel/drivers/power/jh7110_thermal/README.md`.
