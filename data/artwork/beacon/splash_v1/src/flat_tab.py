# SPDX-License-Identifier: MIT
# Copyright 2026, Beacon project. Distributed under the terms of the MIT License.
"""Draw a window tab the way Beacon's default decorator (FlatDecorator) does.

The arithmetic follows src/servers/app/decorator/TabDecorator.cpp (layout of a
B_TITLED_WINDOW_LOOK tab with B_NOT_CLOSABLE | B_NOT_ZOOMABLE) and
src/add-ons/decorators/FlatDecorator/FlatDecorator.cpp (_DrawTab, _DrawTitle,
focused colours), with tint_color() from src/kits/interface/InterfaceDefs.cpp.
"""
import math
import numpy as np
from PIL import Image, ImageDraw, ImageFont

# Beacon defaults (src/kits/interface/InterfaceDefs.cpp, ServerConfig.h)
DEFAULT_TAB_COLOR = (160, 192, 255)     # B_WINDOW_TAB_COLOR
DEFAULT_TEXT_COLOR = (0, 0, 0)          # B_WINDOW_TEXT_COLOR
DEFAULT_FONT_SIZE = 12.0                # DEFAULT_FONT_SIZE, be_bold_font


def tint_color(c, tint):
    if tint < 1.0:
        return tuple(int(255.0 - (255.0 - x) * tint) for x in c)
    return tuple(int(x * (2 - tint)) for x in c)


def tab_layout(font, title, size=DEFAULT_FONT_SIZE):
    """Returns (width, height) of tabRect in pixels (inclusive) and the text
    position relative to the tab's top-left corner."""
    scale = max(size / 12.0, 1.0)
    border = int(5 * scale)                       # B_TITLED_WINDOW_LOOK
    asc, desc = font.getmetrics()
    spacing = border * 1.4
    tab_h = math.ceil(asc + desc + spacing)       # bottom - top
    text_offset = int(border * 3.6)               # _DefaultTextOffset()
    inset = math.floor(size / 6.0)                # _GetButtonSizeAndOffset()
    min_tab = inset * 2 + text_offset             # no close / zoom button
    max_tab = math.ceil(font.getlength(title)) + text_offset + min_tab
    top, bottom = 0, tab_h
    tx = text_offset
    ty = math.floor(((top + 2.0) + bottom + asc + desc) / 2.0 - desc + 0.5)
    return max_tab + 1, tab_h + 1, (tx, ty)


def draw_flat_tab(img, left, bottom, font, title, tab_color=DEFAULT_TAB_COLOR,
                  text_color=DEFAULT_TEXT_COLOR, size=DEFAULT_FONT_SIZE):
    """Draws a focused Flat tab onto RGB(A) image `img`; `bottom` is the row of
    tabRect.bottom (the window's outer top border row). Returns the tab box."""
    w, h, (tx, ty) = tab_layout(font, title, size)
    l, t = left, bottom - (h - 1)
    r, b = l + w - 1, bottom
    a = np.array(img.convert('RGB')).astype(int)
    T = tab_color
    dark = tint_color(T, 1.2)
    # fill: vertical gradient tint 0.6 -> 1.0 at offset 200/255 (FillRect)
    c0 = np.array(tint_color(T, 0.6), float)
    c1 = np.array(T, float)
    for y in range(t + 2, b + 1):
        p = (y - t) / max(1, (b - t)) * 255.0 / 200.0
        p = min(1.0, max(0.0, p))
        a[y, l + 2:r - 1] = np.round(c0 + (c1 - c0) * p).astype(int)
    # bevel
    a[t + 1:b + 1, l + 1] = T
    a[t + 1, l + 1:r] = tint_color(T, 0.9)
    a[t + 2:b + 1, r - 1] = T
    # outer frame (top tab: left, top, right)
    a[t:b + 1, l] = dark
    a[t, l:r + 1] = dark
    a[t:b + 1, r] = dark
    out = Image.fromarray(a.astype(np.uint8), 'RGB')
    d = ImageDraw.Draw(out)
    d.text((l + tx, t + ty), title, font=font, fill=tuple(text_color),
           anchor='ls')
    return out, (l, t, r, b)
