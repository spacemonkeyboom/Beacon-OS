<!-- SPDX-License-Identifier: MIT -->

# k1_thermal: sources

All code is Beacon's own (MIT). No code was copied; these were read for
register facts only:

* Linux mainline `drivers/thermal/spacemit/k1_tsensor.c` (GPL-2.0, Shuwei
  Wu): sensor registers, init sequence, data layout, offset 278.
* Milk-V Jupiter vendor Linux 6.1 `drivers/thermal/k1x-thermal.[ch]`
  (GPL-2.0, SpacemiT): same, plus the PCTRL2 24 MHz clock select and the
  sensor map (0 local, 1 top, 2 GPU, 3 cluster 0, 4 cluster 1).
* Linux mainline `drivers/clk/spacemit/ccu-k1.c`,
  `drivers/reset/spacemit/reset-spacemit-k1.c`: APBC TSEN register 0x6c
  (bit 0 bus clock, bit 1 core clock, bit 2 reset).
* Trip points: vendor `k1-x_thermal_cooling.dtsi` (95 / 105 C passive,
  115 C critical), mainline `k1.dtsi` (85 C passive, 115 C critical).
* Cluster clock register (APMU 0x38c / 0x390): vendor U-Boot 2022.10
  `board/spacemit/k1-x/spl.c`, vendor and mainline CCU drivers.
* Driver frame (device manager node, pch_thermal-style device and
  temperature module) follows Beacon's `jh7110_thermal` (MIT, RenkuOS +
  Beacon).
