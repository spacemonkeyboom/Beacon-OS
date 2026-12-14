<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# k1_emac: SpacemiT K1 (Ky X1) Ethernet

Native Beacon/Haiku network driver for the two gigabit EMACs of the
SpacemiT K1 (Orange Pi RV2, Milk-V Jupiter, Banana Pi F3). Based on
OpenBSD's ISC `smte(4)` driver; see THIRD_PARTY.md. Status (2026-12-08,
K1 M4): **working on the Orange Pi RV2 (2026-12-08 13:56, image m4b): YT8531, 1000 full, DHCP OK** on eth0 (the jack next to HDMI; the other jack, eth1, is added from a built-in table, pending a hardware test).

| Node | Address | PLIC | APMU ctrl / dline |
| --- | --- | --- | --- |
| eth0 | 0xcac80000 | 131 | 0x3e4 / 0x3e8 |
| eth1 | 0xcac81000 | 133 | 0x3ec / 0x3f0 |

## How it attaches

    fdt node (spacemit,k1-emac | ky,x1-emac | spacemit,k1x-emac | spacemit,k1-x-emac, status okay)
      -> drivers/network/k1_emac/driver_v1   (B_KEEP_DRIVER_LOADED)
        -> /dev/net/k1_emac/<n>              (device_v1) -> network stack, DHCP

Not a boot module: it attaches when the device manager re-probes after the
boot volume is mounted.

## Device tree dialects

| Item | Mainline (`spacemit,k1-emac`) | RV2 vendor U-Boot (`ky,x1-emac`) |
| --- | --- | --- |
| APMU | `spacemit,apmu = <&syscon 0x3e4>` | `ctrl-reg = <0x3e4>`, `dline-reg = <0x3e8>` |
| IRQ | `interrupts = <131>` | none (driver uses 131/133 by address) |
| MAC delays | `tx/rx-internal-delay-ps` -> code = ps / 15.6, step 15.6 ps | `clk_tuning_enable` + `clk-tuning-by-delayline`, `tx-phase`/`rx-phase` = raw codes, step bits kept |
| PHY delays | `phy-mode = "rgmii-id"`: PHY adds both (YT8531: 1950 ps each, OpenBSD ytphy rules) | `phy-mode = "rgmii"`: YT8531 left at reset defaults (vendor U-Boot has no Motorcomm driver); RTL8211F delays off (as U-Boot realtek.c) |
| PHY reset | `mdio-bus { reset-gpios, reset-delay-us, reset-post-delay-us }` | `phy-reset-pin = <110>` (active low, 10 ms + 15 ms) or `emac,reset-gpio` |
| PHY | `mdio-bus/phy@1` | `mdio/phy@0 { reg = <1>; compatible = "ethernet-phy-id001c.c916" }`, `phy-addr = <1>` |
| MAC address | nvmem (not read) / `mac-address` | none |

The PHY is identified by its ID registers (YT8531 0x4f51e91b/a, RTL8211F
0x001cc916, others generic MII), since the two RV2 DTs disagree.

The driver sets the RGMII/MDIO pads itself (eth0 GPIO0-14, eth1 GPIO29-43:
function 1, 0x1041) and the PHY reset pad to GPIO, and waits at least
100 ms after the PHY reset (first RV2 run, m3c: no PHY on MDIO with the
vendor U-Boot's 15 ms and firmware pads).

The vendor U-Boot removes its Ethernet device before starting the OS
(clock gated, reset asserted), so the driver does the full bring-up: APMU
bus clock on and reset pulse (only then are MAC registers touched),
RGMII select and TX clock from the PHY RX clock, delay line, PHY reset
pulse, MDIO scan, autonegotiation.

## DMA

Descriptors use 32-bit addresses and the K1 DMA does not snoop caches. One
contiguous area (rings + 2 KiB buffers) below 2 GiB is remapped
non-cacheable with Beacon's `riscv_dma_area_uncached()` (Svpbmt NC), so no
cache maintenance is needed; packets are copied in and out. On a coherent
SoC the area simply stays cached.

## Settings

`~/config/settings/kernel/drivers/k1_emac`:

    k1_eth off                 # never attach
    k1_eth_phy_reset off       # no PHY reset pulse
    k1_eth_phy_delay keep      # leave the PHY RGMII delays alone
    k1_eth_pads keep           # do not set the RGMII/MDIO pad mux
    k1_eth_tx_delay 90         # MAC delay-line codes (0-255), override the DT
    k1_eth_rx_delay 73
    k1_eth_mac 02:11:22:33:44:55
    verbose on                 # 0.7.1: step-by-step lines (off by default)

Since 0.7.1 only the summary lines (`step 10: ready`, `link up/down`) print
by default. Board facts (PHY reset GPIO, address, RGMII phases) come from
the DT, so the Milk-V Jupiter's eth0 (reset GPIO110, RTL8211F at address 1)
should need no table entry (untested); its eth1 is not attached yet.

Without a MAC address in the DT or settings, a locally administered address
is derived from the DT root (serial-number, model, compatible).

## Serial trace

All lines start with `K1: eth: ethernet@cac80000:` - controller found,
step 1 (APMU mapped) ... step 10 (ready), then `published /dev/net/k1_emac/0`,
`open`, `started`, `link up, 1000 Mbit/s full duplex`, the first 8 tx/rx
frames, and a stats line per minute.

## Orange Pi RV2 eth1 (second jack, farther from HDMI) — pending image test

The vendor U-Boot DT has no `ethernet@cac81000`. On the RV2 only
(`beacon_k1_board()`), when the DT has no node of that name, the driver
registers a second driver node (attribute `k1_emac/port` = 1) under eth0's
FDT node and fills its configuration from a built-in table (vendor Linux
x1.dtsi/x1_orangepi-rv2.dts, cross-checked with mainline k1.dtsi and
k1-orangepi-rv2.dts): 0xcac81000, PLIC 133, APMU 0x3ec/0x3f0, pads
GPIO29-43 function 1, PHY reset GPIO115 active low (10 ms + 100 ms),
ref clock from the PHY, delay-line codes tx 90 / rx 73, `rgmii`, PHY at
MDIO 1 (YT8531). It shows up as `/dev/net/k1_emac/1`. A DT with its own
`ethernet@cac81000` (mainline) attaches through the normal path instead;
the Milk-V Jupiter never gets the built-in node.

eth1 settings: `k1_eth1 off`, `k1_eth1_mac`, `k1_eth1_tx_delay`,
`k1_eth1_rx_delay` (the `k1_eth_*` ones apply to eth0 only).

## Not done yet

Multicast hash filtering (all multicast accepted), hardware statistics
counters, RMII.

**Jack (user, 2026-12-08):** eth0, the working port, is the RJ45 jack **next to the HDMI connector**. The other jack is eth1 (built-in table since 0.7.1, pending image test).
