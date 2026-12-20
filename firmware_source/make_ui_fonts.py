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

"""Build and check the fonts embedded for the user interface.

The interface draws text in Bitstream Vera Sans, its icons from ui-icons.ttf, and any
character neither has (book titles in other scripts, for example) from a subset of
Unifont, which is also the fallback for book text. Unifont is built from its .hex
bitmap sources into bitmap-only OpenType (.otb) with one 16-pixel strike. ui-icons.ttf
is assembled here from the glyphs listed in ICONS, which may come from any fonts. To
replace an icon, change its line and regenerate, or substitute another ui-icons.ttf with
the same code points.

Generate the fonts in src/fonts:

    make_ui_fonts.py --vera DIR --unifont DIR --font dejavu-sans=DejaVuSans.ttf \
                     --font material=MaterialIcons-Regular.ttf

where each --font names a source font used in ICONS, and --unifont is a directory
holding unifont and unifont_upper .hex files (as released, unifont-VERSION.hex.gz, or
unifont.hex). Each font is built only when its sources
are given: --vera for the text fonts, --font for ui-icons.ttf, and --unifont for Unifont. To also build the complete Unifont for
the SD card's fonts directory (unifont.otb and unifont_upper.otb), add --card DIR.

Check that the fonts in src/fonts contain every character the firmware sources draw
(non-ASCII characters in string literals, and code points passed to drawCharacter).
PlatformIO runs this before each build through check_ui_fonts.py:

    make_ui_fonts.py --check
"""

import argparse
import glob
import os
import re
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
FONTS = os.path.join(HERE, "src", "fonts")

TEXT_FONTS = ["Vera.ttf", "VeraBd.ttf"]
# These are Vera Sans's other faces, so the built-in copy serves as a complete book font.
BOOK_FONTS = ["VeraIt.ttf", "VeraBI.ttf"]
ICON_FONT = "ui-icons.ttf"
UNIFONT_BASE = "unifont-ui.otb"

# Each icon lists its code point in ui-icons.ttf, its source font, its code point in that
# font, and the degrees to rotate it counterclockwise; and, for a pictogram drawn in a box of
# its own, how much to enlarge it and the height in ems to center it at, which also trims its
# side bearings to a twentieth of an em. The arrows and chevrons come from DejaVu Sans, where
# they and the medium angle bracket ornaments have the same stroke weight. The pictograms
# come from Google's Material Icons, which draws them for small sizes (the USB trident is the
# one Android shows), centered on the middle of Vera's capitals.
ICONS = [
    (0x21A9, "drawn", "back_arrow", 0),  # ↩ back (draw_back_arrow)
    (0x276D, "dejavu-sans", 0x276D, 0),  # ❭ opens a submenu; more actions to the right
    (0x276C, "dejavu-sans", 0x276C, 0),  # ❬ more actions to the left
    (0x2303, "dejavu-sans", 0x276C, -90),  # ⌃ scroll up, ❬ turned up
    (0x2304, "dejavu-sans", 0x276C, 90),   # ⌄ scroll down
    (0x25BC, "dejavu-sans", 0x25BC, 0),     # ▼ dropdown
    (0x2764, "material", 0xE87D, 0, 1.1, 0.36),   # ❤ favorite
    (0x263C, "material", 0xE518, 0, 1.1, 0.36),   # ☼ sunlight mode
    (0x1F50C, "material", 0xE63C, 0, 1.1, 0.36),  # 🔌 on USB power
    (0xE1E0, "drawn", "usb_trident", 0),          # the USB trident: a computer is using the card (draw_usb_trident)
    (0xE1A7, "drawn", "bluetooth_rune", 0),       # the Bluetooth rune: Bluetooth is running (draw_bluetooth_rune)
    (0x2715, "material", 0xE5CD, 0, 1.1, 0.36),   # ✕ close: the in-book bar's return to the book
    (0xE000, "drawn", "dog_ear", 0),              # the dog-ear of a bookmarked page (draw_dog_ear)
    (0xE001, "drawn", "dog_ear_flap", 0),         # its flap alone, drawn on the page, whose edges are the bezel's
    (0x2212, "dejavu-sans", 0x2212, 0),           # − remove a bookmark (+ is ASCII)
    (0x2699, "material", 0xE8B8, 0, 1.1, 0.36),   # ⚙ settings: the in-book bar's, shortened
    (0xE8DE, "material", 0xE8DE, 0, 1.1, 0.36),   # the table of contents, shortened
    (0x2190, "dejavu-sans", 0x2190, 0),     # ← the keyboard's insertion point back
    (0x2191, "dejavu-sans", 0x2191, 0),     # ↑
    (0x2192, "dejavu-sans", 0x2192, 0),     # → the keyboard's insertion point forward
    (0x2193, "dejavu-sans", 0x2193, 0),     # ↓
    (0x21C5, "composite", [(0x2191, 0), (0x2193, 1)], 0),  # ⇅ files move over Wi-Fi: ↑ and ↓
]
# The symmetries each icon is drawn to have, which the build makes exact in its outline
# (symmetrize) and its hints keep in its pixels: x, mirrored left to right; y, top to
# bottom; d, across the diagonal (its vertical and horizontal parts alike); r, turned half
# around; and s, as wide as it is tall.
SYMMETRY = {
    0x2190: "y", 0x2192: "y", 0x2191: "x", 0x2193: "x",
    0x276C: "y", 0x276D: "y", 0x2303: "x", 0x2304: "x", 0x25BC: "x",
    0x2764: "x", 0x263C: "xyds", 0xE1A7: "y", 0x1F50C: "x", 0x2715: "xyd", 0x2212: "xy", 0x2699: "xys",
}

ICON_SOURCES = ("DejaVu Sans (Bitstream Vera license, DejaVu changes public domain); "
                "Material Icons (Apache License 2.0)")
UNITS_PER_EM = 2048

# These Unifont ranges are kept for book titles and other text in scripts Vera lacks.
UNIFONT_RANGES = ("U+0020-024F,U+02B0-036F,U+0370-03FF,U+0400-04FF,U+2000-206F,U+2070-209F,"
                  "U+20A0-20CF,U+2100-218F,U+2190-21FF,U+2200-22FF,U+2300-23FF,U+2500-25FF,"
                  "U+2600-26FF,U+2700-27BF,U+FFFD")


def used_codepoints():
    """Map each non-ASCII code point the interface draws to where it is used."""
    found = {}
    for path in sorted(glob.glob(os.path.join(HERE, "src", "*.cpp")) + glob.glob(os.path.join(HERE, "include", "*.h"))):
        for number, line in enumerate(open(path, encoding="utf-8", errors="replace"), 1):
            code = line.split("//")[0]
            where = f"{os.path.relpath(path, HERE)}:{number}"
            for literal in re.findall(r'"((?:[^"\\]|\\.)*)"', code):
                # \uXXXX and \UXXXXXXXX escapes name characters too
                literal = re.sub(r"\\u([0-9a-fA-F]{4})|\\U([0-9a-fA-F]{8})",
                                 lambda m: chr(int(m.group(1) or m.group(2), 16)), literal)
                for ch in literal:
                    if ord(ch) > 0x7E:
                        found.setdefault(ord(ch), where)
            for call in re.findall(r"drawCharacter\s*\(([^;]*)", code):
                arguments = [a.strip() for a in call.split(",")]
                # The code point is the third argument, which may carry the call's closing
                # parenthesis.
                number = re.fullmatch(r"(0x[0-9a-fA-F]+|\d+)\s*\)*\s*", arguments[2]) if len(arguments) >= 3 else None
                if number and int(number.group(1), 0) > 0x7E:
                    found.setdefault(int(number.group(1), 0), where)
    return found


def cmap(path):
    from fontTools.ttLib import TTFont
    return set(TTFont(path, lazy=True).getBestCmap())


# The dog-ear: a page's top right corner folded down. The page's top and right edges run
# into the fold; the corner beyond it is gone, left empty; and the flap lies on the page, a
# triangle with a white center, its right angle pointing into the page. Drawn here, as no
# source font has one, in a square as tall as the other icons, centered at their height.
# On the page the firmware draws the flap alone (U+E001, the bezel standing in for the
# edges), larger, matching DOG_EAR_* in renderer.cpp. Its lines are hinted: the outer
# points rounded to the pixel grid, and each inner point a stroke (cvt 0) from its edge,
# never under a pixel, so the lines stay one pixel wide at the smallest menu sizes. Glyphs
# are drawn in gray, each pixel's coverage to the nearest of four levels of ink, and a
# diagonal one pixel across covers no pixel whole: each row is two half-covered pixels, light
# gray. So the diagonal's inner corners are three strokes (cvt 1) along the legs from the
# outer ones, never under three pixels: with the leg's pixel inside it, the diagonal is two
# pixels across, and each row has a pixel it covers whole, black, between two half-covered.
DOG_EAR_SIDE = 0.72    # the square's side, in ems
DOG_EAR_CENTER = 0.36  # its center's height above the baseline, in ems
DOG_EAR_FOLD = 0.6     # the fold's legs, as a fraction of the side
DOG_EAR_STROKE = 0.04  # the lines, as a fraction of the side

def dog_ear_cvt(units):
    import math
    w = DOG_EAR_STROKE * DOG_EAR_SIDE * units
    return [round(w), round(3 * w)]

def draw_dog_ear_flap(pen, units):
    return draw_dog_ear(pen, units, edges=False)

def draw_dog_ear(pen, units, edges=True):
    """Draw the glyph; returns its advance and its hinting instructions."""
    import math
    s = DOG_EAR_SIDE * units
    x0 = units / 20
    y0 = DOG_EAR_CENTER * units - s / 2
    x1, y1 = x0 + s, y0 + s
    w = DOG_EAR_STROKE * s
    f = DOG_EAR_FOLD * s
    count = [0]
    def polygon(points):
        first = count[0]
        pen.moveTo(points[0])
        for point in points[1:]:
            pen.lineTo(point)
        pen.closePath()
        count[0] += len(points)
        return list(range(first, first + len(points)))
    # Each axis: points rounded to the grid, then (point, from, cvt) placed from another.
    rounded = {"x": [], "y": []}
    placed = {"x": [], "y": []}
    # TrueType fills clockwise contours; a counter runs the other way.
    if edges:
        t = polygon([(x0, y1), (x1 - f, y1), (x1 - f, y1 - w), (x0, y1 - w)])    # the top edge
        r = polygon([(x1 - w, y1 - f), (x1, y1 - f), (x1, y0), (x1 - w, y0)])    # the right edge
        rounded["x"] += [t[0], t[3], t[1], t[2], r[1], r[2]]
        rounded["y"] += [t[0], t[1], r[0], r[1], r[2], r[3]]
        placed["x"] += [(r[0], r[1], 0), (r[3], r[2], 0)]
        placed["y"] += [(t[3], t[0], 0), (t[2], t[1], 0)]
    a, b, c = (x1 - f, y1), (x1, y1 - f), (x1 - f, y1 - f)               # the flap
    o = polygon([a, b, c])
    inner = f - 4 * w  # in by w at the right angle, and 3w (cvt 1) from the diagonal's ends
    cx, cy = c[0] + w, c[1] + w
    i = polygon([(cx, cy), (cx + inner, cy), (cx, cy + inner)])
    rounded["x"] += o
    rounded["y"] += o
    placed["x"] += [(i[0], o[2], 0), (i[2], o[2], 0), (i[1], o[1], 1)]
    placed["y"] += [(i[0], o[2], 0), (i[1], o[2], 0), (i[2], o[0], 1)]
    program = []
    for axis, vector in (("x", 1), ("y", 0)):
        program.append(f"SVTCA[{vector}]")
        for point in rounded[axis]:
            program += [f"PUSHB[ ] {point}", "MDAP[1]"]
        for point, origin, cvt in placed[axis]:
            # The minimum distance: a pixel, or three for the diagonal's corners (64ths), so
            # past the one-pixel legs the diagonal is two pixels across
            program += [f"PUSHB[ ] {192 if cvt else 64}", "SMD[ ]"]
            # MDRP[01100]: the outline's distance, rounded, at least the minimum
            program += [f"PUSHB[ ] {origin}", "SRP0[ ]", f"PUSHB[ ] {point}", "MDRP[01100]"]
    return x1 + x0, program                                              # the advance

# Each copied icon gets its own hints, as FreeType's autohinter would otherwise draw the font
# (it does whenever a font has no fpgm and a prep of 7 bytes or less), with no regard for
# the icons' symmetry. Along each axis on which an icon's outline is its own mirror image,
# the bitmap is kept mirrored at every size: when points lie on the axis (a tip, a notch),
# one of them is put at a pixel's center and each pair the same rounded distance either side
# of it, so a tip is a single centered pixel; otherwise the outermost on-curve point is
# rounded to the grid, its mirror is a rounded distance from it, and each other pair the
# same rounded distance in from each side. Along other axes the on-curve points, in order, are each a
# rounded distance from the last, so equal spacings stay equal. Off-curve points follow by
# interpolation (IUP).
SYMMETRY_TOLERANCE = 4  # font units

def push(*values):
    op = "PUSHB" if all(0 <= v <= 255 for v in values) else "PUSHW"
    return [f"{op}[ ] " + " ".join(str(v) for v in values)]

def _mapping(kind, cx2, cy2):
    """The point a symmetry takes a point to; cx2 and cy2 are twice the center."""
    return {
        "x": lambda x, y: (cx2 - x, y),
        "y": lambda x, y: (x, cy2 - y),
        "r": lambda x, y: (cx2 - x, cy2 - y),
        "d": lambda x, y: ((cx2 - cy2) / 2 + y, (cy2 - cx2) / 2 + x),
    }[kind]

def _center2(glyph):
    on = [p for p, f in zip(glyph.coordinates, glyph.flags) if f & 1]
    xs, ys = [p[0] for p in on], [p[1] for p in on]
    return min(xs) + max(xs), min(ys) + max(ys)

def _partners(glyph, kind, tolerance):
    """Each point's partner under the symmetry (the same kind of point, nearest its image),
    or None if some point has none within tolerance, or the pairing is not mutual."""
    coordinates, flags = glyph.coordinates, glyph.flags
    image = _mapping(kind, *_center2(glyph))
    partner = {}
    for i, p in enumerate(coordinates):
        best = None
        for j, q in enumerate(coordinates):
            if bool(flags[i] & 1) != bool(flags[j] & 1):
                continue
            m = image(*q)
            miss = max(abs(p[0] - m[0]), abs(p[1] - m[1]))
            if best is None or miss < best[0]:
                best = (miss, j)
        if best[0] > tolerance:
            return None
        partner[i] = best[1]
    if any(partner[partner[i]] != i for i in partner):
        return None
    return partner

def _mirror_contours(glyph, kind):
    """Make each contour that crosses the axis the mirror image of its low half, splitting it
    at its two on-curve points on the axis (the heart's tip and notch, whose halves are
    built differently)."""
    from fontTools.ttLib.tables._g_l_y_f import GlyphCoordinates
    from array import array
    axis = 0 if kind == "x" else 1
    cx2, cy2 = _center2(glyph)
    c2 = cx2 if axis == 0 else cy2
    image = _mapping(kind, cx2, cy2)
    coordinates, flags = list(glyph.coordinates), list(glyph.flags)
    new_points, new_flags, ends, start = [], [], [], 0
    for end in glyph.endPtsOfContours:
        idx = list(range(start, end + 1))
        start = end + 1
        on_axis = [k for k, i in enumerate(idx) if flags[i] & 1 and abs(2 * coordinates[i][axis] - c2) <= 8]
        if len(on_axis) != 2:
            new_points += [coordinates[i] for i in idx]; new_flags += [flags[i] for i in idx]
            ends.append(len(new_points) - 1)
            continue
        a, b = on_axis
        arc1 = idx[a:b + 1]
        arc2 = idx[b:] + idx[:a + 1]
        mean = lambda arc: sum(coordinates[i][axis] for i in arc) / len(arc)
        low = arc1 if mean(arc1) < mean(arc2) else arc2
        points = [coordinates[i] for i in low]
        fl = [flags[i] for i in low]
        # the ends exactly on the axis
        for k in (0, -1):
            x, y = points[k]
            points[k] = (c2 / 2, y) if axis == 0 else (x, c2 / 2)
        mirrored = [image(*p) for p in reversed(points[1:-1])]
        new_points += points + mirrored
        new_flags += fl + list(reversed(fl[1:-1]))
        ends.append(len(new_points) - 1)
    glyph.coordinates = GlyphCoordinates([(round(x), round(y)) for x, y in new_points])
    glyph.flags = array("B", new_flags)
    glyph.endPtsOfContours = ends

def _drop_duplicates(glyph):
    """Drop each on-curve point within 8 units of the on-curve point before it on its contour
    (Material's plug has one, which no point mirrors)."""
    from fontTools.ttLib.tables._g_l_y_f import GlyphCoordinates
    from array import array
    coordinates, flags = list(glyph.coordinates), list(glyph.flags)
    points, fl, ends, start = [], [], [], 0
    for end in glyph.endPtsOfContours:
        kept = []
        for i in range(start, end + 1):
            if (kept and flags[i] & 1 and flags[kept[-1]] & 1 and
                    max(abs(coordinates[i][0] - coordinates[kept[-1]][0]),
                        abs(coordinates[i][1] - coordinates[kept[-1]][1])) <= 8):
                continue
            kept.append(i)
        points += [coordinates[i] for i in kept]; fl += [flags[i] for i in kept]
        ends.append(len(points) - 1)
        start = end + 1
    glyph.coordinates = GlyphCoordinates(points)
    glyph.flags = array("B", fl)
    glyph.endPtsOfContours = ends

def symmetrize(glyph, spec, glyph_label=""):
    """Make the outline exactly symmetric as spec (a SYMMETRY entry) says: points averaged
    with their partners' images, or, for a mirror whose halves differ, rebuilt from one."""
    from fontTools.ttLib.tables._g_l_y_f import GlyphCoordinates
    if spec:
        _drop_duplicates(glyph)
    if "s" in spec:
        # as wide as it is tall: stretched across about its center
        cx2, cy2 = _center2(glyph)
        on = [p for p, f in zip(glyph.coordinates, glyph.flags) if f & 1]
        width = max(p[0] for p in on) - min(p[0] for p in on)
        height = max(p[1] for p in on) - min(p[1] for p in on)
        k = height / width
        glyph.coordinates = GlyphCoordinates([(round(cx2 / 2 + (x - cx2 / 2) * k), y) for x, y in glyph.coordinates])
    for kind in spec.replace("s", ""):
        partner = _partners(glyph, kind, tolerance=48)
        if partner is None and kind in "xy":
            _mirror_contours(glyph, kind)
            partner = _partners(glyph, kind, tolerance=48)
        if partner is None:
            raise ValueError(f"cannot make the outline symmetric ({kind}): {glyph_label}")
        image = _mapping(kind, *_center2(glyph))
        old = list(glyph.coordinates)
        new = []
        for i, p in enumerate(old):
            m = image(*old[partner[i]])
            new.append(((p[0] + m[0]) / 2, (p[1] + m[1]) / 2))
        # round one of each pair, and set its partner to its exact image
        done, out = set(), [None] * len(new)
        for i in range(len(new)):
            if i in done:
                continue
            j = partner[i]
            p = (round(new[i][0]), round(new[i][1]))
            out[i] = p
            if j != i:
                q = image(*p)
                out[j] = (round(q[0]), round(q[1]))
            done |= {i, j}
        glyph.coordinates = GlyphCoordinates(out)
        if kind in "xy":
            _merge_tips(glyph, kind, partner)

def _merge_tips(glyph, kind, partner):
    """Make a mirrored pair of neighboring on-curve points that straddle the axis closer than
    a sixteenth of an em (an arrow's flat tip, under a pixel at menu sizes, where its two
    corners round past each other) one point on the axis."""
    from fontTools.ttLib.tables._g_l_y_f import GlyphCoordinates
    from array import array
    axis = 0 if kind == "x" else 1
    c2 = _center2(glyph)[axis]
    coordinates, flags = list(glyph.coordinates), list(glyph.flags)
    drop = set()
    start = 0
    for end in glyph.endPtsOfContours:
        n = end - start + 1
        for k in range(n):
            i, j = start + k, start + (k + 1) % n
            if (partner.get(i) == j and flags[i] & 1 and flags[j] & 1 and
                    abs(coordinates[i][axis] - coordinates[j][axis]) < UNITS_PER_EM / 16):
                x, y = coordinates[i]
                coordinates[i] = (c2 / 2, y) if axis == 0 else (x, c2 / 2)
                drop.add(j)
        start = end + 1
    if not drop:
        return
    points, fl, ends, start = [], [], [], 0
    for end in glyph.endPtsOfContours:
        for i in range(start, end + 1):
            if i not in drop:
                points.append(coordinates[i]); fl.append(flags[i])
        ends.append(len(points) - 1)
        start = end + 1
    glyph.coordinates = GlyphCoordinates([(round(x), round(y)) for x, y in points])
    glyph.flags = array("B", fl)
    glyph.endPtsOfContours = ends

def symmetric_program(glyph, spec=""):
    """Hints keeping the declared symmetries (spec) in the pixels; see above."""
    coordinates, flags = glyph.coordinates, glyph.flags
    every = list(range(len(coordinates)))
    on = [i for i in every if flags[i] & 1]
    program = []
    if not on:
        return program
    cx2, cy2 = _center2(glyph)
    for axis, vector in ((0, 1), (1, 0)):   # x (SVTCA[1]), then y (SVTCA[0])
        center2 = cx2 if axis == 0 else cy2
        kind = ("x" if axis == 0 else "y") if ("x" if axis == 0 else "y") in spec else ("r" if "r" in spec else None)
        partner = _partners(glyph, kind, tolerance=2) if kind else None
        program.append(f"SVTCA[{vector}]")
        # On-curve points move by rounded distances; off-curve ones by their exact scaled
        # distances from the same reference, keeping each curve's shape and its image.
        move = lambda i: "MDRP[00100]" if flags[i] & 1 else "MDRP[00000]"
        middle = [i for i in on if abs(2 * coordinates[i][axis] - center2) <= 2]
        if partner and middle:
            # A point on the axis (a tip, a notch) is put at a pixel's center, and each pair
            # the same distance either side of it, so a tip is one centered pixel.
            # Distances from it round to half pixels (RTHG), so edges fall on pixel
            # boundaries and a stem on the axis is a whole number of pixels around it.
            anchor = middle[0]
            program += ["RTHG[ ]"] + push(anchor) + ["MDAP[1]"]
            done = {anchor}
            for i in every:
                if i in done:
                    continue
                j = partner[i]
                if abs(2 * coordinates[i][axis] - center2) <= 2:
                    program += push(anchor) + ["SRP0[ ]"] + push(i) + ["ALIGNRP[ ]"]
                    done.add(i)
                    continue
                program += push(anchor) + ["SRP0[ ]"] + push(i) + [move(i)]
                if j != i:
                    program += push(j) + [move(j)]
                done |= {i, j}
            program.append("RTG[ ]")
        elif partner:
            low = min(on, key=lambda i: coordinates[i][axis])
            high = partner[low]
            program += push(low) + ["MDAP[1]"] + push(high) + ["MDRP[01100]"]
            done = {low, high}
            for i in every:
                if i in done or coordinates[i][axis] * 2 > center2:
                    continue
                j = partner[i]
                program += push(low) + ["SRP0[ ]"] + push(i) + [move(i)]
                program += push(high) + ["SRP0[ ]"] + push(j) + [move(j)]
                done |= {i, j}
        if partner and not middle:
            # A slanted edge between grid points can pass exactly through pixel centers,
            # which the rasterizer includes on one side and not the other; every point is
            # moved a 64th of a pixel toward the axis, so mirrored edges miss them alike.
            for i in every:
                v2 = 2 * coordinates[i][axis]
                if abs(v2 - center2) > 2:
                    program += ["PUSHW[ ] " + f"{i} {1 if v2 < center2 else -1}", "SHPIX[ ]"]
        if not partner:
            # In order along the axis, each distinct coordinate a rounded distance from the
            # one before, so equal spacings (the contents icon's lines) stay equal.
            groups = []
            for i in sorted(on, key=lambda i: coordinates[i][axis]):
                if groups and coordinates[i][axis] - coordinates[groups[-1][0]][axis] <= SYMMETRY_TOLERANCE:
                    groups[-1].append(i)
                else:
                    groups.append([i])
            for k, group in enumerate(groups):
                first = group[0]
                if k == 0:
                    program += push(first) + ["MDAP[1]"]
                else:
                    program += push(groups[k - 1][0]) + ["SRP0[ ]"] + push(first) + ["MDRP[00100]"]
                for i in group[1:]:
                    program += push(first) + ["SRP0[ ]"] + push(i) + ["ALIGNRP[ ]"]
            program.append(f"IUP[{vector}]")
    return program

# The back arrow, ↩: ←'s arrowhead and shaft (DejaVu Sans's), with an upright of the shaft's
# stroke rising from its right end, as Material's return icons have it: DejaVu's half-circle
# hook, ending straight above the shaft's end, thins to a sliver at menu sizes. One stroke
# weight throughout: the arrow is hinted as ← is (its point at a pixel's center, the rest
# mirrored about it by half-pixel distances); the shaft's hinted thickness is measured and
# stored, and the upright's left edge set exactly that far in from its right edge, which is
# the shaft's end; the upright's top is a rounded height above the shaft.
def draw_back_arrow(pen, units):
    points, onflags = [], []
    def contour(path):
        first = len(points)
        pen.moveTo(path[0])
        for p in path[1:]:
            pen.lineTo(p)
        pen.closePath()
        points.extend(path)
        onflags.extend([1] * len(path))
        return list(range(first, first + len(path)))
    tip, end = 100, 1599               # the arrowhead's point and the shaft's end
    bottom, top = 557, 727             # the shaft
    stroke = top - bottom
    rise = 1158                        # the upright's top
    arrow = contour([(tip, 642), (493, 1080), (613, 960), (380, top), (end, top),
                     (end, bottom), (380, bottom), (613, 324), (493, 204)])
    upright = contour([(end - stroke, bottom), (end - stroke, rise), (end, rise), (end, bottom)])
    on_curve = lambda i: 1
    program = []
    # y: the arrow about its point, as ←; the shaft's thickness stored; then the upright
    program.append("SVTCA[0]")
    shaft_bottom, shaft_top = arrow[5], arrow[4]
    program += ["RTHG[ ]"] + push(arrow[0]) + ["MDAP[1]"]
    for i in arrow[1:]:
        program += push(arrow[0]) + ["SRP0[ ]"] + push(i) + ["MDRP[00100]"]
    program.append("RTG[ ]")
    program += push(0, shaft_top, shaft_bottom) + ["MD[0]", "ABS[ ]", "WS[ ]"]   # storage 0
    program += push(shaft_bottom) + ["SRP0[ ]"] + push(upright[0], upright[3]) + ["ALIGNRP[ ]", "ALIGNRP[ ]"]
    program += push(shaft_top) + ["SRP0[ ]"] + push(upright[1]) + ["MDRP[00100]"]
    program += push(upright[1]) + ["SRP0[ ]"] + push(upright[2]) + ["ALIGNRP[ ]"]
    # x: the arrow chained from its tip; the upright's right edge on the shaft's end, its
    # left edge a rounded stroke in
    program.append("SVTCA[1]")
    # as ←: in order across, each distinct x a rounded distance from the one before
    groups = []
    for i in sorted(arrow, key=lambda i: points[i][0]):
        if groups and points[i][0] - points[groups[-1][0]][0] <= SYMMETRY_TOLERANCE:
            groups[-1].append(i)
        else:
            groups.append([i])
    for k, group in enumerate(groups):
        if k == 0:
            program += push(group[0]) + ["MDAP[1]"]
        else:
            program += push(groups[k - 1][0]) + ["SRP0[ ]"] + push(group[0]) + ["MDRP[00100]"]
        for i in group[1:]:
            program += push(group[0]) + ["SRP0[ ]"] + push(i) + ["ALIGNRP[ ]"]
    program += push(arrow[4]) + ["SRP0[ ]"] + push(upright[2], upright[3]) + ["ALIGNRP[ ]", "ALIGNRP[ ]"]
    # the upright's left edge the shaft's thickness in from its right (MSIRP: to distance d)
    program += push(upright[3]) + ["SRP0[ ]"] + push(upright[0], 0) + ["RS[ ]", "NEG[ ]", "MSIRP[0]"]
    program += push(upright[0]) + ["SRP0[ ]"] + push(upright[1]) + ["ALIGNRP[ ]"]
    return end + tip, program

# The USB trident, after Material Icons' (Apache License 2.0), in its coordinates, as separate
# pieces: a stem with an arrowhead, two arms, two equal disks (at the stem's foot and the left
# arm's end), and a square (at the right arm's end). The hints keep the disks the same pixels
# at every size and the trident mirrored about its axis: the foot disk's left and bottom
# edges are rounded to the grid and its width and height rounded; the stem, arrowhead, and
# arms (uprights too) are placed from the foot's edges, mirrored, the arrowhead's tip on the
# axis between them; the left disk and the square each a rounded distance from its upright's
# outer edge, the disk with the foot's size; and each piece's points as mirror pairs from
# its own edges.
TRIDENT = dict(axis=780, foot=-53, arms=981, spread=469, radius=207, square=187, stem=92,
               bar=(418, 607), upright=95, arrow=(1355, 1734, 282))

def mirrored_placement(indices, points, axis, low, high, on_curve):
    """Hint points mirrored about the middle of low and high (already placed): each from
    the nearer of the two, on-curve points by rounded distances, off-curve ones exactly,
    and points on the middle interpolated between them."""
    mid2 = points[low][axis] + points[high][axis]
    program = []
    for i in indices:
        if i in (low, high):
            continue
        v2 = 2 * points[i][axis]
        if abs(v2 - mid2) <= 1:
            program += push(low) + ["SRP1[ ]"] + push(high) + ["SRP2[ ]"] + push(i) + ["IP[ ]"]
            continue
        origin = low if v2 < mid2 else high
        program += push(origin) + ["SRP0[ ]"] + push(i) + ["MDRP[00100]" if on_curve(i) else "MDRP[00000]"]
    return program

# The Bluetooth rune, drawn as the mark is: one continuous line of even width, with miter
# joins and projecting caps. It runs from the upper arm's end down through the middle to
# the lower triangle's corner, to the stem's foot, up the stem, out to the upper triangle's
# corner, and back down through the middle to the lower arm's end; both arms cross the stem
# at its middle. It is laid out on the 14-pixel grid: a stroke a pixel wide, each point of
# its centerline on a pixel's center, so the stem and the 45-degree strokes each cover a
# pixel a row; triangles of three pixels a side, so each keeps a counter; and arms reaching
# three pixels past the stem. Its middle, where the arms cross, is at "center" ems, the
# middle of Vera's capitals, where the other icons are centered. Its hints lay it out so at
# every size: the stroke, the triangles' side, and the arms' reach rounded to whole pixels
# (the stroke at least one); the middle on a pixel's center and the stem on the grid; and
# every point placed from the stem's top-left corner by its design's multiples of the
# three, so the line stays even and the joins mitered.
RUNE = dict(pixels=14, stroke=1.0, stem=4.5, center=0.36, d=3, arm=3, right=1.0)
RUNE_STORAGE = {"d": 4, "a": 5, "s": 6}   # storage the rune's hints use for the three


def draw_bluetooth_rune(pen, units):
    import math
    r = RUNE
    unit = units / r["pixels"]
    c, d, a, w = r["stem"], r["d"], r["arm"], r["stroke"]
    top = r["center"] * r["pixels"] + 2 * d
    # Each point symbolically: per axis, multiples of d, a, and the stroke from the stem's
    # centerline (x) or top (y).
    anchors = [((0, -1), (-2, 1)),    # the upper arm's end
               ((1, 0), (-3, 0)),     # the lower triangle's corner
               ((0, 0), (-4, 0)),     # the stem's foot
               ((0, 0), (0, 0)),      # the stem's top
               ((1, 0), (-1, 0)),     # the upper triangle's corner
               ((0, -1), (-2, -1))]   # the lower arm's end
    def value(axis, sym):
        kd, ka, ks = sym
        return (c if axis == 0 else top) + kd * d + ka * a + ks * w
    def center(i):
        (xd, xa), (yd, ya) = anchors[i]
        return (c + xd * d + xa * a, top + yd * d + ya * a)
    emitted = []   # (x symbol, y symbol) of each point, in order
    def polygon(corners):
        # corners: (anchor index, offset x, offset y in strokes)
        pts = [(value(0, (anchors[i][0][0], anchors[i][0][1], ox)), value(1, (anchors[i][1][0], anchors[i][1][1], oy)))
               for i, ox, oy in corners]
        area = sum(pts[k][0] * pts[k - 1][1] - pts[k - 1][0] * pts[k][1] for k in range(len(pts)))
        if area < 0:   # clockwise: TrueType fills to the right of the path
            corners, pts = corners[::-1], pts[::-1]
        pen.moveTo((round(pts[0][0] * unit), round(pts[0][1] * unit)))
        for x, y in pts[1:]:
            pen.lineTo((round(x * unit), round(y * unit)))
        pen.closePath()
        for i, ox, oy in corners:
            emitted.append(((anchors[i][0][0], anchors[i][0][1], ox), (anchors[i][1][0], anchors[i][1][1], oy)))
    def direction(i, j):
        (x0, y0), (x1, y1) = center(i), center(j)
        n = math.hypot(x1 - x0, y1 - y0)
        return (x1 - x0) / n, (y1 - y0) / n
    half = w / 2
    last = len(anchors) - 2
    # Each segment a rectangle, the first and last carried past their ends by half the
    # stroke (projecting caps); each join filled out to its miter. The pieces overlap, and
    # TrueType's nonzero fill joins them.
    for i in range(last + 1):
        ux, uy = direction(i, i + 1)
        nx, ny = -uy * half, ux * half
        sa = half if i == 0 else 0
        sb = half if i == last else 0
        polygon([(i, -ux * sa + nx, -uy * sa + ny), (i + 1, ux * sb + nx, uy * sb + ny),
                 (i + 1, ux * sb - nx, uy * sb - ny), (i, -ux * sa - nx, -uy * sa - ny)])
    for i in range(1, last + 1):
        u1, u2 = direction(i - 1, i), direction(i, i + 1)
        side = -1 if u1[0] * u2[1] - u1[1] * u2[0] > 0 else 1   # the turn's outer side
        n1 = (-u1[1] * half * side, u1[0] * half * side)
        n2 = (-u2[1] * half * side, u2[0] * half * side)
        det = -u1[0] * u2[1] + u1[1] * u2[0]
        t = (-(n2[0] - n1[0]) * u2[1] + (n2[1] - n1[1]) * u2[0]) / det
        m = (n1[0] + u1[0] * t, n1[1] + u1[1] * t)
        polygon([(i, 0, 0), (i, *n1), (i, *m), (i, *n2)])
    advance = (1, 0, half * math.sqrt(2) + r["right"])
    # Hints: d, a, and the stroke in pixels, rounded, stored; the stem's top-left corner
    # rounded, x to the grid and y to a pixel's center (the top row's); every other point,
    # and the advance, from it.
    st = RUNE_STORAGE
    # Dropout control without stubs: the miters at the stem's ends are slivers past the
    # pixels' centers, which the font's dropout control (SCANTYPE 4, stubs kept) fills a
    # pixel for, a row above and below the mark.
    program = push(5) + ["SCANTYPE[ ]", "SVTCA[1]"]
    for name, size in (("d", d), ("a", a), ("s", w)):
        program += push(st[name]) + ["MPPEM[ ]"] + push(4096) + ["MUL[ ]"] + push(round(size * 64)) + ["MUL[ ]"]
        program += push(r["pixels"] * 64) + ["DIV[ ]", "ROUND[00]"] + push(64) + ["MAX[ ]", "WS[ ]"]
    corner = next(k for k, (sx, sy) in enumerate(emitted) if sx == (0, 0, -half) and sy == (0, 0, 0))
    points = len(emitted)
    def place(axis, ref, sym):
        out = []
        terms = [(sym[0] - ref[0], st["d"]), (sym[1] - ref[1], st["a"]), ((sym[2] - ref[2]) / w, st["s"])]
        out += push(0)
        for coef, slot in terms:
            if abs(coef) > 1e-9:
                out += push(round(coef * 64), slot) + ["RS[ ]", "MUL[ ]", "ADD[ ]"]
        return out
    for axis in (0, 1):
        if axis == 0:   # the stem's left edge on the grid
            program += ["SVTCA[1]", "RTG[ ]"] + push(corner) + ["MDAP[1]"]
        else:           # the middle at a pixel's center, the stem's top two sides above it
            program += ["SVTCA[0]", "RTHG[ ]"] + push(corner) + ["MPPEM[ ]"] + push(4096) + ["MUL[ ]"]
            program += push(round(r["center"] * 64)) + ["MUL[ ]", "ROUND[00]", "RTG[ ]"]
            program += push(128, st["d"]) + ["RS[ ]", "MUL[ ]", "ADD[ ]", "SCFS[ ]"]
        ref = emitted[corner][axis]
        for k, sym in enumerate(emitted):
            if k == corner:
                continue
            program += push(corner) + ["SRP0[ ]"] + push(k) + place(axis, ref, sym[axis]) + ["MSIRP[0]"]
        if axis == 0:   # the advance: the right phantom point
            program += push(corner) + ["SRP0[ ]"] + push(points + 1) + place(0, ref, advance) + ["MSIRP[0]"]
    return value(0, advance) * unit, program


def draw_usb_trident(pen, units):
    import math
    t = TRIDENT
    ax, r = t["axis"], t["radius"]
    points, onflags = [], []
    def contour(path):
        """path: [(x, y, on), ...], clockwise"""
        first = len(points)
        x, y, _ = path[0]
        pen.moveTo((x, y))
        k = 1
        while k < len(path):
            x, y, on = path[k]
            if on:
                pen.lineTo((x, y)); k += 1
            else:
                nx, ny, _ = path[k + 1] if k + 1 < len(path) else path[0]
                pen.qCurveTo((x, y), (nx, ny)); k += 2
        pen.closePath()
        points.extend((x, y) for x, y, _ in path)
        onflags.extend(on for _, _, on in path)
        return list(range(first, first + len(path)))
    def rect(x0, y0, x1, y1):
        return contour([(x0, y0, 1), (x0, y1, 1), (x1, y1, 1), (x1, y0, 1)])
    def disk(cx, cy):
        # eight quadratic arcs, on-curve points every 45 degrees, clockwise from the top
        path = []
        for k in range(8):
            a = math.pi / 2 - k * math.pi / 4
            path.append((round(cx + r * math.cos(a)), round(cy + r * math.sin(a)), 1))
            b = a - math.pi / 8
            q = r / math.cos(math.pi / 8)
            path.append((round(cx + q * math.cos(b)), round(cy + q * math.sin(b)), 0))
        return contour(path)
    left, right = ax - t["spread"], ax + t["spread"]
    b0, b1 = t["bar"]
    u = t["upright"]
    base, tip, half = t["arrow"]
    stem = rect(ax - t["stem"], t["foot"], ax + t["stem"], base)
    arrow = contour([(ax - half, base, 1), (ax, tip, 1), (ax + half, base, 1)])
    bars = rect(left - u, b0, ax, b1) + rect(ax, b0, right + u, b1)
    left_up = rect(left - u, b0, left + u, t["arms"])
    right_up = rect(right - u, b0, right + u, t["arms"])
    foot, left_d = disk(ax, t["foot"]), disk(left, t["arms"])
    sq = t["square"]
    right_d = rect(right - sq, t["arms"] - sq, right + sq, t["arms"] + sq)   # (x0,y0) (x0,y1) (x1,y1) (x1,y0)
    on_curve = lambda i: onflags[i]
    on = lambda ring: [i for k, i in enumerate(ring) if k % 2 == 0]
    off = lambda ring: [i for k, i in enumerate(ring) if k % 2 == 1]
    # each ring's on-curve points: [top, upper right, right, lower right, bottom, lower left, left, upper left]
    edge = lambda ring, k: ring[2 * k]
    sq0, sq1, sq2, sq3 = right_d          # the square: (x0,y0) (x0,y1) (x1,y1) (x1,y0)
    program = []
    # x: the axis at the arrowhead's tip, at a pixel's center; the stem, arrowhead, bars,
    # uprights' outer edges, and the foot disk mirrored about it by half-pixel distances, so a
    # stem of any width centers (the foot disk by its two edges, its other points from them,
# as the arm's disk's are, so the two are the same pixels); the stem's width stored (storage 1); each upright's inner
    # edge the stem's width in from its outer one; the foot disk's width stored (storage 2);
    # the left disk from its upright's outer edge with the foot's width, the square from its
    # upright's outer edge with a rounded width; each piece's points mirrored from its edges.
    tip_point = arrow[1]
    program += ["SVTCA[1]", "RTHG[ ]"] + push(tip_point) + ["MDAP[1]"]
    outer = [left_up[0], left_up[1], right_up[2], right_up[3]]
    f_lo, f_hi = edge(foot, 6), edge(foot, 2)
    for i in stem + arrow + bars + outer + [f_lo, f_hi]:
        if i == tip_point:
            continue
        program += push(tip_point) + ["SRP0[ ]"] + push(i) + ["MDRP[00100]" if on_curve(i) else "MDRP[00000]"]
    program.append("RTG[ ]")
    program += push(1, stem[3], stem[0]) + ["MD[0]", "ABS[ ]", "WS[ ]"]
    for out, ins, sign in ((left_up[0], (left_up[2], left_up[3]), ""), (right_up[3], (right_up[0], right_up[1]), "NEG[ ]")):
        for i in ins:
            program += push(out) + ["SRP0[ ]"] + push(i, 1) + ["RS[ ]"] + ([sign] if sign else []) + ["MSIRP[0]"]
    program += push(2, f_hi, f_lo) + ["MD[0]", "ABS[ ]", "WS[ ]"]
    program += mirrored_placement(foot, points, 0, f_lo, f_hi, on_curve)
    l_lo, l_hi = edge(left_d, 6), edge(left_d, 2)
    program += push(left_up[0]) + ["SRP0[ ]"] + push(l_lo) + ["MDRP[10100]"]
    program += push(l_hi, 2) + ["RS[ ]", "MSIRP[0]"]
    program += push(right_up[3]) + ["SRP0[ ]"] + push(sq3) + ["MDRP[10100]"] + push(sq0) + ["MDRP[01100]"]
    program += push(sq3) + ["SRP0[ ]"] + push(sq2) + ["ALIGNRP[ ]"] + push(sq0) + ["SRP0[ ]"] + push(sq1) + ["ALIGNRP[ ]"]
    program += mirrored_placement(left_d, points, 0, l_lo, l_hi, on_curve)
    # y: the foot disk's bottom rounded and its height rounded, stored (storage 3); the arm
    # disk's bottom a rounded distance above with the foot's height; the square from the
    # arm disk's center height; the stem, arrowhead, and bars from the foot's bottom, each
    # bar's top the stem's width above its bottom; the uprights from the bars to the arms
    program.append("SVTCA[0]")
    f_lo, f_hi = edge(foot, 4), edge(foot, 0)
    program += push(f_lo) + ["MDAP[1]"] + push(f_hi) + ["MDRP[01100]"]
    program += push(3, f_hi, f_lo) + ["MD[0]", "ABS[ ]", "WS[ ]"]
    program += mirrored_placement(foot, points, 1, f_lo, f_hi, on_curve)
    l_lo, l_hi = edge(left_d, 4), edge(left_d, 0)
    program += push(f_lo) + ["SRP0[ ]"] + push(l_lo) + ["MDRP[10100]"]
    program += push(l_hi, 3) + ["RS[ ]", "MSIRP[0]"]
    program += mirrored_placement(left_d, points, 1, l_lo, l_hi, on_curve)
    for i in stem + arrow:
        program += push(f_lo) + ["SRP0[ ]"] + push(i) + ["MDRP[00100]"]
    bar_bottoms = [bars[0], bars[3], bars[4], bars[7]]
    bar_tops = [bars[1], bars[2], bars[5], bars[6]]
    for b in bar_bottoms:
        program += push(f_lo) + ["SRP0[ ]"] + push(b) + ["MDRP[00100]"]
    for b, t_ in zip(bar_bottoms, bar_tops):
        program += push(b) + ["SRP0[ ]"] + push(t_, 1) + ["RS[ ]", "MSIRP[0]"]
    for up in (left_up, right_up):          # (x0,y0) (x0,y1) (x1,y1) (x1,y0)
        program += push(bar_bottoms[0]) + ["SRP0[ ]"] + push(up[0], up[3]) + ["ALIGNRP[ ]", "ALIGNRP[ ]"]
        program += push(l_lo) + ["SRP1[ ]"] + push(l_hi) + ["SRP2[ ]"] + push(up[1], up[2]) + ["IP[ ]", "IP[ ]"]
    # the square, centered on the arm disk's center height, a rounded size
    program += push(l_lo) + ["SRP1[ ]"] + push(l_hi) + ["SRP2[ ]"] + push(sq0) + ["IP[ ]"]
    program += push(sq0) + ["SRP0[ ]"] + push(sq1) + ["MDRP[01100]"]
    program += push(sq0) + ["SRP0[ ]"] + push(sq3) + ["ALIGNRP[ ]"] + push(sq1) + ["SRP0[ ]"] + push(sq2) + ["ALIGNRP[ ]"]
    return max(x for x, _ in points) + 102, program

def build_icons(sources, output):
    """Assemble ICONS into one TrueType font, scaled to UNITS_PER_EM."""
    from fontTools.fontBuilder import FontBuilder
    from fontTools.misc.transform import Transform
    from fontTools.pens.boundsPen import BoundsPen
    from fontTools.pens.cu2quPen import Cu2QuPen
    from fontTools.pens.recordingPen import DecomposingRecordingPen
    from fontTools.pens.transformPen import TransformPen
    from fontTools.pens.ttGlyphPen import TTGlyphPen
    from fontTools.ttLib import TTFont

    fonts = {key: TTFont(path) for key, path in sources.items()}
    order, glyphs, metrics, mapping = [".notdef"], {}, {}, {}
    glyphs[".notdef"] = TTGlyphPen(None).glyph()
    metrics[".notdef"] = (UNITS_PER_EM // 2, 0)
    reference = fonts["dejavu-sans"]["hhea"]
    composites = []
    for target, key, source, degrees, *fit in ICONS:
        if key == "composite":
            # Components keep their own hints, offset by whole pixels: placed side by side,
            # each overlapping the last by a 32nd of an em, so ⇅'s arrowheads meet.
            composites.append((target, source))
            name = f"u{target:04X}"
            order.append(name)
            mapping[target] = name
            continue
        if key == "drawn":
            from fontTools.ttLib.tables import ttProgram
            pen = TTGlyphPen(None)
            advance, instructions = globals()["draw_" + source](pen, UNITS_PER_EM)
            name = f"u{target:04X}"
            order.append(name)
            glyph = pen.glyph()
            glyph.recalcBounds(None)
            glyph.program = ttProgram.Program()
            glyph.program.fromAssembly(instructions)
            glyphs[name] = glyph
            # FreeType puts a glyph's leftmost point at its left side bearing.
            metrics[name] = (round(advance), glyph.xMin)
            mapping[target] = name
            continue
        zoom, center = fit or (1, None)
        font = fonts[key]
        glyph_set = font.getGlyphSet()
        name = font.getBestCmap()[source]
        scale = UNITS_PER_EM / font["head"].unitsPerEm
        advance, lsb = font["hmtx"][name]
        outline = DecomposingRecordingPen(glyph_set)  # composites, such as ⇅, as outlines
        glyph_set[name].draw(outline)
        bounds = BoundsPen(glyph_set)
        glyph_set[name].draw(bounds)
        x0, y0, x1, y1 = bounds.bounds
        # Rotate about the glyph's center, then keep its left side bearing and its height
        # above the baseline, so a rotated chevron sits where the original did.
        cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
        turn = Transform().translate(cx, cy).rotate(degrees * 3.141592653589793 / 180).translate(-cx, -cy)
        moved = BoundsPen(None)
        outline.replay(TransformPen(moved, turn))
        mx0, my0, mx1, my1 = moved.bounds
        if center is None:
            place = Transform().scale(scale).translate(lsb - mx0, cy - (my0 + my1) / 2).transform(turn)
        else:
            # Enlarged, centered at that height, with a twentieth of an em on each side
            units = font["head"].unitsPerEm
            lsb = units / 20 / zoom
            place = (Transform().scale(scale * zoom)
                     .translate(lsb - mx0, center * units / zoom - (my0 + my1) / 2).transform(turn))
        pen = TTGlyphPen(None)
        outline.replay(TransformPen(Cu2QuPen(pen, max_err=1, reverse_direction=False), place))
        glyph_name = f"u{target:04X}"
        order.append(glyph_name)
        glyph = pen.glyph()
        from fontTools.ttLib.tables import ttProgram
        symmetrize(glyph, SYMMETRY.get(target, ""), f"U+{target:04X}")
        glyph.program = ttProgram.Program()
        glyph.program.fromAssembly(symmetric_program(glyph, SYMMETRY.get(target, "")))
        glyphs[glyph_name] = glyph
        if center is not None:
            width = (mx1 - mx0) + 2 * lsb
            metrics[glyph_name] = (round(width * scale * zoom), round(lsb * scale * zoom))
        else:
            width = advance if degrees == 0 else (mx1 - mx0) + 2 * lsb
            metrics[glyph_name] = (round(width * scale), round(lsb * scale))
        if SYMMETRY.get(target):
            # Made symmetric (and perhaps wider): margins from the final outline, equal on
            # both sides, as FreeType puts the leftmost point at the left side bearing.
            glyph.recalcBounds(None)
            margin = metrics[glyph_name][1]
            metrics[glyph_name] = (glyph.xMax - glyph.xMin + 2 * margin, glyph.xMin)
            if glyph.xMin != margin:
                # move the outline so its leftmost point is at the margin
                from fontTools.ttLib.tables._g_l_y_f import GlyphCoordinates
                shift = margin - glyph.xMin
                glyph.coordinates = GlyphCoordinates([(x + shift, y) for x, y in glyph.coordinates])
                glyph.recalcBounds(None)
                metrics[glyph_name] = (glyph.xMax - glyph.xMin + 2 * margin, glyph.xMin)
        mapping[target] = glyph_name
    from fontTools.ttLib.tables._g_l_y_f import Glyph, GlyphComponent
    for target, parts in composites:
        name = f"u{target:04X}"
        glyph = Glyph()
        glyph.numberOfContours = -1
        glyph.components = []
        x = metrics[f"u{parts[0][0]:04X}"][1]   # the first part's left margin
        right = 0
        for part, _ in parts:
            pname = f"u{part:04X}"
            part_glyph = glyphs[pname]
            part_glyph.recalcBounds(None)
            component = GlyphComponent()
            component.glyphName = pname
            component.x = x - part_glyph.xMin
            component.y = 0
            component.flags = 0x0004  # ROUND_XY_TO_GRID
            glyph.components.append(component)
            right = x + part_glyph.xMax - part_glyph.xMin
            x = right - UNITS_PER_EM // 32
        glyphs[name] = glyph
        margin = metrics[f"u{parts[0][0]:04X}"][1]
        metrics[name] = (right + margin, margin)
    builder = FontBuilder(UNITS_PER_EM, isTTF=True)
    builder.setupGlyphOrder(order)
    builder.setupCharacterMap(mapping)
    builder.setupGlyf(glyphs)
    builder.setupHorizontalMetrics(metrics)
    ascent = round(reference.ascent * UNITS_PER_EM / fonts["dejavu-sans"]["head"].unitsPerEm)
    descent = round(reference.descent * UNITS_PER_EM / fonts["dejavu-sans"]["head"].unitsPerEm)
    builder.setupHorizontalHeader(ascent=ascent, descent=descent)
    builder.setupNameTable({"familyName": "Diptyx Icons", "styleName": "Regular",
                            "copyright": "Glyphs from " + ICON_SOURCES})
    builder.setupOS2(sTypoAscender=ascent, sTypoDescender=descent, usWinAscent=ascent, usWinDescent=-descent)
    builder.setupPost()
    # The glyphs' hints: the drawn ones' control values, and what the instructions need.
    from fontTools.ttLib import newTable
    from fontTools.ttLib.tables import ttProgram
    font = builder.font
    cvt = newTable("cvt ")
    from array import array
    cvt.values = array("h", dog_ear_cvt(UNITS_PER_EM))
    font["cvt "] = cvt
    maxp = font["maxp"]
    maxp.maxStackElements = max(maxp.maxStackElements, 32)
    maxp.maxSizeOfInstructions = max(len(g.program.getBytecode()) for g in glyphs.values()
                                     if hasattr(g, "program") and g.program)
    maxp.maxZones = 1
    maxp.maxStorage = max(maxp.maxStorage, 8)   # strokes and sizes the drawn glyphs store
    font["head"].flags |= 1 << 3  # integer pixel sizes, as hinting expects
    # Dropout control at every size, so thin diagonals keep their pixels (more than 7 bytes,
    # which also keeps FreeType from autohinting the font in place of these hints).
    prep = newTable("prep")
    prep.program = ttProgram.Program()
    prep.program.fromAssembly(["PUSHW[ ] 511", "SCANCTRL[ ]", "PUSHB[ ] 4", "SCANTYPE[ ]", "PUSHB[ ] 64", "SMD[ ]"])
    font["prep"] = prep
    stamp(font)
    builder.save(output)
    print(f"{os.path.basename(output)}: {len(ICONS)} icons")


def stamp(font):
    """With SOURCE_DATE_EPOCH set, as for a reproducible build, the font's times are that time
    rather than now."""
    epoch = os.environ.get("SOURCE_DATE_EPOCH")
    if epoch:
        from fontTools.misc.timeTools import epoch_diff
        font["head"].created = font["head"].modified = int(epoch) - epoch_diff
        font.recalcTimestamp = False
    return font


def read_hex(path):
    """Read a Unifont .hex file: one glyph per line, CODEPOINT:BITMAP, 16 rows of 1 or 2 bytes."""
    import gzip
    glyphs = {}
    with (gzip.open if path.endswith(".gz") else open)(path, "rt") as source:
        for line in source:
            codepoint, _, bits = line.strip().partition(":")
            if bits:
                glyphs[int(codepoint, 16)] = bytes.fromhex(bits)
    return glyphs


def build_unifont(glyphs, output, family):
    """Build a bitmap-only OpenType font with one 16-pixel strike, laid out on Unifont's
    cell: an advance of 8 or 16 pixels, and the baseline 2 pixels above the bottom. Each
    bitmap is the whole 8 or 16 by 16 cell (EBDT image format 5, its metrics in the index),
    and the index is a range for each run of glyphs of one width (EBLC index format 2): a
    few hundred ranges, about 14 KB. FreeType holds a font's index whole while the font is
    open; with an offset for each glyph (format 1) it was about 230 KB for the full Unifont,
    left for good wherever free memory was when a book first needed it."""
    from fontTools.fontBuilder import FontBuilder
    from fontTools.ttLib import newTable
    from fontTools.ttLib.tables import E_B_D_T_, E_B_L_C_
    from fontTools.ttLib.tables.BitmapGlyphMetrics import BigGlyphMetrics

    upem, ascent, descent = 1024, 14, 2
    unit = upem // 16
    codepoints = sorted(glyphs)
    order = [".notdef"] + [glyph_name(c) for c in codepoints]
    builder = FontBuilder(upem, isTTF=True)
    builder.setupGlyphOrder(order)
    builder.setupCharacterMap({c: glyph_name(c) for c in codepoints})
    widths = {".notdef": 8, **{glyph_name(c): len(glyphs[c]) // 2 for c in codepoints}}
    builder.setupHorizontalMetrics({name: (width * unit, 0) for name, width in widths.items()})
    builder.setupHorizontalHeader(ascent=ascent * unit, descent=-descent * unit)
    builder.setupNameTable({"familyName": family, "styleName": "Regular",
                            "copyright": "GNU Unifont: SIL Open Font License 1.1, or GNU GPL 2 or later with the font embedding exception"})
    builder.setupOS2(sTypoAscender=ascent * unit, sTypoDescender=-descent * unit,
                     usWinAscent=ascent * unit, usWinDescent=descent * unit, fsSelection=1 << 6)
    builder.setupPost()
    builder.setupMaxp()
    font = builder.font
    font["maxp"].tableVersion = 0x00005000  # no outlines

    bitmaps = {}
    for name in order:
        bits = glyphs[int(name[3:] if name.startswith("uni") else name[1:], 16)] if name != ".notdef" else bytes(16)
        bitmap = E_B_D_T_.ebdt_bitmap_format_5(None, None)
        del bitmap.data
        bitmap.imageData = bytes(bits)  # 16 rows of 1 or 2 bytes: bit-aligned and byte-aligned alike
        bitmaps[name] = bitmap
    ebdt = newTable("EBDT")
    ebdt.version = 2.0
    ebdt.strikeData = [bitmaps]
    font["EBDT"] = ebdt

    line = E_B_L_C_.SbitLineMetrics()
    for field, value in (("ascender", ascent), ("descender", -descent), ("widthMax", 16), ("caretSlopeNumerator", 0),
                         ("caretSlopeDenominator", 0), ("caretOffset", 0), ("minOriginSB", 0), ("minAdvanceSB", 0),
                         ("maxBeforeBL", ascent), ("minAfterBL", -descent), ("pad1", 0), ("pad2", 0)):
        setattr(line, field, value)
    strike = E_B_L_C_.Strike()
    size = strike.bitmapSizeTable
    size.hori = size.vert = line
    size.colorRef, size.ppemX, size.ppemY, size.bitDepth, size.flags = 0, 16, 16, 1, 1
    # A range of the index for each run of consecutive glyphs of one width.
    runs = []
    for name in order:
        if runs and widths[runs[-1][-1]] == widths[name]:
            runs[-1].append(name)
        else:
            runs.append([name])
    strike.indexSubTables = []
    for run in runs:
        width = widths[run[0]]
        index = E_B_L_C_.eblc_index_sub_table_2(None, None)
        index.indexFormat, index.imageFormat, index.names = 2, 5, run
        index.imageSize = width // 8 * 16
        metrics = BigGlyphMetrics()
        metrics.height, metrics.width = 16, width
        metrics.horiBearingX, metrics.horiBearingY, metrics.horiAdvance = 0, ascent, width
        metrics.vertBearingX, metrics.vertBearingY, metrics.vertAdvance = 0, 0, 16
        index.metrics = metrics
        strike.indexSubTables.append(index)
    eblc = newTable("EBLC")
    eblc.version = 2.0
    eblc.strikes = [strike]
    font["EBLC"] = eblc
    stamp(font).save(output)
    print(f"{os.path.basename(output)}: {len(codepoints)} glyphs, {os.path.getsize(output)} bytes")


def glyph_name(codepoint):
    return f"uni{codepoint:04X}" if codepoint <= 0xFFFF else f"u{codepoint:05X}"


def parse_ranges(text):
    codepoints = set()
    for part in text.split(","):
        low, _, high = part.replace("U+", "").partition("-")
        codepoints.update(range(int(low, 16), int(high or low, 16) + 1))
    return codepoints


def generate(args):
    # Each font is built from the sources given for it, and the others are left as they are.
    if args.vera:
        for name in TEXT_FONTS + BOOK_FONTS:
            shutil.copyfile(os.path.join(args.vera, name), os.path.join(FONTS, name))
    if args.font:
        build_icons(dict(font.split("=", 1) for font in args.font), os.path.join(FONTS, ICON_FONT))
    if not args.unifont:
        return check()
    # The Unifont subset covers what the text and icon fonts do not.
    covered = cmap(os.path.join(FONTS, TEXT_FONTS[0])) | cmap(os.path.join(FONTS, ICON_FONT))
    missing = set(used_codepoints()) - covered
    # A release's files are versioned and compressed (unifont-18.0.02.hex.gz); a distribution
    # may install them otherwise (unifont.hex).
    def hex_file(name):
        patterns = [f"{name}-[0-9]*.hex.gz", f"{name}-[0-9]*.hex", f"{name}.hex.gz", f"{name}.hex"]
        # Debian keeps the planes above the first in unifont_all.hex, with the first again.
        if name == "unifont_upper":
            patterns += ["unifont_all.hex.gz", "unifont_all.hex"]
        for pattern in patterns:
            found = sorted(glob.glob(os.path.join(args.unifont, pattern)))
            if found:
                return found[-1]
        sys.exit(f"no {name} .hex file in {args.unifont}")
    base = read_hex(hex_file("unifont"))
    upper_path = hex_file("unifont_upper")
    upper = read_hex(upper_path)
    if "unifont_all" in os.path.basename(upper_path):
        # Debian's unifont_all.hex repeats the first plane and adds the ConScript registry's
        # private use glyphs, past a font's 65535: take the planes above the first without
        # the private use ones, as Unifoundry's unifont_upper has them.
        upper = {c: bits for c, bits in upper.items() if 0xFFFF < c < 0xF0000}
    everything = {**upper, **base}  # the first plane from unifont.hex, if the upper file repeats it
    wanted = parse_ranges(UNIFONT_RANGES) | missing
    build_unifont({c: bits for c, bits in everything.items() if c in wanted}, os.path.join(FONTS, UNIFONT_BASE), "Unifont")
    if args.card:
        build_unifont(base, os.path.join(args.card, "unifont.otb"), "Unifont")
        build_unifont(upper, os.path.join(args.card, "unifont_upper.otb"), "Unifont Upper")
    return check()


def check():
    try:
        # Unifont's bitmaps are the fallback for book text; what the interface draws itself
        # should be in the outline text and icon fonts.
        covered = set()
        for name in TEXT_FONTS + [ICON_FONT]:
            path = os.path.join(FONTS, name)
            if os.path.exists(path):
                covered |= cmap(path)
    except ImportError:
        print("make_ui_fonts.py: fontTools is not installed; not checking interface glyphs")
        return 0
    # Format characters (the bidirectional isolates around a title put into a label) are
    # read, not drawn.
    import unicodedata
    missing = {u: where for u, where in used_codepoints().items()
               if u not in covered and unicodedata.category(chr(u)) != "Cf"}
    for u, where in sorted(missing.items()):
        print(f"{where}: U+{u:04X} ({chr(u)}) is in no interface text or icon font; add it to ICONS and run make_ui_fonts.py")
    return 1 if missing else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true", help="check coverage instead of generating")
    parser.add_argument("--vera", help="directory holding Vera.ttf, VeraBd.ttf, VeraIt.ttf, and VeraBI.ttf")
    parser.add_argument("--font", action="append", default=[], metavar="NAME=PATH",
                        help="a source font for ICONS")
    parser.add_argument("--unifont", help="directory holding unifont and unifont_upper .hex.gz files")
    parser.add_argument("--card", help="also build the complete Unifont .otb files into this directory")
    args = parser.parse_args()
    if args.check:
        return check()
    needed = {icon[1] for icon in ICONS} - {font.split("=", 1)[0] for font in args.font} - {"drawn", "composite"}
    if args.font and needed:
        parser.error("building ui-icons.ttf needs --font for " + ", ".join(sorted(needed)))
    if not (args.vera or args.font or args.unifont):
        parser.error("give --vera, --font, or --unifont for the fonts to build")
    return generate(args)


if __name__ == "__main__":
    sys.exit(main())
