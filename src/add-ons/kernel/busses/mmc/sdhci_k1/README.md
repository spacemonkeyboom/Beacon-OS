<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# sdhci_k1: SpacemiT K1 SD card and SDIO host (Beacon)

MMC bus host for the SD card slot of SpacemiT K1 boards (Orange Pi RV2,
Milk-V Jupiter). It plugs into Haiku's MMC bus manager (`bus_managers/mmc`)
and `mmc_disk`, like `busses/mmc/dw_mmc` does for the JH7110.

* **Attach:** FDT bus, compatibles `ky,x1-sdhci` (RV2 vendor U-Boot DT),
  `spacemit,k1-x-sdhci` (Jupiter vendor DT), `spacemit,k1-sdhci` (mainline).
  K1-only, so JH7110 boards are unaffected. Nodes with `status` other than
  okay are skipped. eMMC nodes (non-removable / 8-bit / HS200/HS400) are
  skipped unless the settings file says `k1_emmc on` (untested).
* **Data path:** PIO through the SDHCI buffer data port, one 512-byte block
  at a time via a bounce buffer, auto CMD12 for multi-block. No DMA, so no
  cache maintenance on the non-coherent K1 and no 2 GiB DMA limit.
* **Completion:** polled (spin, then short snoozes). No interrupt handler.
* **Clocks/pins/power:** left as U-Boot set them (pinmux, the SDH clock in
  the APMU, the vmmc supply). The SDHCI base clock is not read from the
  capabilities (broken on the K1); it is the larger of the DT
  `clk-src-freq` and the rate decoded from APMU `SDHx_CLK_RES_CTRL`, so the
  card is never overclocked. Bus clock: 400 kHz for enumeration, 25 MHz
  (default speed, 3.3 V) afterwards, as the bus manager asks.
* **Card detect:** the boards use a GPIO (GPIO80). If the SDHCI does not see
  a card, the driver sets the card-detect test level ("inserted") and the
  bus manager probes by command.
* **Default start-up (since M1b):** keep what U-Boot set up: no full
  reset (only the CMD/DAT lines), no vendor register writes, U-Boot's power
  and SD clock kept through init (the bus manager then asks for 400 kHz and
  25 MHz). Every register store is an aligned 32-bit access (narrow
  registers by read-modify-write of their word). The first RV2 run, with a
  full reset and 8-bit stores, froze the board on the first store.
* **Interrupt status (0x30):** cleared only by writing back bits that read
  as set, masked to the defined W1C bits (0x07ff00ff). A store of
  0xffffffff there froze the RV2 (M1b).
* **K1 quirks**, only with `k1_full_reset on` (from Linux `sdhci-of-k1.c`): after a full reset set
  PHY_FUNC_EN | PHY_PLL_LOCK, pad drive 4 + RX bias, pad clock on, and for
  SD slots OVRRD_CLK_OEN | FORCE_CLK_ON (MMC card mode for eMMC); TX internal
  clock select; maximum data timeout; preset values
  off.

Settings file `~/config/settings/kernel/drivers/sdhci_k1` (optional):

    max_clock_khz 12500
    k1_emmc on
    k1_full_reset on        # SRST_ALL + vendor quirks (froze the RV2 in M1)
    k1_firmware_clock on    # never change U-Boot's SD clock
    verbose on              # 0.7.1: the step-by-step K1_INFO/SDIO_INFO lines

Since 0.7.1 the detailed lines are off by default; one `K1: sdhci: ... base
clock` summary line per controller stays.

Board facts (0.7.1, M9): the SDIO Wi-Fi power/reset pins come from a small
per-board table (kernel `beacon_k1_board()`, root DT compatible/model):
Orange Pi RV2 (regon GPIO116) and Milk-V Jupiter (vendor DT
k1-x_milkv-jupiter.dts: rf-pwrseq power GPIO67 driven high first, regon
GPIO116, host wake GPIO66; **untested**). On an unknown K1 board the SDIO slot
touches no pins or power GPIOs and logs `no board Wi-Fi facts`.

Serial trace: lines start with `K1: sdhci:` (controller found, base clock,
card detected, SD clock changes, bus width, card type/name/size, the first
reads). Debug lines start with `sdhci_k1:`.

## SDIO slot (Beacon M3, Orange Pi RV2 Wi-Fi)

A second module of the same add-on, `busses/mmc/sdhci_k1/sdio/driver_v1` (the name must end in `/driver_v1`: the device manager only lists modules with that suffix), serves
SDIO slots through the MMC bus manager's SDIO support (CMD5/CMD52/CMD53,
`bus_managers/mmc/README_SDIO.md`); `broadcomfullmac` then drives the
RV2's AP6256 (BCM43456). The SD module keeps all SDIO hooks NULL, so the
SD slot behaves exactly as before.

* **Attach:** a K1 SDHCI node with `no-sd` + `no-mmc` and status okay, or
  the Orange Pi RV2's sdhci1 (0xd4280800, PLIC 100) whatever its status:
  the RV2 U-Boot DT leaves it disabled with no properties. RV2 = root
  `xunlong,orangepi-rv2`, or root `ky,x1` with "orangepi-rv2" in `model`.
* **Deferred start:** `init_driver` only stores the configuration. A
  thread started from `set_scan_semaphore` does the whole bring-up below and
  then releases the scan semaphore, so a hang on the K1 bus there cannot
  stop the device manager (which is probing the SD boot disk at that time).
  Hooks called before it finishes answer `B_NO_INIT`.
* **Bring-up (U-Boot never touched it):** APMU SDH1 clock gate on, PLL1/6
  409.6 MHz / 2 = 204.8 MHz, FC, reset released (kept if already running);
  pads GPIO15..20 to mmc2 (MUX_MODE1, pull-up, 1.8 V drive 2); CMD+DAT
  reset (no SRST_ALL unless `k1_full_reset on`) and the K1 quirk writes
  (PHY, pad drive, pad clock, forced clock for no-mmc hosts, TX internal
  clock); host control 2 1.8 V signalling (as Linux does for SDIO hosts;
  the module I/O is on the 1.8 V DCDC3 rail); 3.3 V bus power bit; 400 kHz.
* **Power:** WL_REG_ON = GPIO67 (active high) driven low 50 ms, then high,
  then 200 ms, in a probe thread (the boot is not held up). The probe sends
  CMD52 I/O reset, CMD0, CMD8 and CMD5 (25 tries, 20 ms apart); without an
  answer it power-cycles once (500 ms off), then tries the other 1.8 V
  signalling setting once. 32 kHz LPO: on the board (no 32k_out pad in the
  vendor DT). Host wake GPIO66 is only logged.
* **Data:** CMD53 byte and block mode, any block size up to the
  capabilities' max block length, PIO to/from the bus manager's buffer.
  Multi-block CMD53 sets the multi bit without auto CMD12. A CMD52 write to
  CCCR ABORT uses the SDHCI abort command type.
* **Card interrupt:** polled. A host thread reads SDHCI status bit 8 every
  `k1_sdio_poll_us` (default 1000 us) while the bus manager has it armed,
  masks it and releases the bus manager's semaphore, exactly like an
  interrupt handler would. The SDHCI signal enable and PLIC 100 stay off.
* **Clock:** the bus manager runs SDIO at 25 MHz (no high speed); with the
  204.8 MHz base that is 20.48 MHz (never above the request).
* **Recovery:** `power_cycle` (WL_REG_ON 500 ms off, CMD+DAT reset,
  1-bit, 400 kHz) for the bus manager's `reset_card`.

SDIO settings (same file):

    k1_sdio off                # do not attach to the Wi-Fi slot
    k1_sdio_reg_on_gpio 67     # or none
    k1_sdio_pins off           # do not touch the pad mux
    k1_sdio_1v8 off            # host control 2 at 3.3 V signalling
    k1_sdio_poll_us 1000       # 100..100000

Serial trace: `K1: sdhci: mmc@d4280800: SDIO slot (...)`, `K1: sdhci: sdh1
clock: ...`, `K1: sdhci: pad GPIO15 (mmc2 data3, ...)`, `K1: sdio: mmc@d4280800:
SDIO host found ...`, `K1: sdio: ... power sequence (init) ...`, `K1: sdio:
... CMD5 OCR 0x...`, then the bus manager's `sdio:` lines and `bwfm:`.

Not done yet: DMA (SDMA/ADMA2 with Zicbom cache ops below 2 GiB), high
speed / UHS, interrupts (SD and SDIO), GPIO card detect and hot-plug, eMMC,
the RV2-specific AP6256 NVRAM, Bluetooth.

Licence: GPL-2.0-only as a whole, see THIRD_PARTY.md.
