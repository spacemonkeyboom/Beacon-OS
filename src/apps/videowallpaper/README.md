<!-- SPDX-License-Identifier: MIT -->
# VideoWallpaper (Beacon)

Plays a video under the desktop on boards with Beacon's DC8200 overlay
driver (`/dev/misc/dc8200_overlay`, StarFive JH7110: Orange Pi RV,
VisionFive 2, VisionFive 2 Lite).

```
VideoWallpaper /path/to/clip.mp4   # play it (and remember it)
VideoWallpaper --stop              # stop, desktop comes back
```

Settings: `~/config/settings/Beacon/video_wallpaper` (`enabled true`,
`file "<path>"`). The user launch file starts `VideoWallpaper --login` at
log-in; it exits at once unless enabled.

## How it works

1. `BMediaFile`/`BMediaTrack` decode the clip (FFmpeg add-on; H.264 goes
   to the Wave511 hardware decoder). The app asks for `B_YCbCr422`; the
   FFmpeg add-on answers `B_RGB32`, which is then used as it is.
2. The overlay driver hands out three buffers (YUY2 for `B_YCbCr422`, XRGB
   for `B_RGB32`, so no colour conversion happens in the app) in uncached
   memory. Each
   frame is written there (sequential stores, ~740 MiB/s on the JH7110;
   when the decoder's row stride equals the buffer's, the decoder writes
   straight into it), then `FLIP` shows it from the next vsync.
3. The overlay is shown full screen in colour-key mode under the desktop:
   desktop pixels equal to RGB(16,0,16) are transparent. The Desktop's
   picture is taken off and every workspace's colour is set to the key,
   so Tracker's icons and all windows draw over the video normally and
   nothing redraws per frame. The old background and colours are saved in
   `video_wallpaper.desktop` and put back on exit (or by the next start
   after a crash).

## Staying out of the way

* Decode thread at `B_LOW_PRIORITY`, paced by the stream's time stamps.
* Paused (last frame stays up, zero cost) while one window covers 85 % of
  the screen or a full-screen window is up, while the screen saver runs,
  and while the SoC is at 68 C or more (back below 63 C), read from
  `/dev/power/jh7110_thermal/0`. Checked twice a second.
* Loops at the end of the clip.

## Limits / next

* Needs the overlay driver; without it the app says so and exits.
* One CPU copy per frame when the decoder's stride differs from the
  overlay buffer's. Zero-copy (Wave511 frame buffers handed to the overlay)
  needs the decoder driver to export its buffers as areas.
* Not yet in the Backgrounds preferences (pick a video there).
* No battery input on the JH7110 boards; add a check where one exists.
