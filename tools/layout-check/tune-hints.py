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

"""Tune ttfautohint's hints for a 1-bit panel with delta exceptions in a control file.

    tune-hints.py [--sizes 10-24] [--chars TEXT] [--stem-threshold 0.5] UNHINTED.ttf CONTROL OUT.ttf

ttfautohint hints only vertical positions, so a vertical stem's width in pixels depends on
where its edges fall on the grid: at one size some stems of a font draw 1 pixel wide and
others 2. This finds each glyph's straight vertical stems in the unhinted outline (pairs of
straight vertical edges a stem's width apart, each edge's collinear pieces together, as an
h's stem is broken by its arch), and at each pixel size shifts the edges' points
(ttfautohint's `touch' deltas, applied before IUP, so serifs and curves follow) so every stem
draws the font's standard width rounded to whole pixels, centered where the design puts it.

The firmware advances the pen by each glyph's unhinted advance rounded to whole pixels, so
each glyph with stems is also moved by half of its advance's rounding, centering it in the
rounded advance and splitting the error between the spaces on either side; its shape is
kept. Round strokes and diagonals are left as ttfautohint draws them, and glyphs without
straight stems are not moved, as a fraction of a pixel changes how curves and diagonals fall
on the grid. Glyphs are rendered as the firmware renders them, by font-check --dump
(FreeType's v35 interpreter, 1-bit), and the deltas are refined over several rounds.

CONTROL is written for ttfautohint -m; it starts with any lines already in CONTROL that are
not deltas, such as stem widths. OUT is the font hinted with it.
"""
import argparse
import math
import collections
import os
import subprocess
import sys

from fontTools.ttLib import TTFont

HERE = os.path.dirname(os.path.abspath(__file__))
FONT_CHECK = os.path.join(HERE, "font-check")
TTFAUTOHINT = ["ttfautohint", "--stem-width-mode=sss", "--no-info"]
STEP = 1 / 8   # ttfautohint's delta resolution, in pixels
MAX_SHIFT = 1.0


def vertical_edges(glyph, slant=0.0):
    """The glyph's vertical edges: runs of points at one x spanning some height (straight
    stems), and points at a vertical tangent (round strokes' extremes). Each is (x, ylo, yhi,
    direction, point indices), direction +1 going up, -1 down."""
    # An italic's stems lean by the font's slant: shearing the outline upright (x - y slant)
    # makes them vertical, and edges are found and measured there.
    coords = [(x - y * slant, y) for x, y in glyph.coordinates]
    flags = glyph.flags
    edges = []
    start = 0
    for end in glyph.endPtsOfContours:
        n = end - start + 1
        idx = list(range(start, end + 1))
        for k in range(n):
            i, j = idx[k], idx[(k + 1) % n]
            (x0, y0), (x1, y1) = coords[i], coords[j]
            # Straight vertical segments only, long enough to be a stem's side rather than a
            # serif's end. A round stroke's extreme is left alone: fixing its width at the
            # extreme alone would pinch the curve there between thicker rows.
            # An italic's stems taper, their sides leaning a few degrees either side of the
            # slant, so a side within about 7 degrees of upright counts, placed at its middle.
            if abs(x1 - x0) <= max(2, 0.12 * abs(y1 - y0)) and abs(y1 - y0) >= 100:
                edges.append([(x0 + x1) / 2, min(y0, y1), max(y0, y1), 1 if y1 > y0 else -1, {i, j}])
        # A nearly straight run of curve points (an italic's gently curved stem side): points
        # in a row, on or off the curve, rising or falling steadily within a few units of
        # one x for at least 100 units.
        if slant:
            k = 0
            while k < n:
                m = k
                xs = [coords[idx[k]][0]]
                while m + 1 < n:
                    x, y = coords[idx[m + 1]]
                    if max(xs + [x]) - min(xs + [x]) > 12:
                        break
                    dy0 = coords[idx[m]][1] - coords[idx[k]][1]
                    dy1 = y - coords[idx[m]][1]
                    if dy0 and dy1 and (dy0 > 0) != (dy1 > 0):
                        break
                    xs.append(x)
                    m += 1
                y0, y1 = coords[idx[k]][1], coords[idx[m]][1]
                if m > k and abs(y1 - y0) >= 100:
                    edges.append([sum(xs) / len(xs), min(y0, y1), max(y0, y1), 1 if y1 > y0 else -1,
                                  {idx[q] for q in range(k, m + 1)}])
                k = m + 1 if m > k else k + 1
        start = end + 1
    # Merge collinear pieces of one edge, even across a gap: the right edge of an h's stem
    # is broken by the arch, and both pieces must move together or the ascender is left a
    # different width from the stem below. An italic's tapering stems put the pieces of one
    # side a few units apart.
    edges.sort(key=lambda e: (e[3], e[0], e[1]))
    merged = []
    for e in edges:
        m = merged[-1] if merged else None
        if m and m[3] == e[3] and abs(m[0] - e[0]) <= (8 if slant else 2):
            m[2] = max(m[2], e[2])
            m[4] |= e[4]
        else:
            merged.append(e)
    # Pieces that share points run on along one side of a stroke (an italic f's side curves
    # from its crossbar down into its tail), so they are one edge however far they drift.
    joined = True
    while joined:
        joined = False
        for p in range(len(merged)):
            for q in range(p + 1, len(merged)):
                e, f = merged[p], merged[q]
                if e[3] == f[3] and e[4] & f[4]:
                    span = (e[2] - e[1]) + (f[2] - f[1])
                    e[0] = (e[0] * (e[2] - e[1]) + f[0] * (f[2] - f[1])) / span if span else e[0]
                    e[1], e[2] = min(e[1], f[1]), max(e[2], f[2])
                    e[4] |= f[4]
                    del merged[q]
                    joined = True
                    break
            if joined:
                break
    return merged


def stems(glyph, standard, rounds_ok, slant=0.0):
    """Pairs (left edge, right edge) bounding ink about a stem's width apart, the edges'
    directions opposite (contours converted from CFF may run either way). One side of a stem
    can face several pieces of the other, as the right side of an h's stem is broken by its
    arch into the stem's and the ascender's: each piece a stem's width away along the side is
    its partner, and they are joined into one edge for the pair."""
    edges = vertical_edges(glyph, slant)
    found = []
    used = set()
    for a in sorted(edges, key=lambda e: e[0]):
        if id(a) in used:
            continue
        partners = []
        for b in edges:
            if b is a or id(b) in used or b[0] <= a[0] or b[3] == a[3]:
                continue
            overlap = min(a[2], b[2]) - max(a[1], b[1])
            if overlap < 0.5 * min(a[2] - a[1], b[2] - b[1]):
                continue
            width = b[0] - a[0]
            if not (0.6 * standard <= width <= (1.6 if rounds_ok else 1.4) * standard):
                continue
            partners.append(b)
        if not partners:
            continue
        # Of pieces at different distances, only those near the nearest belong to this stem.
        nearest_x = min(b[0] for b in partners)
        partners = [b for b in partners if b[0] - nearest_x <= 0.4 * standard]
        span = sum(b[2] - b[1] for b in partners)
        b = [sum(p[0] * (p[2] - p[1]) for p in partners) / span, min(p[1] for p in partners),
             max(p[2] for p in partners), partners[0][3], set().union(*(p[4] for p in partners))]
        used.add(id(a))
        for p in partners:
            used.add(id(p))
        found.append((a, b))
    return found


def dump(font, sizes, chars):
    """Each glyph's hinted points (pixels) and bitmap at each size, from font-check --dump."""
    out = subprocess.run([FONT_CHECK, "--dump", sizes, font, chars], capture_output=True, text=True,
                         check=True).stdout
    glyphs = {}
    current = None
    for line in out.splitlines():
        kind, rest = line[0], line[2:]
        if kind == "G":
            cp, px, left, top, width, rows, linear = map(int, rest.split())
            # The firmware's advance: the unhinted one in 16.16, rounded half up.
            current = {"left": left, "top": top, "width": width, "points": [], "rows": [],
                       "rounding": ((linear + 0x8000) >> 16) - linear / 65536}
            glyphs[(cp, px)] = current
        elif kind == "P":
            x, y = map(int, rest.split())
            current["points"].append((x / 64, y / 64))
        elif kind == "R":
            current["rows"].append(rest)
    return glyphs


def run_at(g, y_px, x_px):
    """The ink run of the glyph's bitmap at height y_px (pixels above the baseline) covering,
    or nearest to, x_px (pixels from the origin), as (first column, columns) from the origin."""
    r = g["top"] - 1 - int(y_px)
    if not 0 <= r < len(g["rows"]):
        return None
    row = g["rows"][r]
    runs = []
    c = 0
    while c < len(row):
        if row[c] == "1":
            s = c
            while c < len(row) and row[c] == "1":
                c += 1
            runs.append((g["left"] + s, c - s))
        else:
            c += 1
    if not runs:
        return None
    return min(runs, key=lambda run: 0 if run[0] <= x_px < run[0] + run[1] else
               min(abs(run[0] - x_px), abs(run[0] + run[1] - x_px)))


def ranges(numbers):
    """Numbers as ttfautohint's ranges: "3-5, 9"."""
    numbers = sorted(set(numbers))
    out = []
    start = prev = numbers[0]
    for n in numbers[1:] + [None]:
        if n is not None and n == prev + 1:
            prev = n
            continue
        out.append(f"{start}-{prev}" if prev > start else f"{start}")
        if n is not None:
            start = prev = n
    return ", ".join(out)


def nearest(v):
    """v rounded to a whole pixel, halves up, as the firmware rounds."""
    return math.floor(v + 0.5)


def quantize(v):
    v = max(-MAX_SHIFT, min(MAX_SHIFT, v))
    return round(v / STEP) * STEP


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--sizes", default="10-24")
    ap.add_argument("--chars", default="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")
    ap.add_argument("--rounds", type=int, default=4)
    ap.add_argument("--stem-threshold", type=float, default=0.5,
                    help="the fraction of a pixel past which a stem's width rounds up (default 0.5); "
                         "higher keeps stems narrower longer, for even color as sizes grow")
    ap.add_argument("--standard", type=int, help="the standard stem width in font units (default: the commonest)")
    ap.add_argument("unhinted")
    ap.add_argument("control")
    ap.add_argument("out")
    args = ap.parse_args()
    lo, hi = map(int, args.sizes.split("-"))

    font = TTFont(args.unhinted)
    upm = font["head"].unitsPerEm
    cmap = font.getBestCmap()
    glyf = font["glyf"]
    slant = math.tan(math.radians(-font["post"].italicAngle))
    chars = [c for c in args.chars if ord(c) in cmap]

    # The standard stem: the median straight stem width among the lowercase.
    widths = collections.Counter()
    for c in "ilnmhudbpqr":
        if ord(c) in cmap:
            for a, b in stems(glyf[cmap[ord(c)]], 90, False, slant):
                widths[round(b[0] - a[0])] += 1
    # The median, as an italic's stems vary by design (P052 Italic's from 62 to 75 units).
    ordered = sorted(widths.elements())
    standard = args.standard or (ordered[len(ordered) // 2] if ordered else 90)
    for c in "ilnmhudbpqr":
        if ord(c) in cmap:
            for a, b in stems(glyf[cmap[ord(c)]], standard, False, slant):
                pass
    print(f"standard stem {standard} units of {upm}", file=sys.stderr)

    found = {c: stems(glyf[cmap[ord(c)]], standard, True, slant) for c in chars}

    base = []
    if os.path.exists(args.control):
        base = [l for l in open(args.control) if l.split()[1:2] not in (["t"], ["p"], ["touch"], ["point"])
                and not l.lstrip().startswith(("# deltas", "# glyphs centered"))]
    deltas = collections.defaultdict(float)   # (glyph name, point, size) -> x shift in pixels
    # The firmware advances the pen by each glyph's advance rounded to whole pixels. Each glyph
    # is moved whole by half its rounding, after IUP, so it sits centered in its rounded advance
    # and the error is split between the spaces before and after it, without changing its
    # shape.
    moves = {}                                 # (glyph name, size) -> x shift in pixels
    points = {cmap[ord(c)]: len(glyf[cmap[ord(c)]].coordinates) for c in chars}
    has_stems = {cmap[ord(c)]: bool(found[c]) for c in chars}
    first = dump(args.unhinted, args.sizes, "".join(chars))
    for c in chars:
        for px in range(lo, hi + 1):
            g = first.get((ord(c), px))
            if g and points[cmap[ord(c)]]:
                # A glyph without straight stems is not moved: a fraction of a pixel changes
                # how its diagonals and curves fall on the grid, which can thicken them.
                move = moves[(cmap[ord(c)], px)] = quantize(g["rounding"] / 2) if found[c] else 0
                # Start every stem edge point with the glyph's move.
                for a, b in found[c]:
                    for i in a[4] | b[4]:
                        deltas[(cmap[ord(c)], i, px)] = move

    def write_control():
        # Each delta's points and sizes, gathered into ranges: (glyph, t or p, shift) and the
        # sizes it applies at, then the points that share all three.
        sizes = collections.defaultdict(set)
        for (name, point, px), shift in deltas.items():
            if shift:
                sizes[(name, "t", str(point), shift)].add(px)
        for (name, px), shift in moves.items():
            # ttfautohint takes one delta per point and size, so a glyph with stems is moved
            # through its stems' deltas, which IUP carries to its other points; only a glyph
            # without stems is moved after IUP.
            if shift and not has_stems[name]:
                sizes[(name, "p", f"0-{points[name] - 1}", shift)].add(px)
        grouped = collections.defaultdict(list)
        for (name, mode, pts, shift), pxs in sizes.items():
            grouped[(name, mode, shift, tuple(sorted(pxs)))].append(pts)
        with open(args.control, "w") as f:
            f.writelines(base)
            f.write("# deltas found by tune-hints.py: stems to the standard width at each size,\n"
                    "# glyphs centered in their rounded advances\n")
            for (name, mode, shift, pxs), ptss in sorted(grouped.items()):
                nums = []
                for p in ptss:
                    a, _, b = p.partition("-")
                    nums += range(int(a), int(b or a) + 1)
                f.write(f"{name} {mode} {ranges(nums)} x {shift:g} @ {ranges(pxs)}\n")

    for round_ in range(args.rounds + 1):
        write_control()
        subprocess.run(TTFAUTOHINT + ["-m", args.control, args.unhinted, args.out], check=True)
        glyphs = dump(args.out, args.sizes, "".join(chars))
        wrong = total = changed = 0
        for c in chars:
            name = cmap[ord(c)]
            for px in range(lo, hi + 1):
                g = glyphs.get((ord(c), px))
                if not g:
                    continue
                scale = px / upm
                target = max(1, math.floor(standard * scale + 1 - args.stem_threshold))
                for a, b in found[c]:
                    total += 1
                    y = (max(a[1], b[1]) + min(a[2], b[2])) / 2 * scale
                    # The edges' hinted positions at the measuring row, upright then leaned back.
                    pts = g["points"]
                    left = sum(pts[i][0] - pts[i][1] * slant for i in a[4]) / len(a[4]) + y * slant
                    right = sum(pts[i][0] - pts[i][1] * slant for i in b[4]) / len(b[4]) + y * slant
                    run = run_at(g, y, (left + right) / 2)
                    ideal_center = (a[0] + b[0]) / 2 * scale + y * slant
                    # This stem's own width, if it is far from the standard (a round stroke's
                    # thicker extreme, a hairline), else the standard's.
                    own = (b[0] - a[0])
                    want = target if abs(own - standard) <= 0.15 * standard else max(1, math.floor(own * scale + 1 - args.stem_threshold))
                    # Each stem is centered on the design's, moved with its glyph.
                    start = nearest(ideal_center + moves.get((name, px), 0) - want / 2)
                    if slant:
                        # A slanted stem covers exactly its width in pixels on every row only
                        # if its sides run parallel exactly that far apart: a wider row
                        # catches an extra pixel center, a narrower one can miss. An italic's
                        # stems taper and curve, so each point of each side is put on the line
                        # along the slant through the design's center, half the width out;
                        # the taper is lost at sizes where a pixel cannot show it.
                        center = (a[0] + b[0]) / 2 * scale + moves.get((name, px), 0)
                        off = False
                        for edge, goal in ((a, center - want / 2), (b, center + want / 2)):
                            for i in sorted(edge[4]):
                                shift = goal - (pts[i][0] - pts[i][1] * slant)
                                if abs(shift) < STEP / 2:
                                    continue
                                off = True
                                if round_ == args.rounds:
                                    continue
                                key = (name, i, px)
                                new = quantize(deltas[key] + quantize(shift))
                                if new != deltas[key]:
                                    deltas[key] = new
                                    changed += 1
                        wrong += off
                        continue
                    if run and run[0] == start and run[1] == want:
                        continue
                    wrong += 1
                    if round_ == args.rounds:
                        continue
                    # Put the edges on the pixel boundaries around the wanted run.
                    for edge, at, goal in ((a, left, start), (b, right, start + want)):
                        shift = quantize(goal - at)
                        if shift:
                            for i in sorted(edge[4]):
                                key = (name, i, px)
                                new = quantize(deltas[key] + shift)
                                if new != deltas[key]:
                                    deltas[key] = new
                                    changed += 1
        print(f"round {round_}: {wrong} of {total} stems off, {changed} deltas changed", file=sys.stderr)
        if round_ < args.rounds and not changed:
            write_control()
            subprocess.run(TTFAUTOHINT + ["-m", args.control, args.unhinted, args.out], check=True)
            break


if __name__ == "__main__":
    main()
