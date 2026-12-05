<!-- SPDX-License-Identifier: MIT -->
# Boot splash: the "System Starting" window (Beacon 0.6)

The boot splash looks like a real Beacon window: a window titled
**System Starting**, in the user's own UI font and window tab colour
(Appearance preferences / decorator), sitting on the desktop colour, with the
seven puzzle-piece stage icons that light up as the kernel boots.

The boot loader cannot read app_server settings or draw text, so the work is
split:

1. **Userland** (separate tool, written elsewhere): renders the panel with the
   real decorator and fonts and writes a **panel cache**,
   `/boot/system/settings/beacon/splash/panel.bsp`.
2. **Boot loader**: if the cache is there and valid, draws it in place of the
   built-in panel, puts the stage icons where the cache says, and tells the
   kernel where they are.
3. **Kernel**: lights the stage icons at those positions.

With no cache (first boot, a deleted file, or a bad one) the **built-in
panel** is drawn. It already says "System Starting" in Beacon's default look
(see "Built-in fallback" below).

## Panel cache format (contract version 1)

Little-endian, 32-byte header, then the pixels:

| Offset | Type | Field | Rule |
|---|---|---|---|
| 0 | char[4] | magic | `"BSPL"` |
| 4 | uint32 | version | `1` |
| 8 | uint32 | width | 1..1024 |
| 12 | uint32 | height | 1..768 |
| 16 | uint32 | stride | bytes per row, must equal width*4 |
| 20 | int32 | iconsX | top-left of the stage-icon row, relative to the panel |
| 24 | int32 | iconsY | (may be outside the panel, e.g. below it) |
| 28 | uint32 | iconSpacing | pixels between icon left edges; 0 = built in (72) |
| 32 | | pixels | height*stride bytes, B,G,R,A per pixel, straight alpha |

Alpha 255 = opaque, 0 = transparent (the desktop shows through); in-between
values are blended with the desktop colour. Premultiplied alpha is not needed.

The loader refuses the file (and draws the built-in panel) when:
the magic or version is wrong; width/height are 0 or too big; stride is not
width*4; the file size is not exactly 32 + height*stride; |iconsX|, |iconsY|
or iconSpacing is above 4096; the panel is larger than the screen; or the
whole icon row (seven 72x96 columns) would not be on the screen. All checks
are in `headers/private/kernel/boot/beacon_splash_panel.h`
(`beacon_splash_panel_check()`), shared by the loader and the host test.

### Placement

* The panel is centred exactly like the built-in panel:
  `x = (screenWidth - width) / 2`,
  `y = (screenHeight - min(height + 96, screenHeight)) / 2`
  (the built-in arithmetic in `compute_splash_logo_placement()` keeps room
  for one icon band, so the window sits 48 px above the true centre).
* Stage icon `n` (0..6) is drawn at
  `(panelX + iconsX + n * spacing, panelY + iconsY)`; with spacing 0 the
  columns sit side by side (`n * 72`). The pieces interlock, so a spacing
  other than 72 leaves gaps or overlaps between them.
* The desktop around the panel stays the splash colour `#4C6583`.

### Icons on top of the panel

The built-in icons are opaque pictures on the desktop colour. When the row
lies on the panel, the loader moves every pixel that is close to the desktop
colour (the background, the faint "unlit" ghost and the soft shadows; full
move within 24 levels, fading out at 64) onto the panel pixel under it
(`beacon_splash_merge_icons()`), once, in the icon buffer handed to the kernel.
So the kernel's plain column copies blend into the window. Icon art itself
is unchanged and still built in.

## How it reaches the kernel

* `kernel_args` has a new last field, `boot_splash_panel`, a pointer to a
  `boot_splash_panel_info` (version, panel rectangle, icon row position,
  spacing; screen coordinates), allocated with `kernel_args_malloc()` and
  address-fixed like `boot_splash` (`fix_address()` in the efi, riscv and
  bios_ia32 platforms).
* The panel pixels are **not** passed to the kernel (up to 2.25 MB; Haiku
  moved the logo out of kernel_args space on purpose). The kernel never
  redraws the panel; it only lights icons, and it has the geometry should
  that ever be needed.
* ABI: the loader now has three sizes: `kernel_args_size_v1` (no ucode, no
  panel), `kernel_args_size_v1_ucode` (Haiku's full v1 layout) and
  `sizeof(kernel_args)`. It sends the full size **only when a cached panel
  was drawn**, so a new loader still boots older kernels in every other case.
  A new kernel accepts all three and clears fields it was not sent.
* `boot_splash_init(icons, panel)` checks the icon row against the kernel's
  frame buffer again and otherwise falls back to the built-in placement.

## Where it is drawn

* riscv64 (EFI on U-Boot, the boards): `platform_switch_to_logo()` runs after
  the boot volume is registered as `/boot`; with the deferred splash
  (`video_set_splash_deferred()`), `beacon_prepare_deferred_splash()` reads
  the cache, and `video_draw_deferred_splash()` draws it after
  ExitBootServices when the display is back (`arch_start.cpp`).
* Other platforms: `video_display_splash()` reads and draws it directly.
* Depths: 32, 24, 16 and 15 bit use the cache; 4/8-bit (palette) frame
  buffers always use the built-in palette images.
* With "show debug output" from the boot menu, no splash and no cache are
  used.

## Built-in fallback

`data/artwork/beacon/splash_v1/src/make_splash.py` replaces the golden
"Beacon" tab of the Grok panel with a real window tab: `flat_tab.py` follows
the default decorator (FlatDecorator, focused, B_TITLED_WINDOW_LOOK, not
closable/zoomable: TabDecorator layout, FlatDecorator gradient/bevel, tint
arithmetic) in the default tab colour 160,192,255 with the title
"System Starting" in Noto Sans Bold 12 (app_server's default bold font, taken
from the noto package the image ships, SIL OFL 1.1). This is UI text, drawn by
code; the lighthouse, the wordmark, the panel and the stage icons stay the
Grok art (`data/artwork/beacon/CREDITS.md`). The generated header is copied to
`headers/private/kernel/boot/images-beacon-splash.h`.

## Cost and memory

* No file: one failed path lookup in the loader, nothing else.
* With a file: one read of up to 3 MB (1024x768x4) from the boot volume
  through the loader's BFS, converted to 24 bit 32 rows (<= 128 KB) at a time.
  A 534x400 panel is about 0.85 MB. Loader heap: width*height*3 for the panel
  (big allocations get their own region, as the built-in logo does), kept
  until the splash is drawn. kernel_args: 32 bytes more.
* The built-in logo is still uncompressed too (fallback); about 0.6 MB more of
  loader heap while the splash waits on riscv64.

## Testing

Host test (no board):

```sh
src/tests/system/boot/beacon_splash/build_and_run.sh      # self test
python3 -I src/tests/system/boot/beacon_splash/make_test_panel.py --demo -o /tmp/panel.bsp
/tmp/beacon_splash_test/bsp_host_test /tmp/panel.bsp 1920 1080 32 4 /tmp/shot.ppm
```

`--demo` makes the built-in window with a yellow tab and the icon row inside
it; `--png file.png [--icons-x X --icons-y Y --spacing S]` turns any PNG up to
1024x768 into a cache (default icon row: centred, 20 px below the panel).

On a board (image with this loader + kernel): copy a test cache to
`/boot/system/settings/beacon/splash/panel.bsp` and reboot normally. Expect
the test window centred and the icons lighting inside it; the serial log
shows `splash: cached panel WxH at X,Y, icons at X,Y`. Then replace it with
a truncated copy (`head -c 100 ~/panel.bsp > /boot/system/settings/beacon/splash/panel.bsp`)
and reboot: the built-in "System Starting" window comes back and the log
says `splash: ... not used (0x...), built-in panel`. Delete the file to go
back to the built-in window for good.

## Userland renderer

`beacon_splash_render` (`src/bin/beacon_splash_render/`, MIT) makes the
splash panel look like a real Beacon window: a window titled
**"System Starting"** drawn by the user's current decorator, in the user's
tab colour and title font, around the Grok splash artwork. The loader cannot
render fonts or read app_server settings, so the tool renders the panel in
the running system and leaves it in a cache file the loader reads at the next
boot.

### Contract with the loader

* Path: `/boot/system/settings/beacon/splash/panel.bsp`, written atomically
  (`panel.bsp.tmp`, fsync, rename, fsync of the folder). Next to it,
  `panel.bsp.inputs` (text; first line `hash <16 hex>`, then what was used).
* Format, little-endian: a 32-byte header

  | offset | field | value |
  |---|---|---|
  | 0 | `char magic[4]` | `BSPL` |
  | 4 | `uint32 version` | 1 |
  | 8 | `uint32 width` | panel width (max 1024) |
  | 12 | `uint32 height` | panel height (max 768) |
  | 16 | `uint32 stride` | width * 4 |
  | 20 | `int32 iconsX` | left of the stage-icon row, relative to the panel |
  | 24 | `int32 iconsY` | top of the stage-icon row, relative to the panel |
  | 28 | `uint32 iconSpacing` | 0 = the loader's built-in spacing |

  then `height * stride` bytes of BGRA32 (B, G, R, A). A = 255 inside the
  window, 0 everywhere else, including the icon row.
* What the renderer puts in the panel: the window (centred at the top) and,
  below it after a gap of 40 x scale px, a transparent 504 x 96 row for the
  loader's built-in stage icons (`images-beacon-splash.h`: 7 pieces of 72 px;
  their artwork has the desktop colour as background, so the row belongs on
  the desktop, under the window). Antialiased window edges are blended
  against the splash desktop colour `#4C6583`
  (`BEACON_SPLASH_BACKGROUND_RGB`), so the loader should fill that colour
  behind the panel.

### Why the real decorator, and how

Options considered:

1. A real `BWindow` read back with `BScreen::GetBitmap()`: only works for a
   window that is visible on screen (app_server keeps no off-screen copy of
   a window), so it would flash a window at every refresh. Rejected.
2. Re-implementing the decorator's drawing with `BView` calls: an imitation
   that drifts as soon as a decorator or the font engine changes, and wrong
   for Be/Default. Rejected.
3. **Chosen:** compile app_server's own decorator sources (`Decorator`,
   `TabDecorator`, `DefaultDecorator`, the `FlatDecorator` and `BeDecorator`
   add-ons, unchanged) into the tool, with app_server's real drawing stack
   (`BitmapDrawingEngine` — the engine app_server uses for decorator button
   bitmaps — Painter/AGG, `ServerFont`, FreeType font manager). Colours,
   fonts and antialiasing settings come from the client side of the same
   settings (`ui_color()`, `be_bold_font`, `get_subpixel_antialiasing()`,
   `BPrivate::get_decorator()`); a few app_server classes the decorators
   only pass through are replaced by small stand-ins (see the tool's
   README). The window is drawn exactly as `Window::_DrawBorder()` draws it,
   focused, `B_TITLED_WINDOW_LOOK`.

The title uses the **bold** font setting, because that is what app_server's
decorators use for a titled window's tab (`TabDecorator::_UpdateFont()`; the
plain font is only used for floating-window tabs). The font size is the
user's; the artwork and window body scale with the screen.

Decorators carried: Flat (Beacon's default), Default, Be. Others fall back
to Default (recorded in `panel.bsp.inputs`).

### When it runs

`data/launch/user` job `beacon-splash-render` starts
`beacon_splash_render --watch` after Deskbar on every login. The watcher
checks at once, 3 s after Appearance changes colours (`B_COLORS_UPDATED`),
and once a minute (fonts, decorator, screen mode). A check hashes all inputs
and exits at once when nothing changed; only a change renders a new panel.
A change made in a session shows at the next boot.

The current screen mode stands in for the boot frame buffer size; the panel
is clamped to the screen and to 1024 x 768.

### Testing without a reboot

    beacon_splash_render -v -o /tmp/panel.bsp -p /boot/home/Desktop/splash.png

writes a test panel and a PNG preview (the panel over the splash colour).
`-s 1280x720` previews another screen size, `-d BeDecorator` another
decorator.
