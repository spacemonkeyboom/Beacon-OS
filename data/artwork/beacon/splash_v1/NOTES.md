# Beacon boot splash v1 (2026-12-04)

A boot splash in the spirit of the late-1990s desktops (classic Macintosh
startup + BeOS look), made entirely from Beacon's own art.

## Design

* **Desktop:** flat calm slate blue `#4C6583` fills the whole screen.
* **Startup panel** (centre): light grey bevelled panel with a soft drop
  shadow, a warm golden-yellow title tab reading "Beacon" (BeOS-style tab),
  an isometric lighthouse emblem (the "beacon") and the existing Beacon
  wordmark (`../beacon_wordmark_transparent.png`, blue "Be" + red "acon").
  A faint engraved line near the bottom of the panel.
* **Stage strip** (bottom centre): seven interlocking jigsaw-puzzle-piece
  tiles, one per kernel boot stage, grey plastic with a yellow top stripe and
  an isometric emblem each. Before a stage completes its piece is a faint
  colourless ghost; when it completes the piece appears in full colour. Each
  piece's knob tabs into the socket of the next one.

| # | Kernel stage (boot_splash.h)      | Emblem            |
|---|-----------------------------------|-------------------|
| 1 | BOOT_SPLASH_STAGE_1_INIT_MODULES  | plug-in module    |
| 2 | BOOT_SPLASH_STAGE_2_BOOTSTRAP_FS  | file folder       |
| 3 | BOOT_SPLASH_STAGE_3_INIT_DEVICES  | circuit board     |
| 4 | BOOT_SPLASH_STAGE_4_MOUNT_BOOT_FS | hard disk         |
| 5 | BOOT_SPLASH_STAGE_5_INIT_CPU_MODULES | processor      |
| 6 | BOOT_SPLASH_STAGE_6_INIT_VM_MODULES | memory module   |
| 7 | BOOT_SPLASH_STAGE_7_RUN_BOOT_SCRIPT | lighthouse (Beacon) |

Strictly original: no Apple or Be logos, no Mac face icons, no Apple wording,
no Apple/Be icons. Prompts asked for no logos or brand marks.

## Files

* `grok_raw/strip_v1/` — Grok sheet with the seven pieces + prompt.
* `grok_raw/panel_v1/` — Grok sheet with the panel and the lighthouse + prompt.
* `src/make_splash.py` — crop / scale / cut-out / cleanup / assembly, header
  writer and previews. Run: `python3 -I src/make_splash.py`.
* `final/splash_logo.png` (534x359) — the panel (Haiku's "logo" image).
* `final/splash_icons.png` (504x192) — upper 96 rows lit, lower 96 rows
  unlit, 7 columns of 72 px (Haiku's icon format).
* `final/emblem_lighthouse.png` — the cut-out emblem (RGBA), reusable.
* `final/images-beacon-splash.h` — generated header, copied to
  `headers/private/kernel/boot/images-beacon-splash.h`.
* `previews/` — 1920x1080 at stages 0, 2, 4, 7; 1280x720 at stage 3;
  `strip_all_stages_2x.png` shows all eight strip states.

## How it fits the pipeline

* The loader draws the logo and the unlit (lower) icon band; the kernel's
  `boot_splash_set_stage()` copies column `stage` (width W*stage/7 ..
  W*(stage+1)/7) of the lit (upper) band. The pieces were re-spaced so their
  straight seams land exactly on those column edges.
* Because the cut is a straight column, a piece's knob (which sits in the
  next column) appears together with the next piece; until then it shows as
  part of the ghost. This keeps every column honest (nothing of a future stage
  lights early).
* Placement: panel X=50/Y=50, strip X=50/Y=94 (about 38 px above the bottom
  edge at 1080p, 16 px at 720p).
* Sizes: raw 24-bit logo 575 KB, icons 290 KB (both above the loader heap's
  128 KB large-allocation threshold, so they get their own regions); zlib
  data in the loader ~200 KB (24-bit) + ~57 KB (8-bit). `haiku_loader.efi`
  grew from ~497 KB to ~718 KB.
* The 8-bit palette is median-cut over both images with the desktop colour
  forced exact (index in `BEACON_SPLASH_BACKGROUND_INDEX`).

## Code changes (integration)

1. `headers/private/kernel/boot/images.h` — the non-official branch now
   includes `<boot/images-beacon-splash.h>` instead of
   `<boot/images-beacon.h>` (lines 18-21). To go back, include
   `images-beacon.h` again; that file and the original Haiku splash files in
   `data/artwork/boot_splash/` are untouched.
2. `headers/private/kernel/boot/images-beacon-splash.h` — new, generated.
3. `src/system/boot/platform/generic/video_splash.cpp` —
   * new `kBeaconSplashBackground` + `beacon_fill_splash_background()`
     (lines 109-155, just before the deferred-splash block) (uses `BEACON_SPLASH_BACKGROUND_RGB` / `_INDEX` from
     the header; 0 = black when a header has no colour, so old headers behave
     as before);
   * `video_draw_deferred_splash()` (riscv64 path): the clear loop writes
     `kBeaconSplashBackground` instead of `0` (line 218);
   * `video_display_splash()` (other platforms): calls
     `beacon_fill_splash_background()` after the black clear (line 260; 32/24/8 bpp;
     15/16 bpp stay black).

## Licence

Beacon's own work, MIT. Artwork generated with Grok (xAI) image generation
from the prompts stored next to each sheet, then processed by Claude; logged in
`../CREDITS.md` and `~/beacon/netfarer/art/credit_log.txt`.

## Window tab and the user panel cache (2026-12-04, Beacon 0.6)

* The Grok "Beacon" tab is gone. `src/make_splash.py` (`replace_tab()`)
  clears it, rebuilds the panel's top-left bevel from the plain border, and
  draws a real Beacon window tab with `src/flat_tab.py`: FlatDecorator
  layout and colours, default tab colour 160,192,255, title "System
  Starting" in Noto Sans Bold 12 (the noto package in
  `generated.*/download`, or `$BEACON_SPLASH_FONT`). `BEACON_SPLASH_TAB_FONT_SIZE`
  changes the size (default 12, as app_server).
* At boot, a user's own panel (their decorator, tab colour and font) from
  `/boot/system/settings/beacon/splash/panel.bsp` replaces this panel; this
  one is the fallback. Design, file format and tests: `docs/beacon/SPLASH.md`.
