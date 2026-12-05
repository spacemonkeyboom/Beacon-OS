<!-- SPDX-License-Identifier: MIT -->
# beacon_splash_render

Renders Beacon's boot splash window, a window titled "System Starting" in
the user's own window decorator, title font and tab colour, around the
Beacon artwork, and writes it to the cache file the boot loader shows at
boot:

    /boot/system/settings/beacon/splash/panel.bsp

The boot loader cannot render fonts or read app_server settings, so this
tool does that work in the running system and leaves a ready-made picture.
The file format is specified in `docs/beacon/SPLASH.md` (32-byte `BSPL`
header + BGRA32 pixels).

## How it draws the window

It uses app_server's **own decorator code**, compiled into the tool:

* `src/servers/app/decorator/` `Decorator.cpp`, `TabDecorator.cpp`,
  `DefaultDecorator.cpp` and `src/add-ons/decorators/` `FlatDecorator.cpp`,
  `BeDecorator.cpp`, unchanged;
* app_server's drawing stack: `BitmapDrawingEngine` (the engine app_server
  itself uses to draw decorator buttons into bitmaps), Painter/AGG,
  `ServerFont` and the FreeType font manager (`libasdrawing.a`,
  `libpainter.a`, `libagg.a`, `src/servers/app/font/`).

So the frame, tab, gradients and title text come out as app_server draws
them on screen. What app_server normally takes from its Desktop is taken from
the client side of the same settings: `ui_color()` for the colours,
`be_bold_font` / `be_plain_font` for the fonts (the decorator uses the
**bold** font setting for a normal window's title, as on screen),
`get_subpixel_antialiasing()` and friends for text antialiasing, and
`BPrivate::get_decorator()` for the decorator in use.

Small stand-ins (this folder) replace the parts of app_server a still,
offscreen window never reaches:

| File | Replaces | Why it is safe |
|---|---|---|
| `shim/Desktop.h` | `Desktop.h` | the decorators only pass the pointer on |
| `shim/SATDecorator.h` | Stack & Tile's `SATDecorator.h` | SATDecorator only adds a highlight used while S&T drags windows together |
| `DecoratorRender.cpp` | `DesktopSettings` (read side), `DecorAddOn` | read the client-side settings; same allocation sequence as DecorManager |
| `AppServerStubs.cpp` | `Canvas`, `OffscreenCanvas`, `ServerPicture::Play`, `PictureBoundingBoxPlayer`, `ClientMemory` | picture clipping and client shared memory; never used by decorators |

Decorators carried: **Flat** (Beacon's default), **Default** (built in) and
**Be**. Any other decorator (Mac, Win, third party) is drawn with the built-in
one and `panel.bsp.inputs` says so (`decorator-used Default (fallback for
...)`).

The artwork is never drawn by code: `emblem_lighthouse.png` (Grok, splash_v1)
and `beacon_wordmark_transparent.png` (Grok) are installed in
`/boot/system/data/beacon/splash/` and scaled with a box filter into the
window body. Only the window chrome and its title are rendered.

## Layout

* Window body 500 x 250 at scale 1; scale = min(screen W / 1440,
  screen H / 900), clamped to 0.4 ... 1.0 (1920x1080 -> 1.0, 1280x720 ->
  0.8, 800x480 -> 0.53), lowered further until the panel fits the screen and
  1024x768. The current screen mode stands in for the boot frame buffer.
* Fonts are not scaled: the title uses the user's real font size, like any
  window.
* By default the window has no close or zoom button (a status window,
  `B_NOT_CLOSABLE | B_NOT_ZOOMABLE`) and no resize corner; `--buttons` draws
  them.
* Under the window, after a gap of 40 x scale px (at least 12), a
  transparent row of 504 x 96 is left for the loader's built-in stage icons
  (`iconsX`, `iconsY` in the header; `iconSpacing` 0 = the loader's
  default). The icons' artwork has the splash desktop colour as its
  background, so the row sits on the desktop, below the window.
* Pixels outside the window (and the icon row) have alpha 0; the window's
  antialiased edges are blended against the splash desktop colour
  `#4C6583`.

## When it runs

`data/launch/user` starts `beacon_splash_render --watch` after Deskbar on
every login. The watcher checks at once, again on `B_COLORS_UPDATED` (3 s
after the last colour change) and once a minute (fonts, decorator, screen
mode). Each check runs the tool once as a child process: it hashes every
input (renderer version, title, decorator, fonts, 64 UI colours,
antialiasing, screen size, artwork size and date) and does nothing when the
hash matches the first line of `panel.bsp.inputs`. Only a change renders a
new panel (it then loads the font manager, a second or two on the board).

Writes are atomic: `panel.bsp.tmp`, `fsync`, `rename`, `fsync` of the folder.

## Usage

    beacon_splash_render [-f] [-w] [-b] [-v] [-o file] [-p preview.png]
                         [-a artdir] [-t title] [-d decorator] [-s WxH]

    -f  render even if the cache is current    -w  watch (launch job)
    -b  close/zoom buttons                     -v  verbose
    -o  output instead of the system path      -p  PNG preview (forces)
    -a  artwork folder                         -t  title
    -d  Default | FlatDecorator | BeDecorator  -s  boot screen size

Board test without rebooting:

    beacon_splash_render -v -p /boot/home/Desktop/splash.png -o /tmp/panel.bsp

## Licence

MIT (Beacon). The decorator and drawing sources it compiles are Haiku's
(MIT).
