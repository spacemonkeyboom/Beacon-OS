# Third-party sources: dwc3_k1

## License of this add-on

| File | License | Why |
|------|---------|-----|
| `dwc3_k1.cpp` | GPL-2.0-only | Register maps, bit values and init sequences from the Linux files below. |
| `Jamfile`, `README.md`, `THIRD_PARTY.md` | MIT | |

The add-on as a whole is **GPL-2.0-only** (inputs are GPL-2.0 and
GPL-2.0-only). It is a separate kernel add-on and is not linked into the
kernel or into the MIT `<usb>xhci` add-on; the two talk only through device
manager node attributes.

## Sources

### Linux kernel, torvalds/linux v7.4-rc5 (fe6ff8d5d675c01793b9f051d16055dd4aa75244)
Local copies (unmodified, with SHA256SUMS): ~/beacon/jupiter/upstream/linux-usb-k1_v1
and ~/beacon/jupiter/upstream/linux-sdhci-k1_v1

| Path | SPDX | Used for |
|------|------|----------|
| drivers/phy/spacemit/phy-k1-usb2.c | GPL-2.0-only | USB 2 PHY registers and init sequence |
| drivers/phy/spacemit/phy-k1-pcie.c | GPL-2.0 | combo PHY USB 3 mode select, PLL setup for USB, global reset / app hold rules |
| drivers/usb/dwc3/dwc3-generic-plat.c | GPL-2.0-only | K1 glue order: reset assert/deassert, clock, VBUS |
| drivers/usb/dwc3/core.c, core.h | GPL-2.0 | GCTL/GUCTL/GUCTL1/GUSB2PHYCFG/GUSB3PIPECTL bits, PHY setup and host-role order |
| drivers/reset/spacemit/reset-spacemit-k1.c | GPL-2.0-only | APMU reset bits and polarity (USB30 AHB/VCC/PHY, PCIe0 global) |
| drivers/clk/spacemit/ccu-k1.c | GPL-2.0-only | CLK_USB30 / USB AXI gate bits |
| include/soc/spacemit/k1-syscon.h | GPL-2.0-only | APMU register offsets |
| include/dt-bindings/clock/spacemit,k1-syscon.h | GPL-2.0-only OR BSD-2-Clause | clock/reset ids |
| drivers/gpio/gpio-spacemit-k1.c | GPL-2.0 OR MIT | GPIO bank offsets and register layout |
| arch/riscv/boot/dts/spacemit/k1.dtsi, k1-orangepi-rv2.dts, k1-milkv-jupiter.dts | GPL-2.0 OR MIT | addresses, IRQ, DWC3 quirk list, hub reset polarity |

### Vendor device trees
| Source | Used for |
|--------|----------|
| Orange Pi RV2 vendor U-Boot DT (x1.dtsi, x1_orangepi-rv2.dts; ~/beacon/jupiter/upstream/rv2-vendor_v1) | `ky,x1-dwc3` glue, `ky,usb-hub` VBUS GPIOs, DWC3 quirks |
| Milk-V Jupiter vendor U-Boot DT (k1-x.dtsi, k1-x_milkv-jupiter.dts; ~/beacon/jupiter/upstream/vendor-dts_v1) | `spacemit,k1-x-dwc3`, `spacemit,usb-hub` hub-gpios / vbus-gpios / vbus_delay_ms |
