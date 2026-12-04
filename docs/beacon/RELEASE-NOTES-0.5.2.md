<!-- SPDX-License-Identifier: MIT -->
# Beacon 0.5.2 (December 4, 2026)

One SD card image for the **Orange Pi RV**, the **VisionFive 2 Lite** and the
**VisionFive 2** (StarFive JH7110 / JH7110S, RISC-V). Nothing on the board is
changed: the board's own U-Boot starts Beacon.

Image: `beacon-0.5.2-riscv64.mmc.image.xz` (SHA-256 in the `.sha256` file
next to it).

## What's new

* **Hardware H.264 decoding on the JH7110 (Wave511).** A new driver,
  `wave511_jh7110` (MIT), runs the Chips&Media Wave511 video decoder:
  firmware load on request, a streaming API (open / feed / decode / get frame
  / flush, NV12 or I420 output, version 7 copies straight into the caller's
  planes), H.264 Baseline and High up to 1080p. On the Orange Pi RV the
  decoder runs at about 157-199 fps for 1080p and every decoded frame matched
  ffmpeg byte for byte (Y, Cb and Cr). API and design:
  [WAVE511-DECODE.md](WAVE511-DECODE.md), [WAVE511-HAIKU-API.md](WAVE511-HAIKU-API.md),
  [VIDEO.md](VIDEO.md). Test tool: `wave511_h264_test`.
  Applications do not use it automatically yet (there is no Media Kit
  plug-in yet). The first user is the hardware-video build of Webscape
  Netfarer, which is a separate download.
* **The decoder firmware is included.** `chagall.bin` (Chips&Media,
  proprietary, redistributable in binary form with its licence) ships
  unmodified in its own package, `wave511_firmware`, at
  `/boot/system/data/firmware/wave511/` together with its `LICENSE.txt`.
  It is not in the source repository; see "Building" in the ReadMe.
* **Display overlay test driver (developer tool).** `dc8200_overlay`
  (GPL-2.0) and `dc8200_overlay_test` show a picture on the JH7110 display
  controller's video overlay plane (XRGB, NV12, I420, YUY2, hardware
  scaling). The driver changes display registers only while its test app
  (or another client) holds the device open; closing it restores every
  register. It is the groundwork for showing video with no copy. Details:
  [DC8200-OVERLAY.md](DC8200-OVERLAY.md).
* **New boot splash:** a startup panel with the Beacon lighthouse and a row
  of puzzle-piece icons that appear as the system starts.
* **The system uses the whole SD card.** The boot volume used to stay at
  1.4 GiB whatever the card size. Now, on the first boot, Beacon grows its
  partition to the end of the card and asks you to restart once; after that
  restart the volume fills the card (up to 256 GiB). No data moves.
  Details, checks and recovery: [FILL-CARD.md](FILL-CARD.md).
  The card layout changed for this: the small VisionFive 2 FAT partition
  (table entry 3) now sits before the Beacon partition.
* **Wired Ethernet tested** on the Orange Pi RV: link, a fixed IP address,
  SSH and file copy.
* **Wallpapers:** twelve new cyberpunk pixel-art wallpapers (six
  Japanese, six American street scenes); the original wallpaper 6 (the
  redhead) is back as wallpaper 14; wallpapers 1-6 and the second
  Christmas picture are now CC0 landscape photographs. The mountain lake
  stays the default. Credits: `data/artwork/beacon/CREDITS.md`.
* **SSH:** files placed into an image by the image builder used to keep the
  build machine's mode (0664), so sshd (StrictModes) refused a pre-installed
  `authorized_keys`. The image builder now gives `~/config/settings/ssh`
  mode 0700 and the key files 0600. (The release image contains no SSH
  keys at all.)
* **Wi-Fi (Orange Pi RV): fix for the wrong-password kernel panic.** The
  Broadcom FullMAC driver could run two state changes at once while waiting
  for firmware replies (and restart the chip without its lock). It now
  serialises them. **Not tested on the board yet**; see known issues.
* **Webscape Netfarer 0.2 plays YouTube** on this driver set (separate
  download, see below).
* **About Beacon** says 0.5.2.

## Tested on hardware / not tested

The facts below come from test images built from the same code on
December 3-4, 2026. **The release image itself has not been booted yet.**

| Item | Orange Pi RV | VisionFive 2 Lite | VisionFive 2 |
|---|---|---|---|
| The 0.5.2 release image boots | **Not tested** | **Not tested** | **Not tested** |
| Fill the card (partition grow on first boot, BFS grow on restart) | **Not tested** (tested on the laptop only: real BFS code, checkfs, whole-image chain test) | **Not tested** | **Not tested** |
| New card layout (VF2 FAT before the Beacon partition) | **Not tested** | **Not tested** (the Lite's U-Boot reads `vf2_uEnv.txt` from entry 3) | **Not tested** |
| Wave511 firmware load (ioctl, from `/boot/home/chagall.bin`) | Tested (107 ms) | Not tested | Not tested |
| Wave511 firmware load from the new package location | **Not tested** | Not tested | Not tested |
| Wave511 H.264 decode, streaming API v7, 320x180 to 1080p, Baseline + High | Tested: every frame matches ffmpeg; 1080p ~157-199 fps decode, 5.6 ms copy-out | Not tested | Not tested |
| Wave511 driver attaching at boot (power, clocks, product code) | Tested (Wi-Fi stays up; firmware is no longer started at boot) | **Not tested** | **Not tested** |
| DC8200 overlay test: info, bench, XRGB / NV12 / I420 / YUY2, 2x scaling | Tested (seen on HDMI) | Not tested | Not tested |
| DC8200 overlay keyed mode | Not tested | Not tested | Not tested |
| New boot splash | Tested (seen on HDMI) | Not tested | Not tested |
| Wallpaper 14, CC0 landscapes (wallpapers 1-6) | In test images that booted; the lake default was seen on screen (Nov 30 screenshot) | Not tested | Not tested |
| Twelve cyberpunk wallpapers | **Not tested** (first time in an image) | Not tested | Not tested |
| Wired Ethernet: link, fixed IP, SSH, file copy | Tested | Not tested | Not tested |
| Wired Ethernet with DHCP | Not tested | Not tested | Not tested |
| SSH key permission fix (image builder) | Not tested on a board | Not tested | Not tested |
| Wi-Fi wrong-password panic fix | **Not tested** | Not tested | n/a |
| Netfarer 0.2 on the Wave511 driver: YouTube (with uBlock Origin) plays, hardware H.264 | Tested on a test image (Dec 4) | Not tested | Not tested |
| Everything carried over from 0.5.1 (desktop, USB, Wi-Fi, audio, WebPositive) | Tested in 0.5.1 | Tested in 0.5.1 | Tested in 0.5.1 (no Wi-Fi chip) |

If you flash it, please tell us what works and what does not (see
"Reporting bugs" in the ReadMe). A serial log helps a lot.

## Flashing

1. Download `beacon-0.5.2-riscv64.mmc.image.xz` and its `.sha256` file and
   check the SHA-256.
2. Write it to a microSD card of 2 GB or more (**this erases the card**):
   * Windows / macOS: Raspberry Pi Imager (*Use custom*, pick the `.xz`
     file) or balenaEtcher. If Windows offers to format the card afterwards,
     click *Cancel*.
   * Linux:

     ```
     xz -d beacon-0.5.2-riscv64.mmc.image.xz
     sudo dd if=beacon-0.5.2-riscv64.mmc.image of=/dev/disk/by-id/<your-card> bs=4M conv=fsync status=progress
     ```
3. Put the card in the board, connect HDMI, a USB keyboard and mouse, and
   power on. On the VisionFive 2 set both boot switches to **L** (QSPI).
4. The first boot unpacks packages and takes a few minutes. After the first
   boot a notification asks you to **restart once**: power off and on (see
   known issues), and the whole card becomes usable.

## Webscape Netfarer (separate download)

Beacon's Firefox-based browser, Webscape Netfarer, is **not** in this image;
WebPositive stays the default browser. Netfarer (and its build that uses
the Wave511 hardware decoder) is a separate download from its own
repository:
[spacemonkeyboom/Webscape-Netfarer](https://github.com/spacemonkeyboom/Webscape-Netfarer).

## Known issues

* **Orange Pi RV: typing a wrong Wi-Fi password crashed the kernel in 0.5.1.**
  0.5.2 has a fix that has not been tried on a board yet. Check the
  password before joining, and tell us if it still happens.
* **Hardware video can stop after hours of use** with "Out of memory": the
  Wave511 driver asks for one large contiguous memory block per video (up
  to about 94 MiB at 1080p), and after a long session that block may not
  exist any more. Restart to recover. The fix (smaller separate blocks) is
  written and will be in the next release.
* Restart from the menu does not reset the Orange Pi RV or the Lite: power
  off and on.
* The first boot unpacks packages and takes a few minutes; `package_daemon`
  may show a crash dialog then (click *Terminate*).
* Hardware video decoding is used only by programs written for it
  (`wave511_h264_test`, the Netfarer hardware-video build). There is no
  Media Kit plug-in in this image (one for MediaPlayer is in testing). H.265 is not wired up yet.
* `wave511_h264_test` and `dc8200_overlay_test` are developer tools in
  `/bin`; the overlay test briefly takes over part of the screen.
* Wi-Fi drops after being idle and does not always reconnect by itself.
* Occasional kernel panic "Failed to acquire spinlock" (stale-TLB fault
  during an interrupt); a fix is in progress.
* The boot loader still restores the HDMI pipeline from U-Boot's state; a
  proper display driver is planned.
* If the card is not grown (for example an image file, or a card less than
  32 MiB bigger than the image), Beacon logs why in
  `/boot/system/var/log/beacon_growfs.log` and keeps the 1.4 GiB volume.

## Licences

Beacon's own code is MIT; Haiku's code keeps its licences. GPL-2.0 parts
include the `dc8200_overlay` driver and the drivers listed in the ReadMe.
Firmware packages in the image are proprietary and redistributed unmodified
with their notices: `wave511_firmware` (Chips&Media; licence in
`/boot/system/data/licenses/Chips&Media Wave511 Firmware`) and
`aic8800_firmware` (AICSemi, VisionFive 2 Lite Wi-Fi).
