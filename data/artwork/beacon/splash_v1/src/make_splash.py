#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright 2026, Beacon project. Distributed under the terms of the MIT License.
#
# Beacon boot splash v1: turns the two Grok sheets in ../grok_raw into the
# assets of the boot splash pipeline. This script only crops, scales, cuts
# out, recolours the flat background, ghosts the unlit icon row and
# assembles; all artwork comes from Grok (and the existing Grok wordmark).
#
# Outputs (in ../final):
#   splash_logo.png   the startup panel (Haiku "logo" image), with a real
#                     Beacon window tab "System Starting" (flat_tab.py)
#   splash_icons.png  icon strip, upper half lit, lower half unlit (Haiku format)
#   images-beacon-splash.h  header in the generate_boot_screen format,
#                     plus BEACON_SPLASH_BACKGROUND_* for the desktop fill
# and previews in ../previews.
#
# Run: python3 -I make_splash.py   (needs Pillow, numpy, scipy; the tab font
# comes from the noto package in generated.*/download, or $BEACON_SPLASH_FONT)
import os, sys, zlib
import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
V1 = os.path.dirname(HERE)
BEACON = os.path.dirname(V1)
FINAL = os.path.join(V1, 'final')
PREV = os.path.join(V1, 'previews')

BG = (0x4C, 0x65, 0x83)          # calm slate-blue desktop (Grok's own background)
STAGES = 7                       # BOOT_SPLASH_STAGE_MAX
PITCH = 72                       # pixels per stage column
ICON_HALF = 96                   # rows of one icon band
GHOST = 0.13                     # how much of the unlit icon shows through
PLACE = dict(kSplashLogoPlacementX=50, kSplashLogoPlacementY=50,
             kSplashIconsPlacementX=50, kSplashIconsPlacementY=94)


def flatten_bg(img, tol=14):
    """Snap the slightly noisy Grok background to the exact desktop colour."""
    a = np.asarray(img.convert('RGB')).astype(int)
    d = np.abs(a - np.array(BG_SRC)).max(axis=2)
    a[d <= tol] = BG
    return Image.fromarray(a.astype(np.uint8), 'RGB')


def shift_to_bg(img, src_bg):
    """Move the whole sheet so its background matches BG exactly (shadows follow)."""
    a = np.asarray(img.convert('RGB')).astype(int)
    a = a + (np.array(BG) - np.array(src_bg))
    return Image.fromarray(np.clip(a, 0, 255).astype(np.uint8), 'RGB')


def bg_of(img, box):
    a = np.asarray(img.convert('RGB').crop(box)).reshape(-1, 3)
    return tuple(int(round(v)) for v in np.median(a, axis=0))


# ---------------------------------------------------------------- icon strip
strip_src = Image.open(os.path.join(V1, 'grok_raw/strip_v1/strip.png')).convert('RGB')
src_bg = bg_of(strip_src, (0, 0, 1280, 200))
strip_src = shift_to_bg(strip_src, src_bg)
BG_SRC = BG

# straight piece edges measured on the sheet (left edge, six seams, right edge)
src_knots = [39.0, 208.0, 377.5, 547.5, 718.0, 889.5, 1062.5, 1230.5]
dst_knots = [2] + [PITCH * i for i in range(1, STAGES)] + [PITCH * STAGES - 2]
scale = PITCH / ((src_knots[-1] - src_knots[0]) / STAGES)
y0 = 246.0
y1 = y0 + ICON_HALF / scale

IW = PITCH * STAGES
lit = Image.new('RGB', (IW, ICON_HALF), BG)
for i in range(STAGES):
    w = dst_knots[i + 1] - dst_knots[i]
    seg = strip_src.resize((w, ICON_HALF), Image.LANCZOS,
                           box=(src_knots[i], y0, src_knots[i + 1], y1))
    lit.paste(seg, (dst_knots[i], 0))
lit = flatten_bg(lit)

# unlit: a faint, colourless ghost of the strip on the desktop colour
la = np.asarray(lit).astype(float)
lum = (la * [0.299, 0.587, 0.114]).sum(axis=2, keepdims=True)
bga = np.array(BG, float)
bglum = (bga * [0.299, 0.587, 0.114]).sum()
ghost = bga + GHOST * (lum - bglum) * 0.9
unlit = Image.fromarray(np.clip(ghost, 0, 255).astype(np.uint8), 'RGB')
unlit = flatten_bg(unlit, tol=2)

icons = Image.new('RGB', (IW, ICON_HALF * 2), BG)
icons.paste(lit, (0, 0))
icons.paste(unlit, (0, ICON_HALF))

# ---------------------------------------------------------------- panel
panel_src = Image.open(os.path.join(V1, 'grok_raw/panel_v1/panel.png')).convert('RGB')
src_bg = bg_of(panel_src, (0, 0, 1280, 120))
panel_src = shift_to_bg(panel_src, src_bg)

# bounds of the panel (left half), from the non-background mask
pa = np.asarray(panel_src).astype(int)
mask = np.abs(pa - np.array(BG)).max(axis=2) > 24
lm = mask[:, :700]
ys, xs = np.nonzero(lm)
px0, py0, px1, py1 = xs.min(), ys.min(), xs.max() + 1, ys.max() + 1
M = 10
logo = panel_src.crop((px0 - M, py0 - M, px1 + M, py1 + M))
logo = flatten_bg(logo)
LW, LH = logo.size

# interior of the panel (below the tab), in logo coordinates
la = np.asarray(logo).astype(int)
grey = (np.abs(la - la[LH // 2, LW // 2]).max(axis=2) < 10)
rows = np.nonzero(grey[:, LW // 2])[0]
cols = np.nonzero(grey[LH // 2, :])[0]
iy0, iy1 = rows.min(), rows.max()
ix0, ix1 = cols.min(), cols.max()
# the faint engraved line near the bottom: darkest row in the lower interior
colmid = la[:, LW // 2].sum(axis=1)
lower = range(iy0 + (iy1 - iy0) * 2 // 3, iy1)
line_y = min(lower, key=lambda y: colmid[y])

# lighthouse emblem: cut out of the right half by un-mixing the background
ra = pa[:, 700:]
rmask = np.abs(ra - np.array(BG)).max(axis=2) > 24
ys, xs = np.nonzero(rmask)
G = 24   # room for the lamp glow and the rock shadow
ex0, ey0, ex1, ey1 = xs.min() + 700 - G, ys.min() - G, xs.max() + 700 + G, ys.max() + G
em = pa[ey0:ey1, ex0:ex1].astype(float)
dist = np.abs(em - np.array(BG)).max(axis=2)
alpha = np.clip((dist - 12) / 40.0, 0, 1)
# keep only the lighthouse itself (with its glow and shadow): drop stray specks
from scipy import ndimage
lab, n = ndimage.label(ndimage.binary_dilation(alpha > 0.03, iterations=3))
if n > 1:
    keep = 1 + int(np.argmax(ndimage.sum(alpha, lab, range(1, n + 1))))
    print('emblem: dropped', n - 1, 'speck(s)')
    alpha[lab != keep] = 0
safe = np.maximum(alpha, 1e-3)[..., None]
col = (em - (1 - alpha[..., None]) * np.array(BG)) / safe
col = np.clip(col, 0, 255)
# the lamp glow was painted as a soft yellow over the blue; un-mix those pixels
# against the lamp colour instead, so the glow stays yellow on the grey panel
top = np.zeros_like(alpha, bool)
top[: alpha.shape[0] * 35 // 100] = True
bgv = np.array(BG, float)
lamp = np.array((255, 214, 110), float)
glow = (top & (em[..., 2] < bgv[2]) & (em[..., 0] > bgv[0]) & (em[..., 1] > bgv[1])
        & (dist < 110))
ga = np.clip((em[..., 0] - bgv[0]) / (lamp[0] - bgv[0]), 0, 1)
col[glow] = lamp
alpha[glow] = ga[glow] * 0.85
emblem = Image.fromarray(np.dstack([col, alpha * 255]).astype(np.uint8), 'RGBA')
emblem = emblem.crop(Image.fromarray((alpha > 0.03).astype(np.uint8) * 255).getbbox())

# clean-up: remove Grok speckles (isolated dark dots) from the plain panel face
fa = np.asarray(logo).astype(int)
face = fa[iy0 + 3:line_y - 3, ix0 + 3:ix1 - 3]
ref = np.median(face.reshape(-1, 3), axis=0)
bad = np.abs(face - ref).max(axis=2) > 12
face[bad] = ref.astype(int)
fa[iy0 + 3:line_y - 3, ix0 + 3:ix1 - 3] = face
below = fa[line_y + 3:iy1 - 2, ix0 + 3:ix1 - 3]
bad = np.abs(below - ref).max(axis=2) > 12
below[bad] = ref.astype(int)
fa[line_y + 3:iy1 - 2, ix0 + 3:ix1 - 3] = below
print('speckles removed', int(bad.sum()))
logo = Image.fromarray(fa.astype(np.uint8), 'RGB')

# compose: emblem left, wordmark right, both centred above the engraved line
avail_h = line_y - iy0
eh = int(avail_h * 0.80)
emblem = emblem.resize((round(emblem.width * eh / emblem.height), eh), Image.LANCZOS)
word = Image.open(os.path.join(BEACON, 'beacon_wordmark_transparent.png')).convert('RGBA')
word = word.crop(word.getbbox())
inner_w = ix1 - ix0
ww = int(inner_w * 0.54)
word = word.resize((ww, round(word.height * ww / word.width)), Image.LANCZOS)
gap = int(inner_w * 0.07)
total = emblem.width + gap + word.width
left = ix0 + (inner_w - total) // 2
cy = iy0 + avail_h // 2
logo = logo.convert('RGBA')
logo.alpha_composite(emblem, (left, cy - emblem.height // 2 + 2))
logo.alpha_composite(word, (left + emblem.width + gap, cy - word.height // 2 + 6))
logo = logo.convert('RGB')


# ---------------------------------------------------------------- window tab
# The Grok sheet painted a golden "Beacon" tab. A tab is UI, not artwork: it
# is replaced by a real Beacon window tab, drawn like the default decorator
# (FlatDecorator, see flat_tab.py) in the default tab colour, titled
# "System Starting" in Beacon's default bold UI font (Noto Sans Bold, from the
# noto package the image ships). A user's own colour/font comes from the
# panel cache instead (docs/beacon/SPLASH.md).
sys.path.insert(0, HERE)
import flat_tab
from PIL import ImageFont

TAB_TITLE = 'System Starting'
TAB_FONT_SIZE = float(os.environ.get('BEACON_SPLASH_TAB_FONT_SIZE', '12'))


def find_tab_font():
    """NotoSans-Bold.ttf: $BEACON_SPLASH_FONT, else extracted from the noto
    package in a generated.*/download folder with the host `package` tool."""
    path = os.environ.get('BEACON_SPLASH_FONT')
    if path:
        return path
    import glob, subprocess, tempfile
    tree = os.path.abspath(os.path.join(BEACON, '..', '..', '..'))
    for gen in sorted(glob.glob(os.path.join(tree, 'generated.*'))):
        tool = glob.glob(os.path.join(gen, 'objects/linux/*/release/tools/package/package'))
        pkgs = sorted(glob.glob(os.path.join(gen, 'download/noto-[0-9]*-any.hpkg')))
        if not tool or not pkgs:
            continue
        out = tempfile.mkdtemp(prefix='beacon-splash-font-')
        env = dict(os.environ, LD_LIBRARY_PATH=os.path.join(gen, 'objects/linux/lib'))
        subprocess.run([tool[0], 'extract', '-C', out, pkgs[0],
                        'data/fonts/ttfonts/NotoSans-Bold.ttf'], env=env, check=True)
        print('font from', pkgs[0])
        return os.path.join(out, 'data/fonts/ttfonts/NotoSans-Bold.ttf')
    sys.exit('NotoSans-Bold.ttf not found: set BEACON_SPLASH_FONT')


def replace_tab(img):
    a = np.asarray(img).astype(int)
    h, w = a.shape[:2]
    diff = np.abs(a - np.array(BG)).max(axis=2)
    ptop = int(np.nonzero(diff[:, w * 3 // 4] > 24)[0][0])    # outer top border row
    pleft = int(np.nonzero(diff[h // 2, :] > 24)[0][0])       # outer left border column
    above = np.nonzero((diff[:ptop] > 6).any(axis=0))[0]
    gx1 = min(w, int(above.max()) + 4)                        # old tab + its shadow
    ref_x = (gx1 + w) // 2                                    # plain top border here
    ref_y = h // 2                                            # plain left border here
    a[:ptop, :gx1] = BG
    for y in range(ptop, ptop + 16):
        for x in range(pleft, gx1):
            # bevel corner: mitre between the left and the top border profile
            a[y, x] = a[ref_y, x] if (x - pleft) < (y - ptop) else a[y, ref_x]
    out = Image.fromarray(a.astype(np.uint8), 'RGB')
    font = ImageFont.truetype(find_tab_font(), int(TAB_FONT_SIZE))
    out, box = flat_tab.draw_flat_tab(out, pleft, ptop, font, TAB_TITLE,
                                      size=TAB_FONT_SIZE)
    print('tab', box, 'panel top/left', ptop, pleft)
    return out


logo = replace_tab(logo)

os.makedirs(FINAL, exist_ok=True)
os.makedirs(PREV, exist_ok=True)
logo.save(os.path.join(FINAL, 'splash_logo.png'))
icons.save(os.path.join(FINAL, 'splash_icons.png'))
emblem.save(os.path.join(FINAL, 'emblem_lighthouse.png'))


# ---------------------------------------------------------------- header
def carr(data):
    c = zlib.compress(data, 9)
    return '\n'.join('\t' + ''.join('%d, ' % b for b in c[i:i + 12])
                     for i in range(0, len(c), 12)), len(c)


both = Image.new('RGB', (max(LW, IW), LH + icons.height), BG)
both.paste(logo, (0, 0))
both.paste(icons, (0, LH))
pal_img = both.quantize(colors=256, method=Image.Quantize.MEDIANCUT,
                        dither=Image.Dither.NONE)
pal = (pal_img.getpalette() + [0] * 768)[:768]
# make sure the desktop colour is exact in the palette
bgi = min(range(256), key=lambda i: sum(abs(pal[i * 3 + k] - BG[k]) for k in range(3)))
pal[bgi * 3:bgi * 3 + 3] = list(BG)
pal_img.putpalette(pal)


def to8(img):
    return img.quantize(palette=pal_img, dither=Image.Dither.NONE).tobytes()


out = ['// Generated by data/artwork/beacon/splash_v1/src/make_splash.py (Beacon, MIT),',
       '// in the format of the generate_boot_screen Haiku build tool.',
       '// Art: Grok image generation (xAI), see data/artwork/beacon/CREDITS.md.',
       '// Window tab ("%s"): drawn like the default decorator (src/flat_tab.py),' % TAB_TITLE,
       '// Noto Sans Bold %g (SIL OFL 1.1, noto package), default tab colour.' % TAB_FONT_SIZE,
       '// A user panel cache replaces the panel at boot (docs/beacon/SPLASH.md).', '']
for k, v in PLACE.items():
    out.append('static const int32 %s = %d;' % (k, v))
out += ['',
        '// Beacon: desktop colour filled behind the splash (video_splash.cpp)',
        '#define BEACON_SPLASH_BACKGROUND_RGB 0x%02x%02x%02x' % BG,
        '#define BEACON_SPLASH_BACKGROUND_INDEX %d' % bgi, '']
sizes = {}
for base, w, h, img in (('kSplashLogo', LW, LH, logo), ('kSplashIcons', IW, icons.height, icons)):
    body, n = carr(img.tobytes('raw', 'BGR'))
    sizes[base + '24'] = n
    out += ['static const uint16 %sWidth = %d;' % (base, w),
            'static const uint16 %sHeight = %d;' % (base, h),
            '#ifndef __BOOTSPLASH_KERNEL__',
            'static uint8 %s24BitCompressedImage[] = {' % base, body, '};',
            '#endif', '']
out += ['#ifndef __BOOTSPLASH_KERNEL__', 'static const uint8 k8BitPalette[] = {']
for i in range(256):
    out.append('\t0x%x, 0x%x, 0x%x,' % tuple(pal[i * 3:i * 3 + 3]))
out += ['\t};', '']
for base, img in (('kSplashLogo', logo), ('kSplashIcons', icons)):
    body, n = carr(to8(img))
    sizes[base + '8'] = n
    out += ['static uint8 %s8BitCompressedImage[] = {' % base, body, '};', '']
out += ['#endif', '']
open(os.path.join(FINAL, 'images-beacon-splash.h'), 'w').write('\n'.join(out))


# ---------------------------------------------------------------- previews
def placement(sw, sh):
    """Same arithmetic as headers/private/kernel/boot/platform/generic/video_splash.h"""
    half = icons.height // 2
    h = min(LH + half, sh)
    lx = (sw - min(LW, sw)) * PLACE['kSplashLogoPlacementX'] // 100
    ly = (sh - h) * PLACE['kSplashLogoPlacementY'] // 100
    ix = (sw - min(IW, sw)) * PLACE['kSplashIconsPlacementX'] // 100
    iy = LH + (sh - h) * PLACE['kSplashIconsPlacementY'] // 100
    return lx, ly, ix, iy


def screen(stage_count, sw=1920, sh=1080):
    """stage_count = how many boot stages have completed (0..7)."""
    s = Image.new('RGB', (sw, sh), BG)
    lx, ly, ix, iy = placement(sw, sh)
    s.paste(logo, (lx, ly))
    s.paste(unlit, (ix, iy))
    for st in range(stage_count):
        l = IW * st // STAGES
        r = IW * (st + 1) // STAGES
        s.paste(lit.crop((l, 0, r, ICON_HALF)), (ix + l, iy))
    return s


for n in (0, 2, 4, 7):
    screen(n).save(os.path.join(PREV, 'preview_1920x1080_stage%d.png' % n))
screen(3, 1280, 720).save(os.path.join(PREV, 'preview_1280x720_stage3.png'))
# one sheet with all eight states of the strip, zoomed 2x
sheet = Image.new('RGB', (IW * 2 + 40, (ICON_HALF * 2 + 16) * 8 + 16), BG)
for n in range(8):
    st = screen(n, IW + 40, LH + ICON_HALF + 40)
    _, _, ix, iy = placement(IW + 40, LH + ICON_HALF + 40)
    row = st.crop((ix, iy, ix + IW, iy + ICON_HALF)).resize((IW * 2, ICON_HALF * 2), Image.NEAREST)
    sheet.paste(row, (20, 16 + n * (ICON_HALF * 2 + 16)))
sheet.save(os.path.join(PREV, 'strip_all_stages_2x.png'))

print('logo', LW, LH, 'icons', IW, icons.height, 'bg index', bgi)
print('compressed bytes', sizes)
print('panel interior', (ix0, iy0, ix1, iy1), 'line', line_y)
