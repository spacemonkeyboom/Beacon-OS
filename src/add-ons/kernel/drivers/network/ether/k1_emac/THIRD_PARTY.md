<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# Third-party code in k1_emac

The add-on is **ISC + MIT**: no GPL code. Upstream copies used while writing
it are kept outside the tree in `~/beacon/jupiter/upstream/linux-emac-k1_v1`
(SOURCES.md, SHA256SUMS).

| Beacon file | Based on | Licence | Upstream version |
| --- | --- | --- | --- |
| K1Emac.h, K1Emac.cpp | OpenBSD `sys/arch/riscv64/dev/if_smte.c` v1.2 (Patrick Wildt 2017, Mark Kettenis 2026): register map, descriptor bits, smte_init/smte_up sequence, MDIO, statchg, intr, rx/tx processing | ISC (notice kept in K1Emac.h) | openbsd/src 08dead4468fd9850b361a8cbaf58e47383b5cc8b |
| K1EmacPhy.cpp | OpenBSD `sys/dev/mii/ytphy.c` (Theo de Raadt 2001, Mark Kettenis 2023): YT8531 RGMII delay rules (ytphy_yt8521_init) | ISC (notice kept in the file) | same commit |
| kernel_interface.cpp | Beacon dwmac glue pattern (FDT child proxy), Haiku virtio_net module split | MIT | - |
| K1 GPIO register offsets | Linux `drivers/gpio/gpio-spacemit-k1.c` (via Beacon dwc3_k1) | GPL-2.0 OR MIT, used under MIT | v7.4-rc5 |

Read for hardware facts only, nothing copied (register bits and DT property
meanings are facts):

- Linux `drivers/net/ethernet/spacemit/k1_emac.[ch]` (GPL-2.0, Vivian Wang /
  SpacemiT), master at v7.4-rc6, includes "net: spacemit: Remove broken flow
  control support" (f66086798f91) and later fixes. Same sequence as smte.
- Linux `drivers/clk/spacemit/ccu-k1.c`, `drivers/reset/spacemit/
  reset-spacemit-k1.c`, `include/soc/spacemit/k1-syscon.h`: APMU
  EMAC0/1_CLK_RES_CTRL 0x3e4/0x3ec, bus clock bit 0, reset bit 1 (1 =
  released), PTP clock bit 15.
- Linux `drivers/net/phy/motorcomm.c`: YT8531 sleep control ext 0x27 bit 15.
- OpenBSD `sys/dev/mii/rgephy.c` + `rgephyreg.h` (BSD), Linux realtek, vendor
  U-Boot `realtek.c`: RTL8211F page 0xd08 reg 0x11 bit 8 / reg 0x15 bit 3,
  status reg 0x1a.
- Orange Pi vendor U-Boot `drivers/net/ky/x1_emac.c` (v2022.10-ky,
  89bff4a7), vendor Linux `drivers/net/ethernet/ky/x1-emac.c`
  (orange-pi-6.6-ky, ae9e974d) (GPL-2.0), RT-Thread `bsp/spacemit/dm/
  ethernet/eth-k1x-emac.c` (Apache-2.0, 46587195): vendor DT properties
  (ctrl-reg, dline-reg, tx-phase/rx-phase = raw delay-line codes,
  ref-clock-from-phy, phy-reset-pin, emac,reset-gpio).
- RV2 eth1 built-in table (kernel_interface.cpp `rv2_eth1_config`): facts
  from the Orange Pi vendor Linux `x1.dtsi` / `x1_orangepi-rv2.dts`
  (orange-pi-6.6-ky, GPL-2.0; copy in `~/beacon/jupiter/upstream/
  rv2-linux-vendor_v1`) and mainline Linux `k1.dtsi` /
  `k1-orangepi-rv2.dts` (GPL-2.0 OR MIT). Addresses, IRQ, GPIO numbers and
  delay codes only; no code.
