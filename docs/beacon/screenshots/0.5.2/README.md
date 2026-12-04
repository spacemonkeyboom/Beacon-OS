<!-- SPDX-License-Identifier: MIT -->
# Screenshots, December 4, 2026

All taken on an Orange Pi RV (StarFive JH7110) over HDMI, with Haiku's `screenshot` tool, on the
`test-v7-splash` test image built from the same code as 0.5.2 (so About still says 0.5.1). The
release image itself was not booted for these.

| File | What it shows |
|---|---|
| `tracker-about-cyberpunk.jpg` | Tracker and About Beacon on cyberpunk wallpaper 7 |
| `desktop-wallpaper-7.jpg`, `desktop-wallpaper-9.jpg` | Two of the new wallpapers |
| `netfarer-youtube-action-retro-1.jpg`, `-3.jpg` | Webscape Netfarer 0.2 playing Action Retro's "NetBSD is Literally Magic" on YouTube, Wave511 hardware H.264, with uBlock Origin |
| `netfarer-retro-haiku-os.jpg` | Netfarer's retro interface v2 on haiku-os.org |
| `netfarer-promo-1..4.jpg` | The Beacon promo video (480p) playing in Netfarer, 6 s apart. This run decoded in **software**: the hardware decoder had run out of contiguous memory after hours of tests (known issue, fix committed after 0.5.2), and Netfarer fell back by itself |
| `promo-contact-sheet.jpg` | Frames from the 37 s promo video (Grok-generated clips, edited with ffmpeg; credits in `data/artwork/beacon/CREDITS.md`) |

A screen recording was not possible on the board, so these stills stand in for video.
