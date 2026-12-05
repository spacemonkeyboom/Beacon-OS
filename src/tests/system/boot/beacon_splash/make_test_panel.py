#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright 2026, Beacon project. Distributed under the terms of the MIT License.
"""Writes a panel.bsp (boot splash panel cache, docs/beacon/SPLASH.md) so the
boot path can be tested before the userland tool exists.

  make_test_panel.py --png panel.png [--icons-x X --icons-y Y] [--spacing S] -o panel.bsp
      any RGBA/RGB PNG up to 1024x768; default icon row: centred, 20 px below
  make_test_panel.py --demo [--tab-color R,G,B] [--title TEXT] -o panel.bsp
      the built-in panel with a differently coloured tab and title, made
      taller so the icon row sits inside the window (tests the blending)

Format: 32-byte little-endian header "BSPL", version 1, width, height,
stride (= width*4), iconsX, iconsY (int32, relative to the panel),
iconSpacing (0 = built in), then BGRA rows.
Needs Pillow + numpy. Run with python3 -I.
"""
import argparse, os, struct, sys
import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
TREE = os.environ.get('BEACON_TREE') or os.path.abspath(
    os.path.join(HERE, '..', '..', '..', '..', '..'))
SPLASH = os.path.join(TREE, 'data', 'artwork', 'beacon', 'splash_v1')
ICONS_W, ICON_BAND, BG = 504, 96, (0x4C, 0x65, 0x83)


def write_bsp(path, rgba, icons_x, icons_y, spacing):
    h, w = rgba.shape[:2]
    if not (1 <= w <= 1024 and 1 <= h <= 768):
        sys.exit('panel must be 1..1024 x 1..768, is %dx%d' % (w, h))
    bgra = rgba[..., [2, 1, 0, 3]].astype(np.uint8)
    with open(path, 'wb') as f:
        f.write(b'BSPL' + struct.pack('<IIIIiiI', 1, w, h, w * 4,
                                      icons_x, icons_y, spacing))
        f.write(bgra.tobytes())
    print('%s: %dx%d, icons at %d,%d, spacing %d, %d bytes'
          % (path, w, h, icons_x, icons_y, spacing, 32 + w * h * 4))


def demo(tab_color, title, font_path):
    sys.path.insert(0, os.path.join(SPLASH, 'src'))
    import flat_tab
    from PIL import ImageFont
    logo = np.asarray(Image.open(os.path.join(SPLASH, 'final', 'splash_logo.png'))
                      .convert('RGB')).astype(int)
    h, w = logo.shape[:2]
    diff = np.abs(logo - np.array(BG)).max(axis=2)
    ptop = int(np.nonzero(diff[:, w * 3 // 4] > 24)[0][0])
    pleft = int(np.nonzero(diff[h // 2, :] > 24)[0][0])
    logo[:ptop] = BG                                  # drop the built-in tab
    # make the window taller: repeat a plain interior row below the line
    bottom = int(np.nonzero(diff[:, w // 2] > 24)[0][-1])
    split = bottom - 30
    extra = ICON_BAND + 24
    logo = np.concatenate([logo[:split], np.repeat(logo[split:split + 1], extra, 0),
                           logo[split:]], axis=0)
    img = Image.fromarray(logo.astype(np.uint8), 'RGB')
    font = ImageFont.truetype(font_path, 12)
    img, box = flat_tab.draw_flat_tab(img, pleft, ptop, font, title,
                                      tab_color=tab_color)
    a = np.asarray(img).astype(int)
    alpha = np.where((a == np.array(BG)).all(axis=2), 0, 255)
    rgba = np.dstack([a, alpha])
    icons_x = (w - ICONS_W) // 2
    icons_y = split + 12
    return rgba, icons_x, icons_y


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    g = p.add_mutually_exclusive_group(required=True)
    g.add_argument('--png')
    g.add_argument('--demo', action='store_true')
    p.add_argument('-o', '--output', required=True)
    p.add_argument('--icons-x', type=int)
    p.add_argument('--icons-y', type=int)
    p.add_argument('--spacing', type=int, default=0)
    p.add_argument('--tab-color', default='255,203,0',
                   help='demo tab colour (default: Haiku yellow)')
    p.add_argument('--title', default='System Starting')
    p.add_argument('--font', default=os.environ.get('BEACON_SPLASH_FONT',
                   '/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf'),
                   help='bold UI font for --demo (NotoSans-Bold.ttf)')
    a = p.parse_args()
    if a.png:
        rgba = np.asarray(Image.open(a.png).convert('RGBA'))
        h, w = rgba.shape[:2]
        ix = a.icons_x if a.icons_x is not None else (w - ICONS_W) // 2
        iy = a.icons_y if a.icons_y is not None else h + 20
    else:
        color = tuple(int(c) for c in a.tab_color.split(','))
        rgba, ix, iy = demo(color, a.title, a.font)
        if a.icons_x is not None:
            ix = a.icons_x
        if a.icons_y is not None:
            iy = a.icons_y
    write_bsp(a.output, rgba, ix, iy, a.spacing)


if __name__ == '__main__':
    main()
