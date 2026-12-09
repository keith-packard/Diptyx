#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
#
# Copyright © 2026 Keith Packard
#
# Permission is hereby granted, free of charge, to any person obtaining a copy of this
# software and associated documentation files (the "Software"), to deal in the Software
# without restriction, including without limitation the rights to use, copy, modify, merge,
# publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
# to whom the Software is furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all copies or
# substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
# PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
# FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
# OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
# DEALINGS IN THE SOFTWARE.

"""Make the built-in serif's italics, src/fonts/DejaVuSeIt.ttf and DejaVuSeBI.ttf.

Bitstream Vera Serif, built in as the font for text a book asks to be serif, has no italics.
DejaVu Serif, which extends it, has; its italic and bold italic are cut to Vera Serif's
characters, so they take about 50 KB each rather than 350, and hinted by ttfautohint against
Vera Serif's alignment zones (--reference), with strong stem widths, as a 1-bit panel wants.
Vera's own hints snap stems sideways to whole pixels, which ttfautohint does not do, so the
bold italic, otherwise darker than the bold, is thinned slightly, with the heights of its
strokes kept. Over 8 to 12 points the italic then averages the roman's color, and the bold
italic the bold's within about 5%.

    make_serif_italics.py DEJAVU_DIR

DEJAVU_DIR holds DejaVuSerif-Italic.ttf and DejaVuSerif-BoldItalic.ttf (Debian's
fonts-dejavu-extra, 2.37, puts them in /usr/share/fonts/truetype/dejavu). Needs fontTools and
ttfautohint (Debian's ttfautohint, 1.8.4).
"""
import math
import os
import subprocess
import sys
import tempfile

from fontTools import subset
from fontTools.ttLib import TTFont
from fontTools.ttLib.tables._g_l_y_f import GlyphCoordinates

HERE = os.path.dirname(os.path.abspath(__file__))
FONTS = os.path.join(HERE, "src", "fonts")

# (source, output, Vera Serif face whose zones it is hinted against, horizontal thickening in
# font units: negative thins)
FACES = [
    ("DejaVuSerif-Italic.ttf", "DejaVuSeIt.ttf", "VeraSe.ttf", 0),
    ("DejaVuSerif-BoldItalic.ttf", "DejaVuSeBI.ttf", "VeraSeBd.ttf", -30),
]


def unit(x, y):
    length = math.hypot(x, y)
    return (x / length, y / length) if length else (0.0, 0.0)


def thicken(font, strength):
    """Widen strokes sideways by strength, keeping their heights. Each point moves by half of
    it times the horizontal part of the normal pointing away from the ink, the average of its
    edges' left normals (TrueType's ink lies to the right of a contour's direction)."""
    glyf, hmtx = font["glyf"], font["hmtx"]
    for name in font.getGlyphOrder():
        glyph = glyf[name]
        if glyph.isComposite() or glyph.numberOfContours <= 0:
            continue
        coords = glyph.coordinates
        moved = []
        start = 0
        for end in glyph.endPtsOfContours:
            points = [tuple(coords[i]) for i in range(start, end + 1)]
            n = len(points)
            for i in range(n):
                x0, y0 = points[i - 1]
                x1, y1 = points[i]
                x2, y2 = points[(i + 1) % n]
                ix, iy = unit(x1 - x0, y1 - y0)
                ox, oy = unit(x2 - x1, y2 - y1)
                nx, _ = unit(-iy - oy, ix + ox)
                moved.append((x1 + strength / 2 * nx + strength / 2, y1))
            start = end + 1
        glyph.coordinates = GlyphCoordinates([(round(x), round(y)) for x, y in moved])
        glyph.recalcBounds(glyf)
    for name, (advance, lsb) in list(hmtx.metrics.items()):
        if advance:
            hmtx.metrics[name] = (advance + round(strength), getattr(glyf[name], "xMin", lsb))


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    dejavu = sys.argv[1]
    characters = sorted(TTFont(os.path.join(FONTS, "VeraSe.ttf")).getBestCmap())
    with tempfile.TemporaryDirectory() as work:
        for source, output, reference, strength in FACES:
            font = TTFont(os.path.join(dejavu, source))
            options = subset.Options()
            options.layout_features = ["kern", "liga"]
            options.hinting = False
            options.name_IDs = ["*"]
            subsetter = subset.Subsetter(options)
            subsetter.populate(unicodes=characters)
            subsetter.subset(font)
            if strength:
                thicken(font, strength)
            unhinted = os.path.join(work, output)
            font.save(unhinted)
            hinted = os.path.join(work, "hinted-" + output)
            subprocess.run(["ttfautohint", "--stem-width-mode=sss",
                            "--reference=" + os.path.join(FONTS, reference),
                            "--hinting-range-min=8", "--hinting-range-max=50", "--hinting-limit=0",
                            "--no-info", unhinted, hinted], check=True)
            font = TTFont(hinted)
            name = font["name"]
            for record in name.names:
                if record.nameID == 5:
                    record.string = record.toUnicode() + "; Diptyx subset"
            note = ("Subset to Bitstream Vera Serif's characters, hinted by ttfautohint 1.8.4 against "
                    "Vera Serif's alignment zones" + (", strokes thinned by %d units" % -strength if strength < 0 else
                                                       ", strokes thickened by %d units" % strength if strength else "") +
                    ", for the Diptyx e-reader's firmware.")
            name.setName(note, 10, 3, 1, 0x409)
            font.save(os.path.join(FONTS, output))
            print(output)


if __name__ == "__main__":
    main()
