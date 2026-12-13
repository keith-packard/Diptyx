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

"""Convert YAFF bitmap fonts to bitmap-only OpenType (.otb) files that FreeType loads.

Each YAFF file holds one size of one face. The sizes of a face are merged into one .otb
file with a bitmap strike per size. A strike's size (its pixels per em) is measured from
its glyphs, from the top of "d" to the bottom of "p", which is close to one em in most
designs. The declared point sizes are nominal, and the line heights of different sizes
coincide. When two sizes of a face measure the same, the narrower one becomes a face of
"<family> Condensed" (Monaco 6x16 beside Monaco 7x16). Kerning is dropped, since the
reader does not use it and the sfnt kern table cannot hold the fractional values some of
these fonts have. A family whose name ends in "Bold" (Espy Sans Bold) becomes the bold
face of the base family (Espy Sans), with the bold style flags set, so the reader uses it
for bold text. Every glyph of every strike is compared with
its original: the same pixels, advance, and position relative to the baseline.

    convert_yaff_fonts.py OUTPUT_DIR FONT.yaff...

It needs monobit and fontTools.
"""

import collections
import os
import subprocess
import sys
import tempfile

from fontTools.ttLib import TTFont
import monobit

MONOBIT = os.path.join(os.path.dirname(sys.executable), "monobit-convert")


def face_of(source):
    """Return the family, with any Bold suffix removed, and whether the face is bold."""
    family = monobit.load(source)[0].family
    bold = family.endswith(" Bold")
    return (family[:-len(" Bold")] if bold else family), bold


def without_kerning(source, copy):
    """Copy a YAFF file without its right-kerning and left-kerning entries."""
    with open(source, encoding="utf-8") as infile, open(copy, "w", encoding="utf-8") as outfile:
        skipping = None
        for line in infile:
            indent = len(line) - len(line.lstrip())
            if skipping is not None and line.strip() and indent > skipping:
                continue
            skipping = None
            if line.strip().startswith(("right-kerning:", "left-kerning:")):
                skipping = indent
                continue
            outfile.write(line)


def convert(source, output, family, bold):
    """Convert one YAFF file to a single-strike .otb file."""
    copy = output + ".yaff"
    without_kerning(source, copy)
    command = [MONOBIT, copy, "set", f"-family={family}"] + (["-weight=bold"] if bold else [])
    subprocess.run(command + ["to", output], check=True, capture_output=True)


def glyph_name(codepoint):
    return f"uni{codepoint:04X}" if codepoint <= 0xFFFF else f"u{codepoint:05X}"


def merge(single, sizes, output, bold):
    """Merge single-strike .otb files into one with all their strikes, renumbering the
    glyphs into one Unicode-ordered list. A strike lacking a character skips it."""
    fonts = [TTFont(path) for path in single]
    cmaps = [font.getBestCmap() for font in fonts]
    codepoints = sorted(set().union(*cmaps))
    order = [".notdef"] + [glyph_name(c) for c in codepoints]
    base = fonts[0]
    advances = {}
    strikes, strike_data = [], []
    for font, cmap, pixels in zip(fonts, cmaps, sizes):
        rename = {old: glyph_name(c) for c, old in cmap.items()}
        rename[".notdef"] = ".notdef"
        for old, new in rename.items():
            advances.setdefault(new, font["hmtx"][old])
        strike = font["EBLC"].strikes[0]
        strike.bitmapSizeTable.ppemX = strike.bitmapSizeTable.ppemY = pixels
        data = font["EBDT"].strikeData[0]
        gid = {name: i for i, name in enumerate(order)}
        for subtable in strike.indexSubTables:
            subtable.names = sorted((rename[n] for n in subtable.names if n in rename), key=gid.get)
        strikes.append(strike)
        strike_data.append({rename[n]: bitmap for n, bitmap in data.items() if n in rename})
    base.setGlyphOrder(order)
    # Keep the font bitmap-only. monobit adds an empty glyf table, which makes FreeType
    # treat the font as scalable and render blank outlines at sizes without a strike.
    for table in ("glyf", "loca"):
        if table in base:
            del base[table]
    base["maxp"].tableVersion = 0x00005000
    base["maxp"].numGlyphs = len(order)
    base["hmtx"].metrics = {name: advances.get(name, (0, 0)) for name in order}
    for table in base["cmap"].tables:
        table.cmap = {c: glyph_name(c) for c in codepoints if table.format == 12 or c <= 0xFFFF}
    base["EBLC"].strikes = strikes
    base["EBDT"].strikeData = strike_data
    # monobit records the weight but not the style flags FreeType reads.
    if bold:
        base["OS/2"].fsSelection = (base["OS/2"].fsSelection | 1 << 5) & ~(1 << 6)
        base["head"].macStyle |= 1
    else:
        base["OS/2"].fsSelection |= 1 << 6
    if "post" in base:
        base["post"].formatType = 3.0
    base.save(output)


def raster(glyph):
    """Return a glyph's inked pixels, as (x, y) with y measured up from the baseline."""
    pixels = set()
    rows = glyph.as_matrix()
    height = len(rows)
    for r, row in enumerate(rows):
        for c, ink in enumerate(row):
            if ink:
                pixels.add((c + glyph.left_bearing, height - 1 - r + glyph.shift_up))
    return pixels


def ink_extent(font, char):
    """Return the lowest and highest inked rows of a glyph, measured up from the baseline."""
    glyph = font.get_glyph(char=char, missing=None)
    if glyph is None:
        return None
    rows = glyph.as_matrix()
    inked = [len(rows) - 1 - r + glyph.shift_up for r, row in enumerate(rows) if any(row)]
    return (min(inked), max(inked)) if inked else None


def average_advance(font):
    widths = [g.advance_width for g in font.glyphs if g.char and g.char.isalpha()]
    return sum(widths) / len(widths) if widths else 0


def em_pixels(font):
    """Return a strike's em in pixels: the extent from the top of d to the bottom of p, or,
    in a font without those letters, its point size."""
    ascender, descender = ink_extent(font, "d"), ink_extent(font, "p")
    if ascender and descender:
        return ascender[1] + 1 - descender[0]
    return int(font.point_size)


def verify(source, output, strike):
    """Compare a YAFF file with one strike of an .otb file."""
    original = monobit.load(source)[0]
    converted = monobit.load(output)[strike]
    problems = 0
    for glyph in original.glyphs:
        # The YAFF files are Mac Roman and the result is Unicode, so match by character.
        if not glyph.char:
            continue
        other = converted.get_glyph(char=glyph.char, missing=None)
        if other is None:
            if glyph.char and glyph.char.isprintable():
                problems += 1
                print(f"{os.path.basename(output)}: {glyph.char!r} missing")
            continue
        if raster(glyph) != raster(other) or glyph.advance_width != other.advance_width:
            problems += 1
            if problems <= 5:
                print(f"{os.path.basename(output)}: {glyph.char!r} differs")
    return problems


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    outdir = sys.argv[1]
    os.makedirs(outdir, exist_ok=True)
    faces = collections.defaultdict(list)
    for source in sys.argv[2:]:
        faces[face_of(source)].append(source)
    # When sizes of a face measure the same, the narrower is a condensed variant.
    for (family, bold), sources in list(faces.items()):
        by_size = collections.defaultdict(list)
        for source in sources:
            by_size[em_pixels(monobit.load(source)[0])].append(source)
        for size, same in by_size.items():
            same.sort(key=lambda p: average_advance(monobit.load(p)[0]))
            for narrower in same[:-1]:
                sources.remove(narrower)
                faces[(family + " Condensed", bold)].append(narrower)
                print(f"{os.path.basename(narrower)}: {size} px like {os.path.basename(same[-1])} but narrower; "
                      f"family {family} Condensed")
    failures = 0
    with tempfile.TemporaryDirectory() as work:
        for (family, bold), sources in sorted(faces.items()):
            by_size = {em_pixels(monobit.load(source)[0]): source for source in sources}
            kept = [by_size[size] for size in sorted(by_size)]
            single = []
            for source in kept:
                path = os.path.join(work, os.path.basename(source) + ".otb")
                convert(source, path, family, bold)
                single.append(path)
            output = os.path.join(outdir, family.replace(" ", "") + ("-Bold" if bold else "") + ".otb")
            merge(single, sorted(by_size), output, bold)
            problems = sum(verify(source, output, strike) for strike, source in enumerate(kept))
            failures += problems > 0
            size = sum(os.path.getsize(source) for source in kept)
            print(f"{os.path.basename(output)}: {len(kept)} sizes {sorted(by_size)} px, "
                  f"{size} -> {os.path.getsize(output)} bytes" + (f", {problems} glyphs differ" if problems else ""))
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
