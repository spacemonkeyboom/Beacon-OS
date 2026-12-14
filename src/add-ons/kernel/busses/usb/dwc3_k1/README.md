# dwc3_k1: SpacemiT K1 DWC3 USB 3 host glue

Brings up the on-chip Synopsys DWC3 USB 3 controller of the SpacemiT K1
(Orange Pi RV2, Milk-V Jupiter) in host mode and names Haiku's xHCI platform
driver as its fixed child. Haiku's `<usb>xhci` add-on (MIT, platform
attachment) then reads the node attributes (`xhci/phys`, `xhci/size`,
`xhci/irq`) and drives the xHCI registers at the start of the DWC3 block.
On both boards the USB-A ports hang off a hub (RV2: Genesys GL3510,
Jupiter: VIA VL817) behind this controller.

What it does (Linux order, see the comments in `dwc3_k1.cpp`):

1. Reads the APMU USB clock/reset word; only if the DWC3 clock is on and it
   is out of reset does it read DWC3/xHCI registers (a clock-gated MMIO
   access can hang the K1 bus), and it halts an xHCI that firmware left
   running.
2. Drives every `hub-gpios` / `vbus-gpios` pin of the vendor DT's
   `ky,usb-hub` / `spacemit,usb-hub` nodes to its active level (RV2: GPIO123
   and GPIO79; Jupiter: GPIO123, GPIO124 hub reset, GPIO97 VBUS).
3. Combo PHY (PCIe port A) out of its global reset, PHY reset hold off.
4. CLK_USB30 on; RESET_USB30_AHB/VCC/PHY asserted then released.
5. DWC3 PHY interface: UTMI 8-bit, U2/U3 SUSPHY off, ENBLSLPM off,
   U2_FREECLK_EXISTS off, DISRXDETINP3 on, DEPOCHANGE off.
6. USB 2 PHY (0xc0a30000): 24 MHz PLL divider, wait PLL ready, release the
   PHY resets and clocks, HSTXP, host disconnect auto-clear.
7. Combo PHY in USB 3 mode (APMU `PMUA_USB_PHY_CTRL0` bit 3), PLL for USB
   (timer adjust 2, 5000 ppm SSC, 24 MHz reference), wait PLL lock.
8. GCTL port capability = host, GUCTL host IN auto-retry, GUCTL1 TX IPGAP
   line check off (cores >= 2.50a).
9. Waits for VBUS (`vbus_delay_ms` from the DT, else 100 ms), logs the
   xHCI version and port count.

Every step prints a `K1: usb: ...` line on the serial console.

Device tree: binds to the glue node `ky,x1-dwc3` (RV2 vendor U-Boot DT, the
one Beacon boots with), `spacemit,k1-x-dwc3` (Jupiter vendor DT) or
`spacemit,k1-dwc3` (mainline Linux), status okay, `dr_mode` host or absent.
The DWC3 address and IRQ come from the `snps,dwc3` child when there is one
(default 0xc0a00000, PLIC 125). PHY, APMU and GPIO addresses are the fixed
K1 ones.

It is deliberately not a boot module: it attaches when the device manager
re-probes after the boot volume is mounted, so a USB problem cannot stop
the SD boot.

Settings (`~/config/settings/kernel/drivers/dwc3_k1`, or the boot loader's
settings):

    k1_usb off            never attach
    k1_usb_no_reset on    keep the firmware's controller/PHY state if the
                          controller is already powered (no reset cycle,
                          no PHY re-init)

DMA: the K1 is not DMA-coherent. The USB stack's DMA areas (rings, contexts,
transfer buffers) are mapped non-cacheable through the kernel's
`riscv_dma_area_uncached()` (Svpbmt NC), and the xHCI driver flushes the
caches over physical (scatter/gather) buffers; see docs/beacon/FINDINGS.md.
All DMA memory is below 2 GiB (DWC3 reach) because the loader keeps the
page allocator below `dmaLimit` on the K1.

0.7.1b: before handing over to the xHCI the driver waits 300 ms for the
board hub and VBUS (DT `vbus_delay_ms` if larger; `vbus_delay_ms <ms>` in
the settings file overrides both). (The 0.7.1b theory that the removed
prints had been a hidden delay was disproven on the board; the wait stays,
it is harmless. See FINDINGS, "K1 USB on the Orange Pi RV2".)

0.7.1c: for 12 s after bring-up a read-only thread prints one line per
second: both root PORTSC values (connect, power, link state), USBCMD,
USBSTS (EINT, PCD), interrupter 0 IMAN, the DWC3 USB 3 LTSSM state and
the levels of GPIO79/123. `status_poll off` in the settings file turns it
off. "ccs 0/0" with "pp 1/1" and link state 5 on both ports means nothing,
not even the board hub, is attached electrically.

12-11 (RV2 under Milk-V's card U-Boot): a DT `regulator-fixed` named
`vcc5v_otg` (Orange Pi RV2 DT: GPIO126, always-on) is driven to its active
level, as Orange Pi's U-Boot does; no other fixed regulator is touched.
After bring-up, and once more if neither root port has connected 3 s
later, a read-only dump (`K1: usb: diag ...`, four lines, at most twice a
boot) prints the APMU USB words, DWC3 PHY/link registers, the USB 2 PHY
and combo PHY registers, and level/direction/pad word of GPIO
79/97/116/123/124/126. See FINDINGS, "Orange Pi RV2 USB under Milk-V's card
U-Boot".

0.7.1: the step-by-step lines are off by default (`verbose on` in
`~/config/settings/kernel/drivers/dwc3_k1` turns them on); one `K1: usb:
... xHCI ready` line stays. Hub power/reset GPIOs come from the DT's
usb-hub node (RV2: 123/79; Milk-V Jupiter vendor U-Boot DT: hub-gpios 123
and 124, vbus 97; untested), so no per-board table is needed.

Not done yet: the K1 EHCI port (`ky,mv-ehci` @ 0xc0980100, the RV2's
separate USB 2 port), suspend/resume, gadget/OTG mode, PCIe-mode combo PHY
calibration (only the PCIe driver needs it).

License: GPL-2.0-only (see THIRD_PARTY.md). Status: confirmed on the Orange Pi RV2 (K1 M4-M6); Milk-V Jupiter untested.
