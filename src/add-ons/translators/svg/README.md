<!-- SPDX-License-Identifier: MIT -->
# SVGTranslator (Beacon)

Reads SVG (plain text, not `.svgz`) into a `B_TRANSLATOR_BITMAP` (B_RGBA32)
so ShowImage, Tracker thumbnails and the Backgrounds preferences can use it.
Drawing is done by nanosvg: paths, basic shapes, fills, strokes, linear and
radial gradients, transforms, viewBox. Not drawn: `<text>`, filters,
masks, embedded bitmaps, CSS beyond style attributes.

Size: the SVG's own width/height (96 dpi); a drawing without size is drawn
512 px on its longest side; the longest side is capped at 4096 px. Both
are settings (`SVGTranslator_Settings`).

No Haiku dependency beyond libbe/libtranslation, so the directory can be
dropped into any Haiku-family tree.
