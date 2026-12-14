<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# Third-party code in the riscv64 kernel arch directory

Everything here is MIT (Haiku + Beacon) except the files listed below. No GPL
code. Upstream copies are kept outside the tree in `~/beacon/jupiter/upstream/`.

| Beacon file | Based on | Licence | Upstream version |
| --- | --- | --- | --- |
| arch_k1_restart.cpp (polled TWSI master: twsi_reset/start/write_byte/read_byte/stop, p1_read/p1_write) | OpenBSD `sys/arch/riscv64/dev/smtiic.c` (Patrick Wildt 2019, Mark Kettenis 2026), through Beacon `drivers/audio/k1_audio/K1I2c.cpp` | ISC (notice kept in the file); Beacon parts MIT | openbsd/src 08dead4468fd9850b361a8cbaf58e47383b5cc8b |
| arch_k1_restart.cpp (transfer method since 12-11: unit reset per transfer, byte done when ICR.TB clears; own code) | upstream OpenSBI `lib/utils/i2c/fdt_i2c_spacemit.c` (Aurelien Jarno 2026) | BSD-2-Clause (credited in the file); no code copied | opensbi b10e18ec854a80e938a1fc8cf23beb8f8577cbaf |

Read for hardware facts only, nothing copied (register numbers and bits are
facts): OpenBSD `smtpmic.c` (ISC, f5c52f34/7df8bae8), Linux
`drivers/power/reset/spacemit-p1-reboot.c` and `drivers/clk/spacemit/ccu-k1.c`
(GPL-2.0), upstream OpenSBI `fdt_reset_spacemit_p1.c` / `fdt_i2c_spacemit.c`
(BSD-2-Clause), RT-Thread `bsp/spacemit/dm/watchdog/watchdog-k1x.c`
(Apache-2.0), Ky/SpacemiT vendor Linux (Orange Pi RV2) `drivers/i2c/busses/i2c-x1.c` (GPL-2.0:
RST_CYC, ICR.RSTREQ bus reset pulses, ISR.UB/ALD/BED, IBMR, wait for
master-stop before ending a PIO transfer), Orange Pi vendor U-Boot `ky_pmic_wdt.c`, `ky_wdt.c`,
`include/power/ky/spm8821.h` (GPL-2.0+).
