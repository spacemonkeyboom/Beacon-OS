<!-- SPDX-License-Identifier: MIT -->
<p align="center"><img src="data/artwork/beacon/beacon_wordmark.png" alt="Beacon" width="420"></p>

# Beacon

**Beacon** aims to be **a daily-drivable Haiku distribution for a wide range
of hardware**, starting with single-board computers and odd hardware. It
brings the BeOS ecosystem to as many platforms as possible. It is a fork of
[Haiku](https://www.haiku-os.org/) and stays binary-compatible with Haiku, so
Haiku and BeOS-style applications run unchanged.

Beacon is an independent project. It is based on Haiku's source code but is
**not affiliated with or endorsed by Haiku, Inc.**, and it never submits code
to Haiku. "Haiku" is a trademark of Haiku, Inc.; it is used here only to
describe where the code comes from.
RISC-V and the RISC-V logo (shown on the boot screen) are registered
trademarks of RISC-V International; Beacon is not affiliated with them.

Development is AI-assisted.

## 🎉 BEACON 0.7.1 "A DRIVER SAVED MY NIGHT": SIX BOARDS, ONE CARD 🎉

# ✅ Orange Pi RV  ✅ VisionFive 2 Lite  ✅ VisionFive 2  ✅ Milk-V Mars  ✅ Orange Pi RV2  ✅ Milk-V Jupiter

**[Beacon 0.7.1](https://github.com/spacemonkeyboom/Beacon-OS/releases/tag/v0.7.1) (December 2026):**

* **Three new boards on the same SD card:** the **Orange Pi RV2** and the
  **Milk-V Jupiter** (SpacemiT K1, eight cores at 1.6 GHz) and the
  **Milk-V Mars** (JH7110). Nothing on any board is changed or flashed.
* **On the K1 boards:** 1080p60 HDMI desktop, the PowerVR GPU with
  **Vulkan**, **hardware video decoding** (H.264, H.265, VP9) on the
  display's video layer, HDMI audio, Ethernet (both jacks on the RV2),
  restart and power-off. Wi-Fi on the RV2 and, new, on the Jupiter.
* **Sega Genesis:** two emulators, **Genesis Plus GX** and **PicoDrive**,
  with controller presets and remapping, and four original games by
  Noor Elahi: **Glorious Leader!**, **MAGApocalypse**, **Annexation Tour**
  and **Lilly Sells Jesse Into Slavery** (Games > Sega Genesis).
* **Fixed:** a kernel panic when unplugging a USB game pad.

One SD card was tested on all six boards for this release, including a
power-cut test.

> **Beacon boots only from a microSD card in the board's card slot.** Booting
> from USB storage, NVMe or through GRUB is not supported yet.
Image: `beacon-0.7.1-riscv64.image.xz` (about 716 MiB), SHA-256
`343df6b48c7515a173f1c1ed8b581da1847fe089420951a5473608f51ffa7a3c`.

<p align="center">
  <img src="docs/beacon/screenshots/0.7.1/jupiter-youtube.jpg" alt="Netfarer playing YouTube with hardware decoding on a Milk-V Jupiter, Beacon 0.7.1" width="420">
  <img src="docs/beacon/screenshots/0.7.1/glorious-leader-gameplay.jpg" alt="Glorious Leader! in Genesis Plus GX on Beacon 0.7.1" width="420">
</p>

Full list and exactly what was and was not tested on hardware:
[RELEASE-NOTES-0.7.1.md](docs/beacon/RELEASE-NOTES-0.7.1.md).

### Beacon 0.7 "Usable Speed"

**[Beacon 0.7](https://github.com/spacemonkeyboom/Beacon-OS/releases/tag/v0.7) (December 2026):**

* **The PowerVR GPU is switched on, on all three boards** (the VisionFive 2
  Lite has the same GPU): **Vulkan** through Mesa's `pvr` driver and
  **OpenGL 2.1** through Zink, at 594 MHz with a thermal limit.
* **WebGL 1 in Netfarer, on the GPU**: about 55 fps, and get.webgl.org works.
  No WebGL 2 and no antialiasing yet.
* **A new Games menu** in Deskbar, with each game's own icon: TekWar, Rise of
  the Triad (shareware downloaded on first launch, never bundled), Chocolate
  Doom with the DOOM shareware and Freedoom, and OpenTTD.
  Chocolate Doom runs fullscreen at 1080p at about 51 fps.
* **Fullscreen games draw straight into the display's buffers** (four
  scan-out buffers), with no copies through app_server.
* **Choose headphones or HDMI** from the Deskbar speaker icon (right-click >
  Output). The choice survives reboots and power cuts. HDMI audio works on
  all three boards.
* **Netfarer 0.2-7** starts faster on a fresh profile (YouTube full page
  about 60 → 48 s). The first YouTube load after boot is still slow (about
  60 s); YouTube itself needs about 36-42 s on this CPU.
* **Your Wi-Fi network is rejoined automatically after a restart**, and
  Wi-Fi no longer stops working after about 36 hours.
* **Fixed:** the Netfarer freeze on YouTube, two kernel panics, **file data
  lost after a crash or power cut** (a stock Haiku bug), apps that hung when
  started from some Deskbar entries, and a Midi Kit crash. A software
  restart is now confirmed to reset the Orange Pi RV.

One SD card was tested on all three boards for this release.
Image: `beacon-0.7-riscv64.mmc.image.xz` (about 690 MiB), SHA-256
`13dea138e924d7d63e5c15423a4d92d765112f844462517cb54bc90cc66e4dc1`.

Full list, measured numbers, and exactly what was and was not tested on
hardware:
[RELEASE-NOTES-0.7.md](docs/beacon/RELEASE-NOTES-0.7.md).

Some of the new games on Beacon 0.7, captured on an Orange Pi RV
([more in the Games section](#-games-07)):

<p align="center">
  <img src="docs/beacon/screenshots/0.7/doom.jpg" alt="Chocolate Doom running the DOOM shareware episode in a window on Beacon 0.7" width="420">
  <img src="docs/beacon/screenshots/0.7/openttd.jpg" alt="OpenTTD 14.1 main menu on Beacon 0.7" width="420">
</p>

Netfarer's modern look (screenshots from 0.6):

<p align="center">
  <img src="docs/beacon/screenshots/0.6/netfarer-youtube.jpg" alt="Webscape Netfarer (modern look) playing a YouTube video on Beacon 0.6, Orange Pi RV" width="860">
</p>
<p align="center">
  <img src="docs/beacon/screenshots/0.6/netfarer-bbc-news.jpg" alt="BBC News in Netfarer on Beacon 0.6" width="420">
  <img src="docs/beacon/screenshots/0.6/netfarer-news24-australia.jpg" alt="Australian news site News24 (skynews.com.au now opens it) in Netfarer" width="420">
</p>
<p align="center">
  <img src="docs/beacon/screenshots/0.6/netfarer-dw.jpg" alt="DW in Netfarer on Beacon 0.6" width="420">
  <img src="docs/beacon/screenshots/0.6/netfarer-haiku-os.jpg" alt="haiku-os.org in Netfarer on Beacon 0.6" width="420">
</p>

Netfarer has two looks. **Modern** is the standard Firefox-style interface
(the default). **Retro** is a 1997-style interface with a big toolbar and the
W globe (Deskbar > Applications > Netfarer Retro, or `netfarer-retro`).
Switching themes inside the browser is coming later.

<p align="center">
  <img src="docs/beacon/screenshots/0.6/netfarer-retro-youtube.jpg" alt="Netfarer's retro interface playing a YouTube video on Beacon 0.6" width="420">
  <img src="docs/beacon/screenshots/0.6/netfarer-retro-bbc-news.jpg" alt="BBC News in Netfarer's retro interface" width="420">
</p>

More screenshots, both looks: [docs/beacon/screenshots/0.6](docs/beacon/screenshots/0.6/).

### How fast is it now

Measured on an Orange Pi RV, December 4-7, 2026:

| What | Before | Now |
|---|---|---|
| CPU clock | 1.0 GHz | **1.5 GHz** (0.6) |
| GPU | not used (software OpenGL) | **PowerVR, Vulkan + OpenGL 2.1, 594 MHz** (0.7) |
| Chocolate Doom 1080p, window / fullscreen | 18 / 0.1-8 fps | **55.8 / about 51 fps** (0.7) |
| WebGL 1 in Netfarer | not available | **about 47-55 fps on the GPU** (0.7) |
| YouTube in Netfarer, full page | 234-254 s (0.5) | about 45 s (0.6, warm); **about 48 s on a fresh profile** (0.7, was 60 s) |
| YouTube, first launch right after boot | | about 60 s to a usable page, 78 s full (0.7) |
| Wikipedia / GitHub / BBC in Netfarer | | 27-28 s / 31-33 s / 34-36 s (0.6) |
| Misaligned 4 KB memory copy | 349 MB/s | about 3,000-3,100 MB/s (0.6) |
| 720p video frame to the overlay plane | | 3.4 ms (10% of one core) (0.6) |

| Board | Status |
|---|---|
| Orange Pi RV (JH7110) | Desktop, USB, Wi-Fi (rejoins after restart), HDMI audio and 3.5 mm jack (switch in Deskbar), Ethernet, WebPositive, Netfarer with YouTube and WebGL, **PowerVR GPU (Vulkan, OpenGL 2.1)**, games, hardware H.264 decoding, video overlay, 1.5 GHz |
| VisionFive 2 Lite (JH7110S) | Desktop, built-in Wi-Fi (WPA2), USB keyboard and mouse, HDMI audio, WebPositive, Netfarer with YouTube (hardware decoding) and WebGL, **PowerVR GPU**, games, power off (other 0.7 features not re-checked on it) |
| VisionFive 2 (JH7110) | Desktop, USB keyboard and mouse, HDMI audio, wired Ethernet, Netfarer with YouTube and WebGL, **PowerVR GPU**, games (other 0.7 features not re-checked on it) |
| Milk-V Mars (JH7110) | **New in 0.7.1.** Desktop, SD boot from its factory firmware, USB keyboard, mouse and game pad, Ethernet, HDMI audio, **PowerVR GPU**, Netfarer with YouTube, Genesis games, restart and power-off |
| Orange Pi RV2 (SpacemiT K1) | **New in 0.7.1.** Desktop 1080p60, **both Ethernet jacks**, Wi-Fi (AP6256), HDMI audio and headphone jack, **PowerVR GPU (Vulkan)**, hardware video decoding, restart and power-off, 8 GB RAM. USB untested (our board's USB hub is faulty) |
| Milk-V Jupiter (SpacemiT K1) | **New in 0.7.1.** Desktop 1080p60, USB keyboard and mouse, Ethernet, Wi-Fi (new RTL8852BS driver, limited), HDMI audio, **PowerVR GPU (Vulkan)**, hardware video decoding, Netfarer with YouTube, restart and power-off, 16 GB RAM |

Earlier releases:
[0.6](https://github.com/spacemonkeyboom/Beacon-OS/releases/tag/v0.6)
(December 2026) brought 1.5 GHz, Netfarer built in and YouTube you can watch
([notes](docs/beacon/RELEASE-NOTES-0.6.md),
[screenshots](docs/beacon/screenshots/0.6/)).
[0.5.2](https://github.com/spacemonkeyboom/Beacon-OS/releases/tag/v0.5.2)
(December 4, 2026) brought hardware H.264 decoding and the whole SD card
([notes](docs/beacon/RELEASE-NOTES-0.5.2.md),
[screenshots](docs/beacon/screenshots/0.5.2/)).
[0.5.1](https://github.com/spacemonkeyboom/Beacon-OS/releases/tag/v0.5.1)
(November 26, 2026) was the first single image for all three boards. It
brought the Lite's built-in Wi-Fi, with a new driver for its AICSemi
AIC8800D80 chip. Details in
[docs/beacon/FINDINGS.md](docs/beacon/FINDINGS.md).

## 🎮 GAMES (0.7)

Beacon 0.7 adds a top-level **Games** menu in Deskbar, to show off the GPU
(on all three boards):

* **TekWar** (JFTekWar) with the freely distributed 1995 shareware demo data.
  Video mode menu and Alt+Enter for full screen.
* **Rise of the Triad** (Taradino). The game data is **not bundled**: on
  first launch it offers to download Apogee's official, unmodified v1.3
  shareware, checks it and installs it in your home folder.
* **Chocolate Doom** with the **DOOM shareware episode** and **Freedoom
  Phase 1 and 2**: about 51 fps fullscreen at 1080p.
* **OpenTTD** (with OpenGFX, OpenSFX and OpenMSX music; the automated survey
  is off unless you turn it on).

**Emilia Pinball was dropped from 0.7** (its table no longer draws with
Mesa 26), and so was UZDoom (it needs OpenGL 3.2, planned after 0.7).

Captured on the board (games in a window):

<p align="center">
  <img src="docs/beacon/screenshots/0.7/tekwar.jpg" alt="TekWar (JFTekWar) with the shareware demo data in a window on Beacon 0.7" width="420">
  <img src="docs/beacon/screenshots/0.7/rott.jpg" alt="Rise of the Triad (Taradino, shareware) title screen on Beacon 0.7" width="420">
</p>
<p align="center">
  <img src="docs/beacon/screenshots/0.7/freedoom1.jpg" alt="Freedoom Phase 1 in Chocolate Doom on Beacon 0.7" width="420">
  <img src="docs/beacon/screenshots/0.7/freedoom2.jpg" alt="Freedoom Phase 2 in Chocolate Doom on Beacon 0.7" width="420">
</p>

Details, controls and credits: [GAMES.md](docs/beacon/GAMES.md) and
[games/THIRD_PARTY.md](docs/beacon/games/THIRD_PARTY.md).

DOOM is a trademark of id Software; TekWar is a trademark of its owners; Rise
of the Triad is a trademark of Apogee Software, Ltd. These packages are not
made, endorsed or supported by id Software, ZeniMax, Capstone, IntraCorp, the
TekWar rights holders or Apogee.

## 🦀 RUST RUNS ON RISC-V BEACON

Rust 1.100 now has a built-in `riscv64gc-unknown-haiku` target. The standard
library passes threads, files, networking and unwinding tests on the board.
This is the first step toward **Firefox on RISC-V Beacon**. See
[docs/beacon/rust](docs/beacon/rust).

## Webscape Netfarer, the Beacon browser

Beacon's own browser, **Webscape Netfarer**, is a Firefox-based fork with a classic interface and an
animated W emblem. It lives in its own repository so other distributions can use it too:
[spacemonkeyboom/Webscape-Netfarer](https://github.com/spacemonkeyboom/Webscape-Netfarer).

Since Beacon 0.6 Netfarer **ships in the image** and is the default browser
(WebPositive stays installed). Beacon 0.7 has version 0.2-7; its own release
on the [Webscape Netfarer](https://github.com/spacemonkeyboom/Webscape-Netfarer) page follows separately.
It bundles uBlock Origin, plays YouTube with hardware H.264 on the overlay
plane, and runs **WebGL 1 on the GPU** (about 55 fps). It is usable for
watching video, but the first YouTube load is slow: about 60 seconds after
boot, about 48 seconds on a fresh profile, and YouTube itself needs about
36-42 seconds on this CPU.

On November 30, 2026 it first opened on the Orange Pi RV's HDMI display and loaded the
YouTube page skeleton:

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
| **Wi-Fi** | Works: AP6256 (BCM43456), scan, WPA/WPA2, DHCP; **rejoins your network after a restart (0.7)**; no more stall after ~36 h (0.7) | **Works (0.5):** built-in AIC8800D80, new `aic8800` driver; scan, WPA2, DHCP, reconnects after a power cycle; rejoin after restart not tested on the Lite | No built-in Wi-Fi |
| **Audio** | **HDMI audio: works, tested.** 3.5 mm jack also works. **Deskbar speaker > Output** switches Headphones / HDMI while playing, remembered after reboots and power cuts (0.7). No automatic switching: no headphone-detect line | **HDMI audio: works, tested** (the Lite has no headphone jack) | **HDMI audio: works, tested**; Deskbar Output switch and 3.5 mm jack not tested yet. No headphone-detect line on the board |
| Wired Ethernet | **Works:** tested with link, a fixed IP address, SSH, and file copy (DHCP not tested yet) | In the image, not tested yet | **Works (0.6)** |
| Web browser: WebPositive (HTTPS) | Works | Works | Works |
| **Hardware video decoding** (Wave511, H.264 to 1080p) | **Works** (0.5.2); used by Netfarer. Media Kit plug-in included, not tested | **Works (0.7):** YouTube in Netfarer, 0 dropped frames | Not tested |
| **Video overlay plane** (DC8200, colour key) | **Works (0.6)**; Netfarer uses it by default | Not tested | Not tested |
| **GPU** (PowerVR BXE-4-32: Vulkan via Mesa `pvr`, OpenGL 2.1 via Zink) | **Works (0.7)**, 594 MHz with a thermal limit; WebGL 1 in Netfarer; fullscreen scan-out | **Works (0.7)**: same GPU; driver loads, WebGL in Netfarer, games | **Works (0.7)**: driver loads, WebGL in Netfarer, games |
| **CPU clock** | **1.5 GHz (0.6)** | 1.25 GHz (rated); 1.5 GHz opt-in, at own risk; not tested | 1.5 GHz; not tested |
| Restart | **Software restart confirmed** (`shutdown -r`, December 6, 2026); the menu entry uses the same path, not re-checked for 0.7 | Fix in 0.6, not tested | Fix in 0.6, not tested |
| Power off from the menu | **Works (0.6)** | **Works (0.6)** | Not tested |
| YouTube in Netfarer | **Usable**, slow first load (about 60 s after boot, about 48 s on a fresh profile) | **Usable** with hardware decoding, admittedly slow page loads | **Usable**, admittedly slow page loads |
| Bluetooth | Planned | Planned | Planned |

On all three boards:

| Area | Status |
|---|---|
| microSD card | Works (new `dw_mmc` driver, PIO) |
| Uses the whole card (grows on first boot, restart once) | Works (tested on the Orange Pi RV); 0.6 also recovers after an unclean power-off ([FILL-CARD.md](docs/beacon/FILL-CARD.md)) |
| Shutdown waits for programs and syncs the disks | Works (0.6, tested on the Orange Pi RV) |
| File data reaches the card within about 33 s, even without a clean shutdown | **Fixed in 0.7** (stock Haiku bug since upstream commit `3bfaa91290`); power-cut test on the Orange Pi RV: 21 of 21 small files survived |
| Serial console (UART0, 115200 8N1) + kernel debugger | Works (Ctrl+] enters the debugger) |
| Full desktop: 37 apps, 22 preference panels; gcc 13, make, git and the Haiku headers on the board | Works |
| System sounds (Kenney "Interface Sounds", CC0) | Works |
| WebPositive (HaikuWebKit 1.10.0) | Works (0.4.1); no JIT/WebGL yet. Packages for other Haiku riscv64 systems: see [Releases](https://github.com/spacemonkeyboom/Beacon-OS/releases) and [WEBKIT.md](docs/beacon/WEBKIT.md) |
| Qt 5 (Core, Gui, Widgets, Network) | Runs on the board (test app); see [QT5.md](docs/beacon/QT5.md) |
| Beacon's own browser, [Webscape Netfarer](https://github.com/spacemonkeyboom/Webscape-Netfarer) (Firefox-based) | **In the image and the default browser** (0.2-7 in Beacon 0.7); **WebGL 1 on the GPU**; YouTube usable for video, slow first load (about 60 s after boot, about 48 s on a fresh profile) |
| OpenGL and Vulkan (Mesa) | **Vulkan 1.2 and OpenGL 2.1 on the PowerVR GPU (0.7)**; software OpenGL (softpipe) without the GPU. No OpenGL 3 yet |
| Games (top-level Deskbar **Games** menu) | **New in 0.7:** TekWar, Rise of the Triad, Chocolate Doom (DOOM shareware, Freedoom 1/2), OpenTTD; all start and quit on the three boards. See [GAMES.md](docs/beacon/GAMES.md) |

**For other projects:** [docs/beacon/FINDINGS.md](docs/beacon/FINDINGS.md)
lists the bugs and hardware quirks we found (RISC-V TLB faults, VL805 USB,
SDIO, OpenBSD Wi-Fi driver on Haiku, Media Kit, PowerVR and Mesa, the kernel
page writer, runtime loader locks and TLS) and how we fixed them. Many are in
code other projects share, so they may have the same bugs. Each driver
folder also has a README and a THIRD_PARTY.md.

Known issues:

* **The first YouTube load in Netfarer is slow:** about 60 s to a usable page
  on the first launch after boot, about 48 s on a fresh profile, and never
  under about 36-42 s on this CPU. Other big sites take about 30 s.
* **WebGL has no antialiasing, and there is no WebGL 2.**
* **Screenshots don't capture hardware video:** video on the display's
  overlay plane (YouTube in Netfarer, MediaPlayer) shows as a dark rectangle.
* **One hard lockup during testing** (Orange Pi RV, several Rise of the Triad
  instances open at once) was not reproduced and is unresolved.
* **Booting from USB or through GRUB is untested** (images were tested from
  the SD card only).
* Anything not listed as tested above was not re-checked on that board for
  0.7 (board results:
  [RELEASE-NOTES-0.7.md](docs/beacon/RELEASE-NOTES-0.7.md)).
* The first boot after flashing unpacks packages and takes a few minutes;
  `package_daemon` may show a crash dialog then (click *Terminate*).
* **Time zone at first login:** Beacon looks up a suggested time zone once,
  from your internet address, with one HTTPS request to ipapi.co, and asks
  you to confirm it or choose another. Nothing else is sent, and it does
  not run again.
* Occasional kernel panic "Failed to acquire spinlock" (stale-TLB fault
  during an interrupt); a fix is in progress.
* Some keyboards with gaming "N-key rollover" reports may not type.
* The boot loader currently restores the HDMI pipeline from U-Boot's state;
  a proper display driver is planned.

Coming next: OpenGL 3.2 on the GPU (for UZDoom, SuperTux and desktop WebGL),
WebGL antialiasing, a faster first YouTube load, a switch between Netfarer's
retro and modern looks inside the browser, Bluetooth, and a proper display
driver.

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
     `Get-FileHash .\beacon-0.7-riscv64.mmc.image.xz` and compare it with the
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
* `BEACON_POWERVR_FIRMWARE_DIR`: `rogue_36.50.54.182_v1.fw` and
  `LICENSE.powervr` from Imagination's linux-firmware `powervr` branch, for
  the GPU ([PROVENANCE](data/beacon/powervr_firmware/PROVENANCE)).

On a running system you can also copy `chagall.bin` and `LICENSE.txt` to
`/boot/system/non-packaged/data/firmware/wave511/`.

## Licences

Beacon's own code is MIT. Haiku's code keeps its licences (mostly MIT; see
[License.md](License.md) and the headers of each file). Some Beacon drivers
are adapted from Linux or U-Boot and are **GPL-2.0**; each such driver says so
in its headers and in a `THIRD_PARTY.md` next to it, for example
`src/add-ons/kernel/busses/pci/starfive/` and
`src/add-ons/kernel/drivers/network/ether/dwmac/`, and the `dc8200_overlay` video overlay driver. The EFI boot loader's
JH7110 display bring-up (`BEACON_DC_REPLAY` in
`src/system/boot/platform/efi/arch/riscv64/arch_start.cpp`) replays a register
sequence taken from the vendor U-Boot (GPL-2.0+), so the riscv64 boot loader
binary is distributed under the GPL-2.0. Binaries built from GPL code are
distributed together with this complete source. The image also contains three
proprietary firmware packages, redistributed unmodified with their notices:
`powervr_firmware` (Imagination), `wave511_firmware` (Chips&Media) and
`aic8800_firmware` (AICSemi). The PowerVR GPU driver is based on RenkuOS's
driver (MIT); game licences are listed in
[docs/beacon/games/THIRD_PARTY.md](docs/beacon/games/THIRD_PARTY.md).

Haiku's original read-me is kept as [ReadMe.Haiku.md](ReadMe.Haiku.md).
