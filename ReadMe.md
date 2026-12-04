<!-- SPDX-License-Identifier: MIT -->
<p align="center"><img src="data/artwork/beacon/beacon_wordmark.png" alt="Beacon" width="420"></p>

# Beacon

**Beacon** brings the BeOS ecosystem to as many platforms as possible:
single-board computers and odd hardware first. It is a fork of
[Haiku](https://www.haiku-os.org/) and stays binary-compatible with Haiku, so
Haiku and BeOS-style applications run unchanged.

Beacon is an independent project. It is based on Haiku's source code but is
**not affiliated with or endorsed by Haiku, Inc.** "Haiku" is a trademark of
Haiku, Inc.; it is used here only to describe where the code comes from.
RISC-V and the RISC-V logo (shown on the boot screen) are registered
trademarks of RISC-V International; Beacon is not affiliated with them.

Development is AI-assisted.

## 🎉 BEACON 0.5.2: HARDWARE VIDEO DECODING AND THE WHOLE SD CARD 🎉

# ✅ Orange Pi RV  ✅ VisionFive 2 Lite  ✅ VisionFive 2

**[Beacon 0.5.2](https://github.com/spacemonkeyboom/Beacon-OS/releases/tag/v0.5.2)
(December 4, 2026):**

* **Hardware H.264 decoding** on the JH7110's Wave511 video decoder, with a
  streaming API: up to 1080p, every frame identical to ffmpeg's output,
  about 160-200 fps at 1080p on the Orange Pi RV. The decoder firmware is
  included.
* **The system now uses the whole SD card** (it stayed at 1.4 GiB before):
  restart once after the first boot.
* A **new boot splash**, a display **overlay test driver** for developers,
  **wired Ethernet tested** on the Orange Pi RV, and twelve new cyberpunk
  pixel-art wallpapers.

Full list, and exactly what was and was not tested on hardware:
[RELEASE-NOTES-0.5.2.md](docs/beacon/RELEASE-NOTES-0.5.2.md).
Webscape Netfarer is a separate download; WebPositive stays the built-in
browser. **Netfarer 0.2 plays YouTube on the Orange Pi RV** with this driver:
[Webscape-Netfarer releases](https://github.com/spacemonkeyboom/Webscape-Netfarer/releases).

<p align="center">
  <img src="docs/beacon/screenshots/0.5.2/netfarer-youtube-action-retro-1.jpg" alt="Netfarer 0.2 playing Action Retro on YouTube on Beacon, Orange Pi RV, hardware H.264" width="860">
</p>
<p align="center">
  <img src="docs/beacon/screenshots/0.5.2/tracker-about-cyberpunk.jpg" alt="Tracker and About Beacon on a cyberpunk wallpaper" width="420">
  <img src="docs/beacon/screenshots/0.5.2/netfarer-promo-4.jpg" alt="The Beacon promo video playing in Netfarer" width="420">
</p>

More screenshots: [docs/beacon/screenshots/0.5.2](docs/beacon/screenshots/0.5.2/).

| Board | Status |
|---|---|
| Orange Pi RV (JH7110) | Desktop, USB, Wi-Fi, audio, Ethernet, WebPositive, hardware H.264 decoding |
| VisionFive 2 Lite (JH7110S) | Desktop, built-in Wi-Fi (WPA2), USB keyboard and mouse, HDMI audio, WebPositive |
| VisionFive 2 (JH7110) | Desktop, USB keyboard and mouse, HDMI audio |

[Beacon 0.5.1](https://github.com/spacemonkeyboom/Beacon-OS/releases/tag/v0.5.1)
(November 26, 2026) was the first single image for all three boards and
brought the Lite's built-in Wi-Fi (a new driver for its AICSemi AIC8800D80
chip, written and brought up in a single day). Details in
[docs/beacon/FINDINGS.md](docs/beacon/FINDINGS.md).

## 🦀 RUST RUNS ON RISC-V BEACON

Rust 1.100 now has a built-in `riscv64gc-unknown-haiku` target. The standard
library passes threads, files, networking and unwinding tests on the board.
This is the first step toward **Firefox on RISC-V Beacon**. See
[docs/beacon/rust](docs/beacon/rust).

## Webscape Netfarer, the Beacon browser

Beacon's own browser, **Webscape Netfarer**, is a Firefox-based fork with a classic interface and an
animated W emblem. It lives in its own repository so other distributions can use it too:
[spacemonkeyboom/Webscape-Netfarer](https://github.com/spacemonkeyboom/Webscape-Netfarer).

On November 30, 2026 it opened on the Orange Pi RV's HDMI display and loaded YouTube.
The page skeleton is up. Video images were still placeholders while fonts were transferring.
The running build needs a small mmap workaround; the fix is in the Netfarer patch for the next build.

<p align="center">
  <img src="docs/beacon/screenshots/beacon-netfarer-2026-11-30.png" alt="Webscape Netfarer on an Orange Pi RV HDMI display, showing the YouTube front page skeleton" width="860">
</p>

## Screenshots

Beacon on an Orange Pi RV, November 30, 2026: WebPositive on the Haiku site,
ActivityMonitor with all four cores, and About Beacon, over the mountain-lake
wallpaper. Captured on the board itself:

<p align="center">
  <img src="docs/beacon/screenshots/beacon-orangepi-rv-2026-11-30.jpg" alt="Beacon on an Orange Pi RV: WebPositive showing the Haiku site, ActivityMonitor with all four cores, and About Beacon over a mountain lake" width="860">
</p>

Beacon 0.4 running WebPositive on an Orange Pi RV (8 GB), captured on the board itself:

<p align="center">
  <img src="docs/beacon/screenshots/beacon-0.4-webpositive.jpg" alt="Beacon 0.4: WebPositive showing The Register and Slashdot over HTTPS" width="860">
</p>
<p align="center">
  <img src="docs/beacon/screenshots/beacon-0.4-webpositive-2.jpg" alt="Beacon 0.4: WebPositive with a Google search for BeOS and CNN, ActivityMonitor showing all four cores" width="860">
</p>
<p align="center">
  <img src="docs/beacon/screenshots/beacon-0.4-webpositive-3.jpg" alt="Beacon 0.4: WebPositive showing the Beacon-OS GitHub page" width="860">
</p>

Beacon 0.3:

<p align="center">
  <img src="docs/beacon/screenshots/beacon-0.3-desktop.jpg" alt="Beacon 0.3 desktop: About Beacon, Terminal showing gcc 13.2 and the app list, ActivityMonitor and DeskCalc" width="860">
</p>

Beacon 0.2:

<p align="center">
  <img src="docs/beacon/screenshots/desktop-about.jpg" alt="Beacon desktop with About Beacon, Screen preferences and Tracker showing System Disk" width="860">
</p>
<p align="center">
  <img src="docs/beacon/screenshots/desktop-terminal.jpg" alt="Beacon desktop with Terminal running the SSH server" width="860">
</p>

## First targets: StarFive JH7110 boards (RISC-V)

One image (0.5 and later) boots all three boards from a microSD card, using
each board's own U-Boot; nothing on the board is changed.

| Area | Orange Pi RV (JH7110) | VisionFive 2 Lite (JH7110S) | VisionFive 2 (JH7110) |
|---|---|---|---|
| Boot from microSD (vendor U-Boot, EFI) | Works | Works | Works (boot switches on **L**, QSPI) |
| 4 CPU cores (U74), RAM | Works | Works | Works |
| HDMI desktop | Works (1920x1080) | Works | Works |
| USB keyboard, mouse | Works (VL805 over PCIe, hot-plug) | Works (new Cadence USB 3 driver) | Works (VL805 over PCIe) |
| **Wi-Fi** | Works: AP6256 (BCM43456), scan, WPA/WPA2, DHCP | **Works (0.5):** built-in AIC8800D80, new `aic8800` driver; scan, WPA2, DHCP, reconnects after a power cycle | No built-in Wi-Fi |
| **Audio** | 3.5 mm jack and HDMI, switchable while playing (`audio_output`) | **Works (0.5): HDMI** (the Lite has no headphone jack) | HDMI works; 3.5 mm jack not tested yet |
| Wired Ethernet | **Works:** tested with link, a fixed IP address, SSH, and file copy (DHCP not tested yet) | In the image, not tested yet | In the image, not tested yet |
| Web browser: WebPositive (HTTPS) | Works | Works | Works |
| **Hardware video decoding** (Wave511, H.264 to 1080p) | **Works (0.5.2)** with programs written for it (no Media Kit plug-in yet) | Not tested | Not tested |
| Restart from the menu | Doesn't reset the board yet: power off and on | Doesn't reset the board yet: power off and on | Not tested |
| Bluetooth | Planned | Planned | Planned |

On all three boards:

| Area | Status |
|---|---|
| microSD card | Works (new `dw_mmc` driver, PIO) |
| Uses the whole card (grows on first boot, restart once) | New in 0.5.2, not yet tested on a board ([FILL-CARD.md](docs/beacon/FILL-CARD.md)) |
| Serial console (UART0, 115200 8N1) + kernel debugger | Works (Ctrl+] enters the debugger) |
| Full desktop: 37 apps, 22 preference panels; gcc 13, make, git and the Haiku headers on the board | Works |
| System sounds (Kenney "Interface Sounds", CC0) | Works |
| WebPositive (HaikuWebKit 1.10.0) | Works (0.4.1); no JIT/WebGL yet. Packages for other Haiku riscv64 systems: see [Releases](https://github.com/spacemonkeyboom/Beacon-OS/releases) and [WEBKIT.md](docs/beacon/WEBKIT.md) |
| Qt 5 (Core, Gui, Widgets, Network) | Runs on the board (test app); see [QT5.md](docs/beacon/QT5.md) |
| Beacon's own browser, [Webscape Netfarer](https://github.com/spacemonkeyboom/Webscape-Netfarer) (Firefox-based) | Runs on the Orange Pi RV; separate download |
| OpenGL (Mesa, software) and Vulkan | OpenGL built, testing; Vulkan planned |

**For other projects:** [docs/beacon/FINDINGS.md](docs/beacon/FINDINGS.md)
lists the bugs and hardware quirks we found (RISC-V TLB faults, VL805 USB,
SDIO, OpenBSD Wi-Fi driver on Haiku, Media Kit) and how we fixed them. Each
driver folder also has a README and a THIRD_PARTY.md.

Known issues:

* **Orange Pi RV: a wrong Wi-Fi password crashed the kernel in 0.5.1.**
  0.5.2 includes a fix that is not tested on a board yet; check the
  password before joining.
* **Hardware video can stop after hours of use** ("Out of memory"); restart
  to recover. Fixed in the next release.
* The first boot after flashing unpacks packages and takes a few minutes;
  `package_daemon` may show a crash dialog then (click *Terminate*).
* **Time zone at first login:** Beacon looks up a suggested time zone once,
  from your internet address, with one HTTPS request to ipapi.co, and asks
  you to confirm it or choose another. Nothing else is sent, and it does
  not run again.
* The desktop may be white for a moment at startup, with patches of the
  desktop colour where the mouse moves, until the wallpaper appears.
* Wi-Fi drops after being idle and does not reconnect by itself (0.4.1).
* Occasional kernel panic "Failed to acquire spinlock" (stale-TLB fault
  during an interrupt); a fix is in progress.
* Some keyboards with gaming "N-key rollover" reports may not type.
* The boot loader currently restores the HDMI pipeline from U-Boot's state;
  a proper display driver is planned.

## Try it

1. Download the latest image from
   [Releases](https://github.com/spacemonkeyboom/Beacon-OS/releases)
   and check its SHA-256.
2. Write it to a microSD card (2 GB or larger; **this erases the card**).

   **Windows** (easiest: no unpacking needed):
   * [Raspberry Pi Imager](https://www.raspberrypi.com/software/): *Choose
     Device* → "No filtering", *Choose OS* → **Use custom** → pick the
     `beacon-*.mmc.image.xz` file, *Choose Storage* → your microSD card →
     *Next* → "No" to OS customisation → *Yes* to write.
   * or [balenaEtcher](https://etcher.balena.io/): *Flash from file* → the
     `.xz` file → *Select target* → your card → *Flash!*
   * To check the download first, in PowerShell:
     `Get-FileHash .\beacon-0.5.2-riscv64.mmc.image.xz` and compare it with the
     `.sha256` file.
   * Windows may offer to "format" the card afterwards: click **Cancel**. Windows
     cannot read Beacon's file system; that is normal.

   **macOS**: Raspberry Pi Imager or balenaEtcher, as above.

   **Linux**:

   ```
   xz -d beacon-*.mmc.image.xz
   sudo dd if=beacon-*.mmc.image of=/dev/disk/by-id/<your-card> bs=4M conv=fsync status=progress
   ```

   Use the card's `/dev/disk/by-id/...` name (`ls /dev/disk/by-id/ | grep mmc`)
   so you cannot write to the wrong disk. This erases the card.
3. Put the card in your board (Orange Pi RV, VisionFive 2 Lite or VisionFive 2),
   connect HDMI, a USB keyboard and mouse, and power on. The board's own U-Boot
   (in SPI flash) starts Beacon; nothing on the board is changed. On the
   **VisionFive 2**, set both boot switches to **L** (QSPI) first.
4. After the first boot, a notification asks you to restart once (power off
   and on): Beacon then uses the whole card.

A USB serial adapter on the debug UART (115200 baud) shows the full boot log.
Please attach it to bug reports.

## Reporting bugs

Open an issue with: board and RAM size, image name, what you did, what you saw,
and the serial log if you have one. Security problems: please open an issue
marked **security** without exploit details and we will follow up.

## Building

Beacon builds like Haiku (see [ReadMe.Compiling.md](ReadMe.Compiling.md)).
For the image (all three boards):

```
mkdir generated.riscv64 && cd generated.riscv64
../configure --cross-tools-source ../../buildtools --build-cross-tools riscv64 -j4
jam -q -j4 @nightly-mmc     # full image; @minimum-mmc for a small one
```

Firmware that may be redistributed but is not free is kept out of this
repository. The image includes it as a package when you point the build at
the files (otherwise the package is skipped and that hardware lacks
firmware):

* `BEACON_WAVE511_FIRMWARE_DIR`: a folder with `chagall.bin` and its
  `LICENSE.txt` from
  [starfive-tech/soft_3rdpart](https://github.com/starfive-tech/soft_3rdpart)
  (`wave511/firmware`), for hardware video decoding
  ([PROVENANCE](data/beacon/wave511_firmware/PROVENANCE)).
* `BEACON_AIC8800_FIRMWARE_DIR`: the AIC8800D80 files for the VisionFive 2
  Lite's Wi-Fi ([PROVENANCE](data/beacon/aic8800_firmware/PROVENANCE)).

On a running system you can also copy `chagall.bin` and `LICENSE.txt` to
`/boot/system/non-packaged/data/firmware/wave511/`.

## Licences

Beacon's own code is MIT. Haiku's code keeps its licences (mostly MIT; see
[License.md](License.md) and the headers of each file). Some Beacon drivers
are adapted from Linux or U-Boot and are **GPL-2.0**; each such driver says so
in its headers and in a `THIRD_PARTY.md` next to it, for example
`src/add-ons/kernel/busses/pci/starfive/` and
`src/add-ons/kernel/drivers/network/ether/dwmac/`. The EFI boot loader's
JH7110 display bring-up (`BEACON_DC_REPLAY` in
`src/system/boot/platform/efi/arch/riscv64/arch_start.cpp`) replays a register
sequence taken from the vendor U-Boot (GPL-2.0+), so the riscv64 boot loader
binary is distributed under the GPL-2.0. Binaries built from GPL code are
distributed together with this complete source. The image also contains two
proprietary firmware packages, redistributed unmodified with their notices:
`wave511_firmware` (Chips&Media) and `aic8800_firmware` (AICSemi).

Haiku's original read-me is kept as [ReadMe.Haiku.md](ReadMe.Haiku.md).
