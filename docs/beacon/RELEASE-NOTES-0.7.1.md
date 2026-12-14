# Beacon 0.7.1 "A Driver Saved My Night"


**SHA-256** `beacon-0.7.1-riscv64.image.xz`: `343df6b48c7515a173f1c1ed8b581da1847fe089420951a5473608f51ffa7a3c`

Beacon aims to be **a daily-drivable Haiku distribution for a wide range of
hardware**, starting with small RISC-V boards. It is an independent,
AI-assisted fork of [Haiku](https://www.haiku-os.org/). It stays
binary-compatible with Haiku, so Haiku and BeOS-style applications run
unchanged. Beacon's own code is MIT. Beacon never submits code to Haiku and is
not affiliated with or endorsed by Haiku, Inc.

**One SD card image now runs on six boards:** the **Orange Pi RV**, the
**VisionFive 2 Lite** and the **VisionFive 2** (StarFive JH7110 / JH7110S),
and new in 0.7.1, the **Milk-V Mars** (JH7110, with its factory firmware), the
**Orange Pi RV2** and the **Milk-V Jupiter** (SpacemiT K1, eight RISC-V cores
at 1.6 GHz).

## In short

> **Beacon boots only from a microSD card in the board's card slot.** Booting
> from USB storage, NVMe or through GRUB is not supported yet.

* **Three new boards: Milk-V Mars, Orange Pi RV2 and Milk-V Jupiter.**
  * **Milk-V Mars** (JH7110) boots the card from its factory firmware, with
    USB keyboard, mouse and game pad, Ethernet, HDMI audio, the PowerVR GPU,
    YouTube in Netfarer, restart and power-off (see "Milk-V Mars" below).
  * **Orange Pi RV2 and Milk-V Jupiter** (SpacemiT K1) boot straight from the
    card: the card carries SpacemiT's SD boot chain (from Milk-V's Bianbu
    2.1.1), which the K1 runs before its own flash.
  * Nothing on any board is changed, and nothing on the card writes a
    board's SPI flash.
* **On both K1 boards:** HDMI desktop at 1080p60, the PowerVR BXE-2-32 GPU with
  **Vulkan**, **hardware video decoding** (the K1 VPU) with the display's
  hardware video layer, **HDMI audio**, Ethernet, restart and power-off, all
  eight cores at 1.6 GHz, and a **CPU thermal guard** (read the temperature
  with `cat /dev/power/k1_thermal/0`).
* **Orange Pi RV2:** Wi-Fi (AP6256), **both Ethernet jacks**, headphone jack, 8 GB RAM.
* **Milk-V Jupiter:** 16 GB RAM, USB keyboard and mouse, and Wi-Fi with a
  new RTL8852BS driver (WPA2, 2.4 GHz tested; see its known limits).
* **About Beacon** now reads the release number and code name from the
  installed system.

* **Sega Genesis games:** Beacon now ships two Genesis emulators,
  **Genesis Plus GX** (the default) and **PicoDrive**, and four original
  Genesis games by Noor Elahi: **Glorious Leader!**, **MAGApocalypse**,
  **Annexation Tour** and **Lilly Sells Jesse Into Slavery**. Find them in
  the Deskbar under Games > Sega Genesis.

### Video in Netfarer: what to expect
- **Pages load slowly** on these boards. YouTube's watch page takes a while.
- **Video stutters while the page is still loading.**
- **Once loading finishes, video plays smoothly on all six boards:** Orange Pi RV, VisionFive 2, VisionFive 2 Lite, Milk-V Mars, Orange Pi RV2 and Milk-V Jupiter. It is decoded in hardware.

## Screenshots

Captured on the boards: the Milk-V Jupiter (desktop, Netfarer, OpenTTD) and the Milk-V Mars (the Genesis games).

<p align="center">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7.1/jupiter-youtube.jpg" alt="Netfarer playing YouTube with hardware decoding, Milk-V Jupiter on Beacon 0.7.1" width="420">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7.1/jupiter-about.jpg" alt="About Beacon 0.7.1 on the Milk-V Jupiter on Beacon 0.7.1" width="420">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7.1/jupiter-desktop.jpg" alt="The 0.7.1 desktop and wallpaper, Milk-V Jupiter on Beacon 0.7.1" width="420">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7.1/jupiter-openttd.jpg" alt="OpenTTD on the Milk-V Jupiter on Beacon 0.7.1" width="420">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7.1/glorious-leader-title.jpg" alt="Glorious Leader! title screen on Beacon 0.7.1" width="420">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7.1/glorious-leader-gameplay.jpg" alt="Glorious Leader! stage 2 on Beacon 0.7.1" width="420">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7.1/magapocalypse-title.jpg" alt="MAGApocalypse title screen on Beacon 0.7.1" width="420">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7.1/magapocalypse-gameplay.jpg" alt="MAGApocalypse gameplay on Beacon 0.7.1" width="420">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7.1/annexation-tour-title.jpg" alt="Annexation Tour title screen on Beacon 0.7.1" width="420">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7.1/annexation-tour-gameplay.jpg" alt="Annexation Tour, Moon Base on Beacon 0.7.1" width="420">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7.1/lilly-title.jpg" alt="Lilly Sells Jesse Into Slavery title screen on Beacon 0.7.1" width="420">
  <img src="https://raw.githubusercontent.com/spacemonkeyboom/Beacon-OS/main/docs/beacon/screenshots/0.7.1/lilly-gameplay.jpg" alt="Lilly Sells Jesse Into Slavery gameplay on Beacon 0.7.1" width="420">
</p>

## Boards and what works

| | Orange Pi RV / VF2 / VF2 Lite / Mars | Orange Pi RV2 | Milk-V Jupiter |
|---|---|---|---|
| Boots from this card | yes (board's U-Boot) | yes (card's boot chain) | yes (card's boot chain) |
| HDMI desktop | yes | 1080p60 | 1080p60 |
| GPU / Vulkan | yes (BXE-4-32) | yes (BXE-2-32) | yes (BXE-2-32) |
| Hardware video | yes | yes | yes |
| HDMI audio | yes | yes | yes |
| Wi-Fi | yes | yes (AP6256) | yes (RTL8852BS, limited) |
| Ethernet | yes | yes (both jacks) | yes |
| USB | yes | see Known issues | yes |

## What's new in 0.7.1

### SpacemiT K1 boards (Orange Pi RV2, Milk-V Jupiter)

The same drivers run both K1 boards. Each line names where the code came from; THIRD_PARTY.md beside each driver has the details.

* **SD card (sdhci_k1):** runs the microSD slot that Beacon boots from, and also the SDIO link to the Wi-Fi chip on both boards. The K1 register details and reset quirks are adapted from Linux's `sdhci-of-k1` driver (GPL-2.0-only).
* **Ethernet (k1_emac):** Gigabit Ethernet on both boards, now including the **Orange Pi RV2's second jack** (1000 Mbit/s, DHCP, no packet loss in testing). Based on OpenBSD's `smte` and `ytphy` drivers (ISC), with Beacon glue code (MIT); no GPL code.
* **USB (dwc3_k1):** starts the K1's USB 3 controller, its two PHYs and the board's hub, and then Beacon's standard USB 3 (xHCI) driver takes over. Keyboard and mouse were tested on the Jupiter. Register maps and start-up order come from Linux (GPL-2.0-only).
* **Audio (k1_audio):** HDMI audio on both boards and the RV2's headphone jack (ES8323). You can switch between them while something is playing. It needs no extra co-processor firmware. Built from RT-Thread's K1 audio and DMA code and Apache NuttX's ES8388 codec driver (both Apache-2.0), plus OpenBSD's `smtiic` I2C code (ISC). The driver as a whole is Apache-2.0.
* **GPU (PowerVR, K1 path):** the BXE-2-32 GPU with Vulkan, and OpenGL through Zink (vkcube about 128 fps). The K1 power and clock code is Beacon's own (MIT). It sits on top of RenkuOS's PowerVR driver, which was ported from Linux's Imagination driver (GPL-2.0-only OR MIT). The GPU firmware is Imagination's, under its own licence.
* **Video decoding (linlon_k1):** the K1's video engine decodes H.264, H.265 and VP9 in hardware, about 92-95 fps at 1080p through FFmpeg, with output identical to software decoding. It is a port of Arm China's Linlon driver from SpacemiT's Linux 6.6 tree (GPL-2.0-only). The decoder firmware is SpacemiT's (BSD-3-Clause).
* **Video layer (saturn_overlay):** shows decoded video on the display's hardware video layer, scaled by the display hardware next to the desktop. Screenshots include the video. Register facts come from SpacemiT's Linux display driver and U-Boot (GPL-2.0) and were checked against RT-Thread (Apache-2.0). The driver is GPL-2.0-only.
* **Temperature guard (k1_thermal):** reads the CPU temperature (`cat /dev/power/k1_thermal/0`) and lowers the clock at 95 °C and again at 110 °C. It speeds up again below 85 °C. Beacon's own code (MIT); sensor facts come from Linux and SpacemiT's vendor Linux.
* **CPU speed and power chip (boot loader and kernel):** if the firmware leaves the cores slower, the boot loader raises the core voltage to 1.05 V on the P1 power chip and runs all eight cores at 1.6 GHz. With the card's boot chain the Jupiter already starts at 1.6 GHz (About Beacon shows 8 CPUs at 1.60 GHz). Restart and power-off go through the P1 chip (tested on both boards). On the RV2, Beacon also switches on the Wi-Fi power rails. Beacon's own code (MIT), apart from the I2C routines, which come from OpenBSD's `smtiic` (ISC). Facts come from Linux, OpenSBI and the vendor U-Boot.
* **Milk-V Jupiter Wi-Fi (rtw89):** a new driver for the Realtek RTL8852BS SDIO module: WPA2 joins and web browsing in Netfarer over Wi-Fi. It is ported from Linux's `rtw89` (GPL-2.0 OR BSD-3-Clause) and Realtek's `rtl8852bs` vendor driver as kept by Armbian (GPL-2.0). The driver is GPL-2.0. The firmware comes from linux-firmware under Realtek's licence, in its own package. See "Milk-V Jupiter Wi-Fi: known limits".

### Milk-V Mars

The Mars runs from its factory firmware, with no changes to the board.
Getting it there took five fixes, all in Beacon's own drivers:

* **CPU:** the JH7110's small S7 core is skipped by checking each core's
  instruction set in the device tree, so it is no longer started as an
  application core.
* **SD card:** the SD controller's clock is read from the clock controller
  (198 MHz on the Mars, not the 50 MHz assumed before), so the card runs at
  the right speed and the system disk is found.
* **USB:** the Mars firmware switches off the PCIe port its USB 3 chip
  (VIA VL805) sits on; Beacon switches it back on for the Mars only.
* **Keyboard and mouse speed:** the PCIe port now has memory access and bus
  mastering enabled, so USB interrupts arrive; until then input was polled.
* **Restart and power-off** go through the Mars's AXP15060 power chip.

### Sega Genesis emulators and games

* **Genesis Plus GX** 1.7.4 and **PicoDrive** 2.05, both libretro cores,
  run in a small SDL2 front end written for Beacon. They open in a window
  (F11 or Alt+Enter for full screen).
* **Controllers:** presets for popular pads (Switch HORIPAD and Pro
  Controller, 8BitDo M30 / SN30 Pro, Xbox, PlayStation, Logitech F310/F710,
  Genesis/Mega Drive 6-button and generic USB pads). Press **F1** or hold
  **Start + Mode** for the controller menu: remap buttons, remap the
  keyboard, or swap players 1 and 2. The keyboard and the first pad both
  control player 1; a second pad is player 2.
* **Licences:** both emulator cores are free for non-commercial use only,
  so **Beacon cards that include them may not be sold**. The four games are
  © Noor Elahi, all rights reserved, and are free to play on Beacon.
* **USB game pads:** includes fixes, adapted from RenkuOS (MIT), for a
  kernel panic when a pad was unplugged.

### Boot chain on the card

The card's GPT now also holds SpacemiT's SD boot chain (bootinfo, FSBL/SPL,
OpenSBI, U-Boot), copied unchanged from Milk-V's Bianbu 2.1.1. Its source code
is attached to this release, as the GPL requires:

* `uboot-2022.10-aebacc0c.tar.gz` (github.com/spacemit-com/uboot-2022.10,
  commit aebacc0c, GPL-2.0+)
* `opensbi-7947489e.tar.gz` (github.com/spacemit-com/opensbi, branch
  k1-bl-v2.2.y, commit 7947489e, BSD-2-Clause)

The boot settings on the card pick the right device tree for each board:
Orange Pi's own RV2 tree (from Orange Pi's U-Boot, v2022.10-ky 89bff4a7) and
the Milk-V Jupiter tree (from Milk-V's U-Boot). Beacon also switches on, by
itself, the RV2 power rails that Orange Pi's U-Boot normally enables
(GPIO116 Wi-Fi power and PMIC SWITCH1), so RV2 Wi-Fi works under either
U-Boot.

## Known issues

* **Orange Pi RV2 USB:** on our test board the on-board USB hub has been dead
  since 2026-12-08 under every firmware, including Orange Pi's own image, so
  RV2 USB is untested in 0.7.1.
* **Milk-V Jupiter Wi-Fi** is new and limited: see "Milk-V Jupiter Wi-Fi: known limits" below.
* **YouTube and other heavy pages load slowly in Netfarer**, and video stutters until loading finishes: see "Video in Netfarer: what to expect".
* **K1 temperature guard:** the guard runs and reads the temperature, but in our heat tests the CPU never got above about 38 °C, so throttling has not yet been seen on hardware.
* **Jupiter audio crackle, seen once:** in one session, YouTube audio crackled and the video ran slow. After a restart it played cleanly, and a 12-minute retest was clean. Cause unknown.
* **WebGL renders without antialiasing (MSAA)**, and there is **no WebGL 2**.
* **Screenshots on the JH7110 boards** (Orange Pi RV, VisionFive 2, VisionFive 2 Lite, Mars) may still show a dark rectangle where hardware video plays. A fix is included but not yet confirmed on those boards. The K1 boards capture the video.
* **One hard lockup, not reproduced and unresolved:** the Orange Pi RV once locked up hard with several Rise of the Triad copies open. If it happens to you, a serial log is very welcome.
* **Boot from the SD card only.** Booting from USB, NVMe or through GRUB is not supported yet.
* **Rise of the Triad's first-run download box** closed once without downloading during testing; it worked when retried.
* The Vulkan `occlusionquery` sample faults the GPU (device lost). Compute shaders that use 16 KB of shared memory are very slow. There are no cross-process GPU fences.
* Zink on this GPU offers OpenGL 2.1 only, so programs that need OpenGL 3 (UZDoom, SuperTux's default renderer) don't run on the GPU yet.
* On the JH7110 boards, hardware H.264 decoding showed one unexplained 70-frame corruption in about 1,700 test passes, and hardware H.265 decoding stays opt-in.
* OpenTTD aborted once in five runs on quit (a libroot mutex assertion); not reproduced since.
* Chocolate Doom's default smooth scaling costs an extra GPU pass; the Deskbar launchers turn it off (`-nosmoothscale`).
* The first boot unpacks packages and takes a few minutes; `package_daemon` may show a crash dialog then (click *Terminate*).
* **Time zone at first login:** Beacon makes one HTTPS request to ipapi.co to suggest a time zone, which you confirm or change. Nothing else is sent, and it does not run again.
* Carried over from earlier releases, not re-checked for 0.7.1:
  * Occasional kernel panic "Failed to acquire spinlock".
  * Some keyboards with gaming "N-key rollover" reports may not type.
  * The HDMI picture is still the one U-Boot set up; a full display driver is planned.
  * Wi-Fi round trips are never under about 10 ms on the Orange Pi RV (the driver polls).

### Milk-V Jupiter Wi-Fi: known limits
- **Bands:** 2.4 GHz channels 1-13 and 5 GHz 36-165 are scanned; 52-144 are listen-only (DFS). Joins are tested only on 2.4 GHz.
- **Speed:** legacy 802.11b/g/a rates only, up to 54 Mbit/s. No 802.11n/ac/ax yet.
- **Security:** WPA2-Personal (CCMP) and open networks, with encryption done in software. No WPA3 yet.
- **Transmit power:** world-wide limits, with no country setting yet.
- **Power save:** none yet, and the CPU and bus load is higher than it needs to be.
- **Scanning:** a full scan takes about 10-15 s. Joining is fast.
- **Modes:** station only. Bluetooth on the same module is not supported yet.

## Flashing

1. Download `beacon-0.7.1-riscv64.image.xz` and its `.sha256` file, and
   check the SHA-256 (`343df6b48c7515a173f1c1ed8b581da1847fe089420951a5473608f51ffa7a3c`).
2. Write it to a microSD card of 4 GB or more. **This erases the card.**
   * Windows / macOS: use Raspberry Pi Imager (*Use custom*, then pick the
     `.xz` file) or balenaEtcher. If Windows offers to format the card
     afterwards, click *Cancel*.
   * Linux:

     ```
     xzcat beacon-0.7.1-riscv64.image.xz | sudo dd of=/dev/disk/by-id/<your-card> bs=4M conv=fsync status=progress
     ```
3. Put the card in the board, connect HDMI, a USB keyboard and a mouse, and
   power on. On the VisionFive 2, set both boot switches to **L** (QSPI).
   The Orange Pi RV2 and Milk-V Jupiter boot from the card by themselves.
4. The first boot takes a few minutes. Afterwards a notification asks you to
   **restart once**, so that Beacon can use the whole card.

## Credits and licences

* Beacon's own code is MIT. Haiku's code keeps its licences (mostly MIT).
  Drivers adapted from other projects keep their licences; each says so in
  its files and in a `THIRD_PARTY.md`.
* Firmware packages in the image are redistributed unmodified with their
  notices (Imagination PowerVR, Chips&Media Wave511, AICSemi, SpacemiT
  video decoder, Realtek RTL8852BS).
* The SpacemiT boot chain on the card is unmodified; its source is attached
  to this release.
* Genesis Plus GX and PicoDrive are free for non-commercial use only:
  **Beacon cards that include them may not be sold**. The four Genesis games
  are © 2026 Noor Elahi, all rights reserved.
* Webscape Netfarer: based on Mozilla Firefox; not affiliated with or
  endorsed by Mozilla. It bundles **uBlock Origin** by Raymond Hill and
  contributors (GPL v3, unmodified).

## Thanks

Beacon 0.7.1 stands on the work of many people. Thank you to:

* **Haiku** and its contributors, for the system Beacon is built on.
* **RenkuOS** and its contributor atomozero, for the PowerVR GPU driver, the Mesa patches for Vulkan and OpenGL, and the USB fix for unplugging game pads. Thanks also to **Icenowy Zheng** and **Dominique Belhachemi** for the GPU power-up sequence.
* The **Linux** kernel developers, whose SpacemiT K1 SD, USB, PowerVR and rtw89 Wi-Fi drivers we ported or learned the hardware from.
* **SpacemiT**, for its Linux, U-Boot and OpenSBI trees and the video decoder firmware; **Arm China**, for the Linlon video driver; and the **U-Boot** and **OpenSBI** projects, whose code is in the boot chain on the card.
* **Imagination Technologies**, for the PowerVR firmware and the open Linux GPU driver, and the **Mesa** project, for the Vulkan and OpenGL (Zink) drivers.
* **Milk-V** (the Bianbu boot chain and the Jupiter device tree) and **Orange Pi** (the RV2 device tree and U-Boot).
* **OpenBSD** (Ethernet, PHY and I2C code), **RT-Thread** and **Apache NuttX** (audio code), and **Realtek** and **Armbian** (the RTL8852BS driver).
* **Genesis Plus GX** by **Charles MacDonald** and **Eke-Eke**, with the Musashi (Karl Stenerud) and MAME sound cores; **PicoDrive** by **notaz** and **irixxxx** (originally by Dave); and the **libretro** / RetroArch team.
* **Mozilla**, for Firefox, which Netfarer is built from.
