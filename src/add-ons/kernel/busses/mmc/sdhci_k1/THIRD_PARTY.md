<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# Third-party sources: SpacemiT K1 SDHCI host driver (sdhci_k1)

Local copies of the upstream files are in
`~/beacon/jupiter/upstream/linux-sdhci-k1_v1/` (SHA-256 sums in its
`SHA256SUMS`, provenance in its `SOURCES.md`). Downloaded 2026-12-07.

## License of this add-on

| File | License | Why |
|------|---------|-----|
| `SdhciK1.h` | GPL-2.0-only | K1 vendor register offsets and bits (0x108 OP_EXT, 0x10C LEGACY_CTRL, 0x114 MMC_CTRL, 0x11C TX_CFG, 0x160 PHY_CTRL, 0x178 PHY_PADCFG) from Linux `sdhci-of-k1.c`. Standard SDHCI registers from the SD Host Controller Simplified Specification v4.20 and Haiku's MIT `sdhci.h`. APMU clock register offsets/fields are facts from Linux `ccu-k1.c` / `k1-syscon.h`. |
| `SdhciK1.cpp` | GPL-2.0-only | Beacon M3 SDIO parts (CMD5/52/53, abort command type, any-size PIO blocks, polled card interrupt, WL_REG_ON power sequence, power cycle) are new Beacon code following the SDIO Simplified Specification v3.00, the SD Host Controller Simplified Specification v4.20 and Beacon's MIT dw_mmc SDIO path; the 1.8 V signalling bit for SDIO hosts follows Linux `spacemit_sdhci_set_uhs_signaling()`. `_K1ResetQuirks()` (PHY enable, pad drive 4 + RX bias, MMC card mode for eMMC, pad clock on, forced clock for SD) and the TX internal clock select before clock changes are adapted from Linux `spacemit_sdhci_reset()` / `spacemit_sdhci_set_clock()`. The quirk choices (base clock from the clock unit, broken card detect, max data timeout, no preset values) follow its `spacemit_sdhci_k1_pdata`. The reply-type table follows Haiku's MIT `sdhci.cpp`; PIO copy helpers follow Beacon's dw_mmc (MIT parts only). |
| `kernel_interface.cpp` | MIT (Beacon) | New device manager and FDT glue (SD module `driver_v1`, SDIO module `sdio/driver_v1`, Beacon M3). It includes the GPL header, so the linked add-on is GPL. |
| `K1Board.h`, `K1Board.cpp` | MIT (Beacon) | Beacon M3, new code: APMU SDH1 clock/reset enable, pad mux (MFPR) and GPIO output for the RV2 Wi-Fi. Register layouts are facts only, from Linux `pinctrl-k1.c`, `gpio-spacemit-k1.c`, `ccu-k1.c`, `ccu_mix.c`, `reset-spacemit-k1.c` and the Orange Pi RV2 vendor DT (below). |
| `Jamfile`, `README.md`, `THIRD_PARTY.md` | MIT (Beacon) | Build files and docs. |

The add-on as a whole is **GPL-2.0-only** (Linux `sdhci-of-k1.c` is
GPL-2.0). It is a separate kernel add-on (`busses/mmc/sdhci_k1`), not linked
into the core kernel, and Haiku's MIT `sdhci` add-on is unchanged.

## Sources

### Linux kernel v7.4-rc5 (commit fe6ff8d5d675c01793b9f051d16055dd4aa75244)
Repo: https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git

| Path | SPDX | Used for |
|------|------|----------|
| drivers/mmc/host/sdhci-of-k1.c | GPL-2.0 | Vendor registers, reset and clock quirks, quirk list (Copyright (C) 2023-2025 SpacemiT (Hangzhou) Technology Co. Ltd; Copyright (c) 2025 Yixun Lan) |
| drivers/clk/spacemit/ccu-k1.c | GPL-2.0-only | Facts only: sdh0/1/2 clock mux/divider/gate fields and parent list |
| drivers/clk/spacemit/ccu_mix.c | GPL-2.0-only | Facts only: divider value + 1 |
| include/soc/spacemit/k1-syscon.h | GPL-2.0-only | Facts only: APMU_SDH0/1/2_CLK_RES_CTRL offsets |

### Device trees (facts only)
* Orange Pi RV2 vendor U-Boot DT `x1.dtsi` / `x1_orangepi-rv2.dts`
  (`~/beacon/jupiter/upstream/rv2-vendor_v1/uboot/`): `ky,x1-sdhci`,
  sdhci0 @ 0xd4280000 irq 99, `clk-src-freq = <204800000>`, cd-gpios GPIO80.
* Milk-V Jupiter vendor DT: `spacemit,k1-x-sdhci`.
* Mainline `k1.dtsi`: `spacemit,k1-sdhci`.

### Beacon M3 (SDIO, 2026-12-08): further facts-only sources
Local copies: `~/beacon/jupiter/upstream/linux-pinctrl-k1_v1/`,
`~/beacon/jupiter/upstream/linux-usb-k1_v1/` (gpio, reset),
`~/beacon/jupiter/upstream/rv2-linux-vendor_v1/` (with `COMMIT`). Screened for
embedded instructions: none found.

| Source | Licence | Facts used |
|--------|---------|------------|
| Linux master `drivers/pinctrl/spacemit/pinctrl-k1.c` (fetched 2026-12-08) | GPL-2.0 | MFPR offset per pin, IO power domains (pins 15..20 are in none) |
| Linux `drivers/gpio/gpio-spacemit-k1.c` | GPL-2.0 OR MIT | bank offsets 0/4/8/0x100; GPLR/GPDR/GPSR/GPCR/GSDR offsets |
| Linux `drivers/reset/spacemit/reset-spacemit-k1.c` | GPL-2.0 | RESET_SDH1 = APMU 0x58 bit 1 (1 = released) |
| Linux `ccu-k1.c`, `ccu_mix.c` | GPL-2.0-only | sdh1_clk: gate bit 4, mux 7:5, div 10:8, FC bit 11, FC poll <= 10 ms |
| Orange Pi `linux-orangepi` branch `orange-pi-6.6-ky` (commit ae9e974d3e19), `arch/riscv/boot/dts/ky/x1_orangepi-rv2.dts`, `x1.dtsi`, `x1_pinctrl.dtsi`, `include/dt-bindings/pinctrl/x1-pinctrl.h` | GPL-2.0 / (GPL-2.0 OR MIT) DT | sdhci1 @ 0xd4280800 irq 100, 4-bit, non-removable, no-mmc/no-sd, vqmmc DCDC3 (1.8 V max); pinctrl_mmc2 GPIO15..20 MUX_MODE1 PULL_UP PAD_1V8_DS2; wlan-pwrseq regon GPIO67 active high, hostwake GPIO66; GPIO67 pad MUX_MODE0 PULL_UP PAD_3V_DS4; pad field encodings |
