#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Beacon Christmas wallpapers v1: Grok PNG (1280x720, 16:9) -> 1792x1008
# 24-bit BMP (same format as beacon-wallpaper-*.bmp: BITMAPINFOHEADER,
# bottom-up, 2835/3780 px/m resolution field only, no other metadata),
# 960x540 PNG previews and a contact sheet.
# Run: python3 -I src/make_wallpapers.py   (from christmas_v1/ or anywhere)
import os
from PIL import Image, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RAW = os.path.join(HERE, "grok_raw")
# final number -> raw source (relative to grok_raw/)
SOURCES = {
    1: "fix_v1/xmas1_fix.png",
    2: "set_v1/xmas2.png",
    3: "fix_v1/xmas3_fix.png",
    4: "set_v1/xmas4.png",
    5: "set_v1/xmas5.png",
}
W, H = 1792, 1008

# Close-up Grok edits pasted back into the 1280x720 base (fix2_v1).
# (base, crop file, crop box in the base, paste box in the base, feather px)
# crop box = where the crop came from; paste box = the inner area that
# replaces the base (covers the removed figures), feathered at its edges.
PATCHES = {
    1: ("fix2_v1/crop_canal_fix.png", (140, 330, 360, 454),
        (166, 340, 252, 432), 5),
    3: ("fix2_v1/crop_door_fix.png", (160, 440, 300, 519),
        (206, 446, 250, 519), 3),
}


def apply_patch(base, n):
    rel, box, paste, feather = PATCHES[n]
    fix = Image.open(os.path.join(RAW, rel)).convert("RGB")
    fix = fix.resize((box[2] - box[0], box[3] - box[1]), Image.LANCZOS)
    layer = base.copy()
    layer.paste(fix, box[:2])
    mask = Image.new("L", base.size, 0)
    ImageDraw.Draw(mask).rectangle(
        (paste[0] + feather, paste[1] + feather,
         paste[2] - feather, paste[3] - feather), fill=255)
    mask = mask.filter(ImageFilter.GaussianBlur(feather))
    return Image.composite(layer, base, mask)


def to_16x9(im):
    """Centre-crop to exactly 16:9 (no-op for 1280x720), then scale."""
    w, h = im.size
    if w * 9 > h * 16:
        nw = h * 16 // 9
        im = im.crop(((w - nw) // 2, 0, (w - nw) // 2 + nw, h))
    elif w * 9 < h * 16:
        nh = w * 9 // 16
        im = im.crop((0, (h - nh) // 2, w, (h - nh) // 2 + nh))
    return im.resize((W, H), Image.LANCZOS)


def main():
    finals = []
    for n, rel in sorted(SOURCES.items()):
        src = Image.open(os.path.join(RAW, rel)).convert("RGB")
        if n in PATCHES:
            src = apply_patch(src, n)
            src.save(os.path.join(HERE, "previews",
                "xmas-%02d_composite_1280.png" % n), optimize=True)
        im = to_16x9(src)
        # Fresh image object: drops every source chunk / EXIF / C2PA.
        clean = Image.new("RGB", im.size)
        clean.paste(im)
        out = os.path.join(HERE, "final", "beacon-wallpaper-xmas-%02d.bmp" % n)
        clean.save(out, "BMP", dpi=(96, 96))
        prev = clean.resize((960, 540), Image.LANCZOS)
        prev.save(os.path.join(HERE, "previews", "xmas-%02d_960.png" % n),
            optimize=True)
        finals.append((n, clean))
        print(out, clean.size)

    # contact sheet: 3 + 2 tiles of 576x324 on dark slate, numbered
    tw, th, pad = 576, 324, 16
    sheet = Image.new("RGB", (3 * tw + 4 * pad, 2 * th + 3 * pad + 40),
        (34, 40, 52))
    d = ImageDraw.Draw(sheet)
    for i, (n, im) in enumerate(finals):
        row, col = divmod(i, 3)
        x = pad + col * (tw + pad) + (0 if row == 0 else (tw + pad) // 2)
        y = pad + row * (th + pad + 20)
        sheet.paste(im.resize((tw, th), Image.LANCZOS), (x, y))
        d.text((x + 4, y + th + 4), "beacon-wallpaper-xmas-%02d.bmp" % n,
            fill=(230, 230, 230))
    sheet.save(os.path.join(HERE, "previews", "contact-sheet.png"),
        optimize=True)


if __name__ == "__main__":
    main()
