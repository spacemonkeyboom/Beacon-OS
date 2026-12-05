<!-- SPDX-License-Identifier: MIT -->
# Beacon 0.6 (December 2026)

Beacon aims to be **a daily-drivable Haiku distribution for a wide range of
hardware**, starting with small RISC-V boards. It is an independent,
AI-assisted fork of [Haiku](https://www.haiku-os.org/). It stays
binary-compatible with Haiku, so Haiku and BeOS-style applications run
unchanged. Beacon never submits code to Haiku and is not affiliated with or
endorsed by Haiku, Inc.

One SD card image runs on the **Orange Pi RV**, the **VisionFive 2 Lite** and
the **VisionFive 2** (StarFive JH7110 / JH7110S). The board's own U-Boot
starts Beacon, and nothing on the board is changed.

Image: `beacon-0.6-riscv64.mmc.image.xz`, SHA-256 `913552b4f33d1265559a512451eaddf53439daeac77c7baced3c262fb5aed09b`
(also in the `.sha256` file next to it).
Download: [beacon-0.6-riscv64.mmc.image.xz](https://github.com/spacemonkeyboom/Beacon-OS/releases/download/v0.6/beacon-0.6-riscv64.mmc.image.xz) (about 612 MiB;
the release page is [v0.6](https://github.com/spacemonkeyboom/Beacon-OS/releases/tag/v0.6)).

## In short

* **The CPU now runs at 1.5 GHz**, up from 1.0 GHz.
* **Webscape Netfarer**, our Firefox-based browser, **comes with the image**
  and is the default browser. WebPositive stays installed.
* **YouTube page load went from about 4 minutes to about 45 seconds** in
  Netfarer. **YouTube is now usable: the video plays well enough to watch, on all
  three boards.**
  It is admittedly slow: you wait about 45 seconds for the page, and speeding
  that up is ongoing work.
* **Video goes straight to the display hardware** (the overlay plane), and
  H.264 is decoded in hardware.
* **Faster memory copies across the whole system**, many Wi-Fi fixes, a
  shutdown that saves your data properly, new boot screens and five Christmas
  wallpapers.

## What's new in 0.6

### Speed

* **1.5 GHz CPU on the JH7110.** The board firmware left the CPU at 1.0 GHz,
  while Linux on the same boards runs it at 1.5 GHz. Beacon's boot loader now
  raises the CPU voltage first (using the chip's own factory setting) and then
  the clock, once, at boot. Measured on the Orange Pi RV: 1,500,000,450 Hz.
  * **VisionFive 2 Lite (JH7110S):** runs at its rated 1.25 GHz. You can opt
    in to 1.5 GHz, at your own risk, because it is above the chip's rating.
  * **To opt out:** pick *Keep CPU at firmware clock* in the boot menu (press
    Space early while booting), or add `beacon_no_cpu_boost true` to
    `~/config/settings/kernel/drivers/kernel`. Safe mode also turns the boost
    off.
  * Full details: [CPU-CLOCK.md](CPU-CLOCK.md).
* **Faster memory copies everywhere.** `memcpy`, `memmove`, `memset`,
  `memcmp` and `strcmp` were rewritten for RISC-V. This covers applications,
  the kernel, the boot loader and the runtime loader. The old code fell back
  to copying one byte at a time whenever the two buffers were not lined up
  the same way. That is common, and the U74 cores have no hardware support
  for unaligned access. The new code never makes an unaligned access. The
  ABI is unchanged, so existing programs keep working.
  Details: [fastmem-riscv64.md](fastmem-riscv64.md).

### Video and the browser

* **Webscape Netfarer 0.2-4 is in the image** and opens web links and HTML
  files. It is based on Firefox 160 and bundles uBlock Origin. WebPositive
  stays installed. It comes with two looks: **modern**, the standard
  Firefox-style interface (default), and **retro**, a 1997-style interface
  with a big toolbar and the W globe (Deskbar > Applications > Netfarer
  Retro). Switching between them inside the browser is coming later.
  The uBlock Origin button sits in the Extensions menu, and Deskbar shows
  Netfarer's own icon while it runs. Netfarer has its own release notes:
  [Webscape Netfarer 0.2-4](https://github.com/spacemonkeyboom/Webscape-Netfarer/releases/tag/netfarer-0.2-4).
* **Video on the display's overlay plane.** The `dc8200_overlay` driver
  (version 2) can now stream video frames straight to the JH7110 display
  controller's overlay plane, under the desktop and with a colour key. The
  rest of the desktop is not redrawn for every frame. Netfarer uses it by
  default.
* **Hardware video decoding no longer runs out of memory as easily.** After
  long sessions the Wave511 decoder could fail with "Out of memory". It now
  splits its memory into smaller blocks and keeps freed blocks for reuse.
  *Built, being tested.*
* **Media Kit H.264 add-on for the Wave511** (for MediaPlayer). It is
  included but **not tested yet**.

### Wi-Fi (Orange Pi RV)

* **No more kernel panic on a wrong password.** *Confirmed on the board.*
* **New "Disconnect" option**, in the Deskbar network menu and in Network
  preferences.
* **Scanning works after you leave a network**, and switching between
  networks works.

### System

* **Shutdown and restart save your data properly.** Before, the kernel sent
  the "quit" signal to every program, synced the disk once and cut the power
  straight away. A program still closing its files could leave the disk
  unclean. Now Beacon:
  * syncs the disks;
  * waits up to 3 seconds for programs to finish;
  * syncs twice more before switching off.

  The Wi-Fi driver also no longer stalls shutdown when the Wi-Fi chip has
  stopped answering. *Confirmed on the board.*
* **Restart from the menu should now reset the board** (fix included, not
  confirmed on hardware yet). Restarting from
  the menu has never worked on the JH7110 boards: the firmware could not
  talk to the power chip and the board hung. The kernel now prepares that
  connection and sends the restart command itself. Until this is confirmed,
  power off and on if a restart hangs.
* **The SD card fills up even after an unclean power-off.** If the board was
  unplugged before the restart that grows the volume, the card stayed at
  1.4 GiB. The file system now grows after it repairs itself at the next
  boot.
* **The tray icons (sound, network) appear on the first boot.** A bug in
  `launch_daemon` meant only the first of several programs waiting for
  Deskbar was started. *Confirmed on the board.*
* **HDMI audio plays at the right speed** (confirmed on the Orange Pi RV and
  the VisionFive 2). HDMI sound
  played at half speed, low and crackly, ever since it first worked. The
  headphone jack was fine. The HDMI audio clock was set up at half the
  correct rate. It now matches Linux.
* **A kernel panic when using the system profiler is fixed** (a profiling
  timer stayed active after a thread ended). *Built, being tested.*

### Look

* **New boot screens.** A startup panel shows "System Starting" in Beacon's
  window style, with the lighthouse and a row of puzzle-piece icons that
  appear as the system starts. The brief flicker on the RISC-V logo screen
  is gone.
* **Five Christmas wallpapers**: snowy streets and canals at blue hour, with
  no people. The canal with the lit arched bridge (`xmas-01`) is the new
  default desktop. They were made with Grok (xAI); see Credits.
* **The boot screen helper no longer shows up in Deskbar.** The program that
  keeps the boot screen in step with your window style
  (`beacon_splash_render`) was listed as a running application long after
  boot. It is now a background application.
* **About Beacon** says 0.6.

## How fast is it now

All numbers were measured on an Orange Pi RV (JH7110) on December 4, 2026.

| What | Before | 0.6 |
|---|---|---|
| CPU clock | 1.0 GHz | **1.5 GHz** |
| YouTube watch page, Netfarer, until the page finished loading | 234-254 s | **about 45 s** (44.0-46.7 s) |
| Wikipedia / GitHub / BBC in Netfarer | (not measured) | 27-28 s / 31-33 s / 34-36 s |
| Copy 4 KB between buffers that are not lined up the same way | 349 MB/s | **about 3,000-3,100 MB/s** (about 9x) |
| Same, 256 bytes / 1 MB | | about 5-6x / 3.6x faster |
| Copy 4 KB, lined up | 3,677 MB/s | 5,153 MB/s |
| Video frame to the overlay plane, 720p at 30 fps | | 3.4 ms per frame (10% of one core) |
| Overlay test stream, 1080p | | 60 fps (48% of one core) |
| Wave511 hardware H.264 decode, 1080p (from 0.5.2) | | about 157-199 fps |

The memory copy numbers come from a test program run on the board with the
new code. The complete 0.6 image with it built in has not been timed yet.
One small case got slightly slower: 16-byte aligned copies, 806 to 747 MB/s.

## What works, and what is still slow

* **Works:** desktop, USB, Wi-Fi (Orange Pi RV and VisionFive 2 Lite), audio
  (HDMI audio at the right speed), wired Ethernet (Orange Pi RV and
  VisionFive 2), power off from the menu, WebPositive, Netfarer, hardware
  H.264 decoding, and video on the overlay plane.
* **YouTube in Netfarer:** the page loads in about 45 seconds and the video
  plays. **It is usable, and admittedly slow:** the page takes about 45
  seconds, and video can be choppy right after it starts, then keeps up.
  Faster page loads are the next goal.
* **Still slow:** big web pages in general (about 30 seconds for Wikipedia,
  GitHub or BBC). No single part of the browser is to blame any more; the
  remaining time is spread over many parts.

## Tested on hardware / not tested yet

All tests were run on December 4, 2026. Most were run on the Orange Pi RV,
on test images built from the same code and on 0.6 builds. The maintainer
booted 0.6 builds on all three boards; the final 0.6 image differs from
them only by two Deskbar fixes (Netfarer's icon for the running app, and
the boot screen helper hidden from the list of running apps).

| Item | Orange Pi RV | VisionFive 2 Lite | VisionFive 2 |
|---|---|---|---|
| CPU at 1.5 GHz (Lite: 1.25 GHz) | **Tested** | Not tested | Not tested |
| Lite at 1.5 GHz (opt-in) | n/a | Not tested | n/a |
| Netfarer YouTube load about 45 s, video watchable | **Tested** | **Tested** | **Tested** |
| Overlay plane: test stream, moving and scaled, Netfarer video | **Tested** | Not tested | Not tested |
| Wi-Fi: wrong password, Disconnect, scan after leaving, switching networks | **Tested** | n/a (different Wi-Fi chip) | n/a (no Wi-Fi) |
| Tray icons on first boot | **Tested** | Not tested | Not tested |
| New boot screens, no flicker | **Tested** | Not tested | Not tested |
| Shutdown waits and syncs (clean disk at next boot) | **Tested** | Not tested | Not tested |
| Power off from the menu | **Tested** | **Tested** | Not tested |
| Wired Ethernet | **Tested** (fixed address) | n/a (Wi-Fi tested instead) | **Tested** |
| Card fills on first boot | **Tested** | Not tested | Not tested |
| Card fills after an unclean power-off (grow after repair) | Tested on the laptop only | Not tested | Not tested |
| Faster memory copies (test program on the board) | **Tested**, all checks passed | Not tested | Not tested |
| Faster memory copies built into the whole system | **Not tested yet** | Not tested | Not tested |
| Restart resets the board | **Not tested yet** | Not tested | Not tested |
| HDMI audio at the right speed | **Tested** | Not tested | **Tested** |
| Wave511 memory fix for long sessions | **Not tested yet** | Not tested | Not tested |
| Profiler panic fix | **Not tested yet** | Not tested | Not tested |
| Media Kit H.264 add-on | **Not tested yet** | Not tested | Not tested |
| Christmas wallpapers, canal as default | **Tested** | Not tested | Not tested |

If you try it, please tell us what works and what doesn't (see "Reporting
bugs" in the ReadMe). A serial log helps a lot.

## Known issues

* **The restart fix is not confirmed on hardware yet.** If a
  restart hangs, power off and on. Your data is already saved by then.
* **Web pages load slowly** in Netfarer (YouTube about 45 s, other big sites
  about 30 s). Video can be choppy at times.
* **The first start of Netfarer pauses for about 20 seconds** while uBlock
  Origin prepares its filter lists. Later starts don't pause.
* The first boot unpacks packages and takes a few minutes; `package_daemon`
  may show a crash dialog then (click *Terminate*).
* **Time zone at first login:** Beacon looks up a suggested time zone once,
  from your internet address, with one HTTPS request to ipapi.co, and asks
  you to confirm it or choose another. Nothing else is sent, and it does
  not run again.
* Carried over from earlier releases, not re-checked for 0.6:
  * Wi-Fi drops after being idle and doesn't always reconnect by itself.
  * Occasional kernel panic "Failed to acquire spinlock"; a fix is in
    progress.
  * Some keyboards with gaming "N-key rollover" reports may not type.
  * The boot loader still restores the HDMI picture from U-Boot's setup; a
    proper display driver is planned.
* Hardware video decoding is used by Netfarer and by programs written for
  it. H.265 is not wired up yet. VP9 and AV1 cannot be decoded in hardware
  (the Wave511 decodes only H.264 and H.265).

## Coming next

* **More browser speed.** The remaining 45 seconds on YouTube are spread
  over many parts of the browser, so we will work through them one by one.
  A likely next win is Netfarer's **disk cache**. It is currently off, as a
  workaround from when the card was full, and turning it back on is being
  tested.
* No pause on Netfarer's first start (ship uBlock Origin's filter lists
  ready-made).
* A switch between Netfarer's retro and modern looks inside the browser
  (today they are two separate menu entries).
* Confirming the restart and video memory fixes on the boards.
* Testing on the VisionFive 2 and VisionFive 2 Lite.
* Bluetooth, and a proper display driver.

## Flashing

1. Download `beacon-0.6-riscv64.mmc.image.xz` and its `.sha256` file, and
   check the SHA-256 (`913552b4f33d1265559a512451eaddf53439daeac77c7baced3c262fb5aed09b`).
2. Write it to a microSD card of 2 GB or more. **This erases the card.**
   * Windows / macOS: use Raspberry Pi Imager (*Use custom*, then pick the
     `.xz` file) or balenaEtcher. If Windows offers to format the card
     afterwards, click *Cancel*.
   * Linux:

     ```
     xz -d beacon-0.6-riscv64.mmc.image.xz
     sudo dd if=beacon-0.6-riscv64.mmc.image of=/dev/disk/by-id/<your-card> bs=4M conv=fsync status=progress
     ```
3. Put the card in the board, connect HDMI, a USB keyboard and a mouse, and
   power on. On the VisionFive 2, set both boot switches to **L** (QSPI).
4. The first boot takes a few minutes. Afterwards a notification asks you to
   **restart once**, so that Beacon can use the whole card.

## Credits and licences

* Beacon's own code is MIT. Haiku's code keeps its licences (mostly MIT).
  Some drivers adapted from Linux or U-Boot are GPL-2.0, including
  `dc8200_overlay`; each one says so in its files and in a `THIRD_PARTY.md`.
* Firmware packages in the image are proprietary and redistributed
  unmodified with their notices: `wave511_firmware` (Chips&Media) and
  `aic8800_firmware` (AICSemi, for the VisionFive 2 Lite's Wi-Fi).
* Webscape Netfarer: based on Mozilla Firefox; not affiliated with or
  endorsed by Mozilla. It bundles **uBlock Origin 1.77.4** by Raymond Hill
  and contributors (GPL v3, unmodified).
* The **Christmas wallpapers** and the **boot splash art** were made with Grok
  (xAI) image generation. The splash window title uses Noto Sans Bold (SIL
  Open Font License 1.1). Full list: `data/artwork/beacon/CREDITS.md`.
* System sounds: Kenney "Interface Sounds" (CC0).
* "Haiku" is a trademark of Haiku, Inc. RISC-V is a registered trademark of
  RISC-V International. Beacon is not affiliated with either.
