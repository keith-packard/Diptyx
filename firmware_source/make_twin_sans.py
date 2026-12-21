#!/usr/bin/env python3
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

"""Build TrueType fonts from Twin Sans, the stroke font in gcode-text.

    make_twin_sans.py [--source TwinSans.stf] [--out DIR]

The firmware sets its menus' titles in the semibold this writes, src/fonts/TwinSans-SemiBold.ttf
(OFL 1.1, src/fonts/LICENSE-TwinSans.txt). It needs gcode-text, fonttools, and
python3-skia-pathops (Debian's packages of those names).

Each glyph's strokes are traced with an elliptical pen and merged into an outline. The hints
are TrueType instructions written from the strokes themselves, which say where every stem,
bar, and bowl is, so nothing has to be recognized in the outline:

  - A stroke's width is rounded to whole pixels, at least one, the same for every letter.
  - Strokes centered on the baseline, the x-height, and the cap height (within OVERSHOOT)
    share one row of pixels each. Others are placed in proportion between those, at least a
    pixel of white from their neighbors where the design has white there.
  - The distance between a letter's outer stems is rounded, so that an n, a u, and an h have
    the same counter wherever they fall, and an m's two counters are equal. The letter is
    then centered in its rounded advance, which is the unhinted advance to the nearest
    pixel, as a program that rounds advances itself will have it.
  - A diagonal's edges move in or out by what rounding did to the pen, so it keeps the
    stems' weight.
  - An italic's stems are placed the same way along their slant, so that every stem steps
    from row to row in the same pattern.

Interpreters that ignore horizontal instructions (FreeType's v40, DirectWrite) use the
vertical ones alone.
"""
import argparse
import json
import math
import os
import unicodedata
from collections import defaultdict

import pathops
from fontTools.agl import UV2AGL
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import newTable
from fontTools.ttLib.tables.ttProgram import Program

UPM = 2048
K = UPM / 64                # font units in one of the stroke font's units
XH, CAP = 28, 42            # the strokes' x-height and cap height
OVERSHOOT = 1.6             # strokes this near a height share its pixels
SLANT = 0.2
VERSION = "1.000"
STYLES = {
    # pen width and height; letters widened; space added; slant. The pens' heights differ by
    # weight, so the skeletons are squeezed to bring the inked heights to INK_XH and INK_CAP.
    "Regular": (5.5, 5.5, 1.0, 0.0, 0),
    "Italic": (5.5, 5.5, 1.0, 0.0, SLANT),
    "Bold": (10.0, 8.0, 1.07, 2.5, 0),
    "BoldItalic": (10.0, 8.0, 1.07, 2.5, SLANT),
    # For headings, at the logo's weight: its round pen of 8 against its inked x-height of 36.
    "SemiBold": (7.4, 7.4, 1.03, 1.2, 0),
}
WEIGHTS = {"SemiBold": 600}  # the others are 400, or 700 if bold
INK_XH, INK_CAP = 33.5, 47.5
CAPITAL_ACCENTS = 2.5       # capitals' accents, set for a hairline, are raised this much
# Marks placed whole, as their hooks are too small to hint; the first are hung from the caps.
QUOTES = {0x2018, 0x2019, 0x201B, 0x201C, 0x201D, 0x201F}
MARKS = QUOTES | {0x2C, 0x201A, 0x201E}
PAIRS = {0x22, 0xAB, 0xBB, 0x1C1, 0x2016, 0x201C, 0x201D, 0x201E, 0x201F}     # two marks side by side


# ---- The strokes

def strokes(outline):
    """A glyph's strokes, y up: each a list of segments, each a list of 2 or 4 points."""
    out, seg, i, at = [], [], 0, (0, 0)
    while outline[i] != "e":
        op, n = outline[i], {"m": 1, "l": 1, "c": 3}[outline[i]]
        pts = [(outline[i + 1 + 2 * k], -outline[i + 2 + 2 * k]) for k in range(n)]
        i += 1 + 2 * n
        if op == "m":
            if seg:
                out.append(seg)
            seg = []
        elif pts[-1] != at or n == 3:
            seg.append([at] + pts)
        at = pts[-1]
    if seg:
        out.append(seg)
    return out


def closed(stroke):
    return stroke[0][0] == stroke[-1][-1]


def is_dot(stroke):
    pts = [p for s in stroke for p in s]
    return closed(stroke) and all(max(c) - min(c) <= 2 for c in zip(*pts))


def accent_strokes(code, glyphs):
    """The numbers of a glyph's strokes that are not its base letter's."""
    if code in (0x69, 0x6A):
        return {1}
    if code == 0x133:
        return {1, 3}
    mine = strokes(glyphs[code]["outline"])
    base = unicodedata.normalize("NFD", chr(code))[0]
    base = {"i": 0x131}.get(base, ord(base))
    if base == code or base not in glyphs:
        return set()
    # Some accented letters are drawn a unit to one side of their base letter.
    def shape(stroke):
        return [[(x - stroke[0][0][0], y) for x, y in s] for s in stroke]
    theirs = [shape(s) for s in strokes(glyphs[base]["outline"])]
    extra = {k for k, s in enumerate(mine) if shape(s) not in theirs}
    return extra if len(extra) < len(mine) else set()


class Design:
    """A style's dimensions, in the stroke font's units, and its maps from the skeleton."""

    def __init__(self, name):
        self.name = name
        self.w, self.h, self.widen, self.space, self.slant = STYLES[name]
        self.xh, self.cap = INK_XH - self.h, INK_CAP - self.h
        # How wide the pen's stroke is, measured along a row, when it follows the slant.
        self.row = 2 * math.hypot(self.w / 2, self.slant * self.h / 2)

    def x(self, x):
        return x * self.widen + self.space / 2

    def y(self, y, lower):
        if y <= 0:
            return y
        if y > CAP:
            return self.cap + y - CAP
        if not lower:
            return y * self.cap / CAP
        if y <= XH:
            return y * self.xh / XH
        return self.xh + (y - XH) * (self.cap - self.xh) / (CAP - XH)


# ---- Outlines

def flat_split(p, t):
    """Two quadratics from one, at t."""
    a = tuple(p[0][i] + (p[1][i] - p[0][i]) * t for i in (0, 1))
    b = tuple(p[1][i] + (p[2][i] - p[1][i]) * t for i in (0, 1))
    m = tuple(a[i] + (b[i] - a[i]) * t for i in (0, 1))
    return [p[0], a, m], [m, b, p[2]]


def extremes(quad, slant):
    """Where a quadratic runs along a row or along the slant."""
    ts = set()
    for f in (lambda p: p[1], lambda p: p[0] - slant * p[1]):
        a, b, c = map(f, quad)
        if abs(a - 2 * b + c) > 1e-6:
            t = (a - b) / (a - 2 * b + c)
            if 0.02 < t < 0.98:
                ts.add(t)
    return sorted(ts)


def trace(skeleton, design):
    """The outline the pen leaves, as contours of (x, y, on) in font units. The baseline is
    the pen's lower edge when it draws along y = 0."""
    stretch = design.w / design.h       # trace with a round pen in a stretched space
    union = pathops.Path()
    for stroke in skeleton:
        path = pathops.Path()
        pen = path.getPen()
        q = [[(x * K, y * K * stretch) for x, y in s] for s in stroke]
        pen.moveTo(q[0][0])
        for s in q:
            pen.lineTo(s[1]) if len(s) == 2 else pen.curveTo(*s[1:])
        pen.closePath() if closed(stroke) else pen.endPath()
        path.stroke(design.w * K, pathops.LineCap.ROUND_CAP, pathops.LineJoin.ROUND_JOIN, 4)
        path.convertConicsToQuads(0.5)
        union = pathops.op(union, path, pathops.PathOp.UNION) if len(list(union)) else path
    union.simplify(fix_winding=True, keep_starting_points=False)
    union.convertConicsToQuads(0.5)
    contours, quads, at = [], [], None

    def fix(p):
        return p[0], p[1] / stretch + design.h / 2 * K
    for verb, pts in union.segments:
        pts = [fix(p) for p in pts]
        if verb == "moveTo":
            at, quads = pts[0], []
        elif verb == "lineTo":
            quads.append([at, pts[0]])
            at = pts[0]
        elif verb == "qCurveTo":
            for k, c in enumerate(pts[:-1]):      # spell out points implied between controls
                end = pts[-1] if k == len(pts) - 2 else tuple((c[i] + pts[k + 1][i]) / 2 for i in (0, 1))
                quads.append([at, c, end])
                at = end
        elif verb in ("closePath", "endPath"):
            if quads and math.dist(at, quads[0][0]) > 0.01:
                quads.append([at, quads[0][0]])
            contours.append(quads)
        else:
            raise ValueError(verb)
    out = []
    for quads in contours:
        pts = []
        for q in quads:
            parts = [q]
            if len(q) == 3:
                done = 0
                for t in extremes(q, design.slant):
                    a, b = flat_split(parts.pop(), (t - done) / (1 - done))
                    parts += [a, b]
                    done = t
            for p in parts:
                pts.append((round(p[0][0]), round(p[0][1]), 1))
                if len(p) == 3:
                    pts.append((round(p[1][0]), round(p[1][1]), 0))
        out.append(tidy(pts))
    return [c for c in out if len(c) > 2]


def tidy(pts):
    """Drop repeated points, and on-curve points in the middle of straight lines."""
    changed = True
    while changed:
        changed = False
        for i in range(len(pts)):
            a, p, b = pts[i - 1], pts[i], pts[(i + 1) % len(pts)]
            if p[:2] == b[:2] or p[:2] == a[:2]:
                if not p[2] or (p[2] and b[2] and p[:2] == b[:2]):
                    del pts[i]
                    changed = True
                    break
            elif a[2] and p[2] and b[2]:
                u, v = (p[0] - a[0], p[1] - a[1]), (b[0] - p[0], b[1] - p[1])
                if abs(u[0] * v[1] - u[1] * v[0]) <= 1.0 * math.hypot(*u, *v) and u[0] * v[0] + u[1] * v[1] > 0:
                    del pts[i]
                    changed = True
                    break
    return pts


# ---- Features: where strokes run along the axes

class Feature:
    """A stroke along one axis: its center on the other, and how far it runs."""
    def __init__(self, center, lo, hi, dot=False, accent=False):
        self.center, self.lo, self.hi, self.dot, self.accent = center, lo, hi, dot, accent


def cubic(p, t):
    u = 1 - t
    return tuple(u ** 3 * p[0][i] + 3 * u * u * t * p[1][i] + 3 * u * t * t * p[2][i] + t ** 3 * p[3][i] for i in (0, 1))


def turning(p, axis):
    """The ts at which a cubic stops moving along an axis."""
    a, b, c, d = (q[axis] for q in p)
    d0, d1, d2 = b - a, c - b, d - c
    A, B, C = d0 - 2 * d1 + d2, 2 * (d1 - d0), d0
    if abs(A) < 1e-9:
        ts = [-C / B] if abs(B) > 1e-9 else []
    else:
        disc = B * B - 4 * A * C
        ts = [(-B + s * math.sqrt(disc)) / (2 * A) for s in (1, -1)] if disc >= 0 else []
    return [min(1, max(0, t)) for t in ts if -1e-6 <= t <= 1 + 1e-6]


def features(skeleton, accents, axis):
    """The features centered along an axis: 0 for stems, 1 for bars. The skeleton is upright."""
    other, out = 1 - axis, []
    for k, stroke in enumerate(skeleton):
        acc = k in accents
        if is_dot(stroke):
            pts = [p for s in stroke for p in s]
            a, o = [p[axis] for p in pts], [p[other] for p in pts]
            out.append(Feature((min(a) + max(a)) / 2, min(o), max(o), True, acc))
            continue
        for s in stroke:
            if len(s) == 2:
                if abs(s[0][axis] - s[1][axis]) < 0.05:
                    out.append(Feature(s[0][axis], *sorted((s[0][other], s[1][other])), False, acc))
            else:
                for t in turning(s, axis):
                    p = cubic(s, t)
                    out.append(Feature(p[axis], p[other] - 1, p[other] + 1, False, acc))
        ends = [] if closed(stroke) else [(stroke[0], 0, 1), (stroke[-1], -1, -2)]
        for s, e, n in ends:                # a stroke's end is a feature across its direction
            d = abs(s[e][axis] - s[n][axis]), abs(s[e][other] - s[n][other])
            along = d[1] < 0.05 * d[0]
            if along or (axis == 1 and (acc or len(s) == 2)):
                out.append(Feature(s[e][axis], s[e][other] - 1, s[e][other] + 1, False, acc))
        if axis == 1:                       # corners, such as a v's
            pairs = list(zip(stroke, stroke[1:])) + ([(stroke[-1], stroke[0])] if closed(stroke) else [])
            for s, n in pairs:
                a, p, b = s[-2], s[-1], n[1]
                if (p[1] - a[1]) * (b[1] - p[1]) < -0.01:
                    out.append(Feature(p[1], p[0] - 1, p[0] + 1, False, acc))
    return out


class Cluster:
    """Features near enough to share pixels."""
    def __init__(self, feats):
        self.feats = feats
        self.dot = all(f.dot for f in feats)
        self.accent = all(f.accent for f in feats)
        cs = [f.center for f in feats]
        self.center = (min(cs) + max(cs)) / 2


def cluster(feats, limit):
    out = []
    for f in sorted(feats, key=lambda f: f.center):
        if out and f.center - out[-1][0].center <= limit and f.accent == out[-1][0].accent and f.dot == out[-1][0].dot:
            out[-1].append(f)
        else:
            out.append([f])
    return [Cluster(c) for c in out]


# ---- Instructions

# Control values. The first are dimensions; the prep program works out the rest, in pixels.
C_W, C_H, C_DOTW, C_DOTH, C_XH, C_CAP, C_BASE = range(7)     # pen, dots, and centers' heights
P_W, P_H, P_DOTW, P_DOTH, P_XH, P_CAP, P_BASE = range(7, 14)  # widths, and lower edges
FIRST_CENTER = 14
# Storage: the stroke being placed (its lower edge and width), the top of the one before, a
# letter's outer stems, and how far to shift what has no features.
S_LO, S_N, S_PREV, S_FIRST, S_LAST, S_SHIFT, S_DLO, S_DHI = range(8)
# Functions.
F_LO, F_HI, F_FOLLOW, F_BETWEEN, F_ABOVE, F_BELOW, F_PAIR, F_SLANT_LO, F_SLANT_HI, F_SLANT, F_TOP, F_THIN_X, F_THIN_Y = range(13)

FPGM = f"""
PUSH[] {F_LO}            /* point: to the stroke's lower edge */
FDEF[]
 PUSH[] {S_LO}
 RS[]
 SCFS[]
ENDF[]
PUSH[] {F_HI}            /* point: to the stroke's upper edge */
FDEF[]
 PUSH[] {S_LO}
 RS[]
 PUSH[] {S_N}
 RS[]
 ADD[]
 SCFS[]
ENDF[]
PUSH[] {F_FOLLOW}        /* point: by the shift */
FDEF[]
 DUP[]
 GC[1]
 PUSH[] {S_SHIFT}
 RS[]
 ADD[]
 SCFS[]
ENDF[]
PUSH[] {F_BETWEEN}       /* width, w, c, a, b, pa, pb: a stroke centered at c, where strokes w wide
                            centered at a and b have their lower edges at pa and pb */
FDEF[]
 PUSH[] 2
 CINDEX[]
 SUB[]                   /* width w c a b pa (pb-pa) */
 PUSH[] 5
 MINDEX[]                /* width w a b pa dp c */
 PUSH[] 5
 CINDEX[]                /* ... c a */
 SUB[]
 MUL[]                   /* width w a b pa dp*(c-a) */
 PUSH[] 3
 MINDEX[]                /* width w a pa m b */
 PUSH[] 4
 MINDEX[]                /* width w pa m b a */
 SUB[]
 DIV[]
 ADD[]                   /* width w p */
 SWAP[]
 PUSH[] 3
 CINDEX[]                /* width p w width */
 SUB[]
 PUSH[] 32
 MUL[]
 ADD[]                   /* width p+(w-width)/2 */
 ROUND[00]
 PUSH[] {S_LO}
 SWAP[]
 WS[]
 PUSH[] {S_N}
 SWAP[]
 WS[]
ENDF[]
PUSH[] {F_ABOVE}         /* keep a pixel of white above the last stroke */
FDEF[]
 PUSH[] {S_LO} {S_LO}
 RS[]
 PUSH[] {S_PREV}
 RS[]
 PUSH[] 64
 ADD[]
 MAX[]
 WS[]
ENDF[]
PUSH[] {F_BELOW}         /* lower edge: keep a pixel of white below it */
FDEF[]
 PUSH[] 64
 SUB[]
 PUSH[] {S_N}
 RS[]
 SUB[]
 PUSH[] {S_LO}
 RS[]
 MIN[]
 PUSH[] {S_LO}
 SWAP[]
 WS[]
ENDF[]
PUSH[] {F_TOP}           /* remember this stroke's top */
FDEF[]
 PUSH[] {S_PREV} {S_LO}
 RS[]
 PUSH[] {S_N}
 RS[]
 ADD[]
 WS[]
ENDF[]
PUSH[] {F_PAIR}          /* parts, least, width, a, b: a letter's outer stems, centered at a and b,
                            each of parts spaces between them a whole number of pixels, and the
                            whole least or more */
FDEF[]
 DUP[]
 PUSH[] 3
 CINDEX[]
 SUB[]                   /* parts least width a b (b-a) */
 PUSH[] 6
 CINDEX[]
 DIV[]                   /* (b-a)/parts */
 ROUND[00]
 PUSH[] 6
 MINDEX[]
 MUL[]                   /* least width a b d */
 PUSH[] 5
 MINDEX[]
 MAX[]                   /* width a b d */
 DUP[]
 PUSH[] 5
 CINDEX[]
 ADD[]                   /* width a b d (d+width) */
 PUSH[] 4
 CINDEX[]
 PUSH[] 4
 CINDEX[]
 ADD[]                   /* ... (d+width) (a+b) */
 SWAP[]
 SUB[]
 PUSH[] 32
 MUL[]
 PUSH[] {S_SHIFT}
 RS[]
 ADD[]
 ROUND[00]               /* width a b d first */
 DUP[]
 PUSH[] {S_FIRST}
 SWAP[]
 WS[]
 ADD[]                   /* width a b last */
 DUP[]
 PUSH[] {S_LAST}
 SWAP[]
 WS[]
 PUSH[] {S_FIRST}
 RS[]
 ADD[]                   /* width a b (first+last) */
 SWAP[]
 SUB[]
 SWAP[]
 SUB[]
 ADD[]                   /* first+last+width-a-b */
 PUSH[] 32
 MUL[]
 PUSH[] {S_SHIFT}
 SWAP[]
 WS[]
ENDF[]
PUSH[] {F_SLANT}         /* w, c: how far a slanted stroke w wide centered at c moves at each edge */
FDEF[]
 SWAP[]
 PUSH[] 32
 MUL[]                   /* c w/2 */
 PUSH[] 2
 CINDEX[]
 PUSH[] 2
 CINDEX[]
 ADD[]                   /* c w/2 c+w/2 */
 PUSH[] {S_LO}
 RS[]
 PUSH[] {S_N}
 RS[]
 ADD[]
 SWAP[]
 SUB[]
 PUSH[] {S_DHI}
 SWAP[]
 WS[]
 SUB[]                   /* c-w/2 */
 PUSH[] {S_LO}
 RS[]
 SWAP[]
 SUB[]
 PUSH[] {S_DLO}
 SWAP[]
 WS[]
ENDF[]
PUSH[] {F_THIN_X}        /* point, k: by the shift, and k times what rounding adds to the pen */
FDEF[]
 PUSH[] {P_W}
 RCVT[]
 PUSH[] {C_W}
 RCVT[]
 SUB[]
 MUL[]
 PUSH[] 2
 CINDEX[]
 GC[1]
 ADD[]
 PUSH[] {S_SHIFT}
 RS[]
 ADD[]
 SCFS[]
ENDF[]
PUSH[] {F_THIN_Y}        /* point, k: by k times what rounding adds to the pen, after IUP */
FDEF[]
 PUSH[] {P_W}
 RCVT[]
 PUSH[] {C_W}
 RCVT[]
 SUB[]
 MUL[]
 SHPIX[]
ENDF[]
PUSH[] {F_SLANT_LO}
FDEF[]
 DUP[]
 GC[1]
 PUSH[] {S_DLO}
 RS[]
 ADD[]
 SCFS[]
ENDF[]
PUSH[] {F_SLANT_HI}
FDEF[]
 DUP[]
 GC[1]
 PUSH[] {S_DHI}
 RS[]
 ADD[]
 SCFS[]
ENDF[]
"""


def prep():
    def width(dst, src, floor=64):
        return f"PUSH[] {dst} {src}\nRCVT[]\nROUND[00]\nPUSH[] {floor}\nMAX[]\nWCVTP[]\n"

    def edge(dst, center):
        # The inked height is the center's plus the pen's, rounded; less the pen's, hinted.
        return (f"PUSH[] {dst} {center}\nRCVT[]\nPUSH[] {C_H}\nRCVT[]\nPUSH[] 32\nMUL[]\nADD[]\n"
                f"ROUND[00]\nPUSH[] {P_H}\nRCVT[]\nSUB[]\nWCVTP[]\n")
    return ("PUSH[] 511\nSCANCTRL[]\nPUSH[] 4\nSCANTYPE[]\n"
            + width(P_W, C_W) + width(P_H, C_H)
            # Three bars and the white between them must fit in the x-height.
            + f"PUSH[] {P_H} {P_H}\nRCVT[]\nPUSH[] {C_XH}\nRCVT[]\nPUSH[] {C_H}\nRCVT[]\nPUSH[] 32\nMUL[]\nADD[]\nROUND[00]\n"
              "PUSH[] 128\nSUB[]\nPUSH[] 192\nDIV[]\nFLOOR[]\nPUSH[] 64\nMAX[]\nMIN[]\nWCVTP[]\n"
            + f"PUSH[] {P_DOTW} {C_DOTW}\nRCVT[]\nROUND[00]\nPUSH[] {P_W}\nRCVT[]\nMAX[]\nWCVTP[]\n"
            + f"PUSH[] {P_DOTH} {C_DOTH}\nRCVT[]\nROUND[00]\nPUSH[] {P_H}\nRCVT[]\nMAX[]\nWCVTP[]\n"
            + edge(P_XH, C_XH) + edge(P_CAP, C_CAP)
            + f"PUSH[] {P_BASE} 0\nWCVTP[]\n")


class Hinter:
    """Writes a glyph's program."""

    def __init__(self, design):
        self.design = design
        self.centers = {}
        self.rows = set()       # the points vertical() placed

    def cvt(self, center):
        """The control value holding a center, measured in font units from the pen's center on
        the baseline or from the origin."""
        return self.centers.setdefault(round(center * K), FIRST_CENTER + len(self.centers))

    def points(self, contours, clu, axis, taken):
        """The outline's points on a cluster's lower and upper edges."""
        d, found = self.design, ([], [])
        n = 0
        for c in contours:
            for x, y, on in c:
                n += 1
                if not on or n - 1 in taken:
                    continue
                py = y / K - d.h / 2
                p = (x / K - d.slant * py, py)
                for f in clu.feats:
                    half = (d.row if axis == 0 else d.h) / 2 + (1 if f.dot else 0)
                    reach = (d.h if axis == 0 else d.w) * 0.6 + 0.3
                    if not f.lo - reach <= p[1 - axis] <= f.hi + reach:
                        continue
                    side = [abs(p[axis] - (f.center - half)), abs(p[axis] - (f.center + half))]
                    if min(side) < 0.12:
                        found[side[1] < side[0]].append(n - 1)
                        taken.add(n - 1)
                        break
        return found

    def each(self, points, function):
        if not points:
            return ""
        return f"PUSH[] {' '.join(map(str, points))} {len(points)} {function}\nLOOPCALL[]\n"

    def untouched(self, contours, taken, axis):
        """The outermost points of contours with none placed."""
        out, n = [], 0
        for c in contours:
            mine = range(n, n + len(c))
            if not any(i in taken for i in mine):
                key = lambda i: c[i - n][axis]
                out += [min(mine, key=key), max(mine, key=key)]
            n += len(c)
        return out

    def vertical(self, contours, skeleton, accents, lower):
        d = self.design
        zones = [(0.0, C_BASE, P_BASE)] + ([(d.xh, C_XH, P_XH)] if lower else []) + [(d.cap, C_CAP, P_CAP)]
        code, taken, prev = "SVTCA[0]\n", self.rows, None
        taken.clear()
        clusters = cluster(features(skeleton, accents, 1), OVERSHOOT)

        def zone(c):
            near = [z for z in zones if abs(z[0] - c.center) <= OVERSHOOT]
            return near[0] if near and not c.accent else None
        for i, c in enumerate(clusters):
            lo, hi = self.points(contours, c, 1, taken)
            if not lo and not hi:
                continue
            size, height = (P_DOTH, d.h + 2) if c.dot else (P_H, d.h)
            z = zone(c)
            on_base = c.dot and abs(c.center - 1) < 0.5
            if z and not c.dot:
                code += f"PUSH[] {S_LO} {z[2]}\nRCVT[]\nWS[]\nPUSH[] {S_N} {P_H}\nRCVT[]\nWS[]\n"
            elif on_base:
                code += f"PUSH[] {S_LO} 0\nWS[]\nPUSH[] {S_N} {P_DOTH}\nRCVT[]\nWS[]\n"
            else:
                above = [k for k, q in enumerate(zones) if q[0] > c.center] or [len(zones) - 1]
                b = zones[max(1, above[0])]
                a = zones[max(1, above[0]) - 1]
                code += (f"PUSH[] {size}\nRCVT[]\nPUSH[] {P_H}\nRCVT[]\nPUSH[] {self.cvt(c.center)}\nRCVT[]\n"
                         f"PUSH[] {a[1]}\nRCVT[]\nPUSH[] {b[1]}\nRCVT[]\nPUSH[] {a[2]}\nRCVT[]\nPUSH[] {b[2]}\nRCVT[]\n"
                         f"PUSH[] {F_BETWEEN}\nCALL[]\n")
                # White below the next stroke, if that one's place is fixed, then above the last.
                for n in clusters[i + 1:]:
                    if zone(n) and n.center - c.center - (height + d.h) / 2 > 1:
                        code += f"PUSH[] {zone(n)[2]}\nRCVT[]\nPUSH[] {F_BELOW}\nCALL[]\n"
                    break
                if prev and c.center - prev[0] - (height + prev[1]) / 2 > 1:
                    code += f"PUSH[] {F_ABOVE}\nCALL[]\n"
            code += self.each(lo, F_LO) + self.each(hi, F_HI) + f"PUSH[] {F_TOP}\nCALL[]\n"
            prev = (c.center, height)
        return code

    def horizontal(self, contours, skeleton, accents, npoints, diagonals):
        d = self.design
        code, taken = "SVTCA[1]\n", set()
        # The glyph moves by half of what rounding adds to its advance.
        code += (f"PUSH[] {S_SHIFT} {npoints + 1}\nGC[0]\nPUSH[] {npoints + 1}\nGC[1]\nSUB[]\nPUSH[] 32\nMUL[]\nWS[]\n")
        clusters = cluster(features(skeleton, accents, 0), 1.0)
        for part in ([c for c in clusters if not c.accent], [c for c in clusters if c.accent]):
            if not part:
                continue
            a, b = part[0], part[-1]
            size, width = (P_DOTW, d.row + 2) if a.dot else (P_W, d.row)
            gap = b.center - a.center
            inner = [c for c in part[1:-1]]
            even = len(inner) == 1 and abs(inner[0].center - (a.center + b.center) / 2) < 0.75
            parts = 2 if even else 1
            white = gap / parts - width > 1
            least = f"PUSH[] {size}\nRCVT[]\nPUSH[] 64\nADD[]\nPUSH[] {parts * 64}\nMUL[]\n" if white else "PUSH[] 0\n"
            code += (f"PUSH[] {parts * 64}\n{least}PUSH[] {size}\nRCVT[]\nPUSH[] {self.cvt(a.center)}\nRCVT[]\n"
                     f"PUSH[] {self.cvt(b.center)}\nRCVT[]\nPUSH[] {F_PAIR}\nCALL[]\n")
            prev = None
            for c in part:
                lo, hi = self.points(contours, c, 0, taken)
                if not lo and not hi:
                    continue
                mine, wide = (P_DOTW, d.row + 2) if c.dot else (P_W, d.row)
                if c is a or c is b:
                    code += (f"PUSH[] {S_LO} {S_FIRST if c is a else S_LAST}\nRS[]\nWS[]\n"
                             f"PUSH[] {S_N} {mine}\nRCVT[]\nWS[]\n")
                else:
                    code += (f"PUSH[] {mine}\nRCVT[]\nPUSH[] {size}\nRCVT[]\nPUSH[] {self.cvt(c.center)}\nRCVT[]\n"
                             f"PUSH[] {self.cvt(a.center)}\nRCVT[]\nPUSH[] {self.cvt(b.center)}\nRCVT[]\n"
                             f"PUSH[] {S_FIRST}\nRS[]\nPUSH[] {S_LAST}\nRS[]\nPUSH[] {F_BETWEEN}\nCALL[]\n")
                    if b.center - c.center - (wide + width) / 2 > 1:
                        code += f"PUSH[] {S_LAST}\nRS[]\nPUSH[] {F_BELOW}\nCALL[]\n"
                    if prev and c.center - prev[0] - (wide + prev[1]) / 2 > 1:
                        code += f"PUSH[] {F_ABOVE}\nCALL[]\n"
                if d.slant:
                    code += (f"PUSH[] {C_DOTW if c.dot else C_W}\nRCVT[]\nPUSH[] {self.cvt(c.center)}\nRCVT[]\n"
                             f"PUSH[] {F_SLANT}\nCALL[]\n" + self.each(lo, F_SLANT_LO) + self.each(hi, F_SLANT_HI))
                else:
                    code += self.each(lo, F_LO) + self.each(hi, F_HI)
                code += f"PUSH[] {F_TOP}\nCALL[]\n"
                prev = (c.center, wide)
        for i, (dx, _) in diagonals.items():
            if i not in taken:
                code += f"PUSH[] {i} {round(dx * 64)} {F_THIN_X}\nCALL[]\n"
                taken.add(i)
        return code + self.each(self.untouched(contours, taken, 0), F_FOLLOW)

    def diagonals(self, contours, skeleton):
        """How the points on diagonal strokes' edges move as the pen widens, as a share of the
        widening: {point: (x, y)}. A point where two edges cross moves to stay on both."""
        d, edges = self.design, []
        for stroke in skeleton:
            for s in stroke:
                if len(s) != 2 or is_dot(stroke):
                    continue
                a, b = [((x + d.slant * y) * K, (y + d.h / 2) * K) for x, y in s]
                t = (b[0] - a[0], b[1] - a[1])
                long = math.hypot(*t)
                n = (-t[1] / long, t[0] / long)
                half = math.hypot(n[0] * d.w, n[1] * d.h) / 2 * K
                upright = abs(s[0][0] - s[1][0]) < 0.05 or abs(s[0][1] - s[1][1]) < 0.05
                for side in (1, -1):
                    edges.append((a, t, long, (n[0] * side, n[1] * side), half, not upright))
        out, i = {}, -1
        for c in contours:
            for x, y, on in c:
                i += 1
                if not on:
                    continue
                mine = []
                for a, t, long, n, half, diagonal in edges:
                    p = (x - a[0], y - a[1])
                    along = (p[0] * t[0] + p[1] * t[1]) / long
                    if abs(p[0] * n[0] + p[1] * n[1] - half) < 2.5 and -half <= along <= long + half:
                        if not any(abs(n[0] - m[0]) + abs(n[1] - m[1]) < 0.02 for m, _ in mine):
                            mine.append((n, diagonal))
                if not any(diagonal for _, diagonal in mine):
                    continue
                if len(mine) == 1:
                    out[i] = (mine[0][0][0] / 2, mine[0][0][1] / 2)
                else:
                    (a, _), (b, _) = mine[:2]
                    det = a[0] * b[1] - a[1] * b[0]
                    if abs(det) > 0.2:
                        out[i] = ((b[1] - a[1]) / 2 / det, (a[0] - b[0]) / 2 / det)
        return out

    def mark(self, contours, hung):
        """A program moving each contour whole: its left edge to a pixel's, and if hung, the
        glyph's top to the capitals'."""
        code, n = "SVTCA[1]\n", 0
        for c in contours:
            mine = list(range(n, n + len(c)))
            left = min(mine, key=lambda i: c[i - n][0])
            code += f"PUSH[] {S_SHIFT} {left}\nGC[1]\nDUP[]\nROUND[00]\nSWAP[]\nSUB[]\nWS[]\n" + self.each(mine, F_FOLLOW)
            n += len(c)
        if hung:
            high = max(range(n), key=lambda i: [p for c in contours for p in c][i][1])
            code += (f"SVTCA[0]\nPUSH[] {S_SHIFT} {P_CAP}\nRCVT[]\nPUSH[] {P_H}\nRCVT[]\nADD[]\nPUSH[] {high}\nGC[1]\nSUB[]\nWS[]\n"
                     + self.each(range(n), F_FOLLOW))
        p = Program()
        p.fromAssembly([line for line in code.split("\n") if line])
        return p

    def program(self, contours, skeleton, accents, lower):
        n = sum(map(len, contours))
        # Horizontal first, while the points' rows are still the design's.
        diagonals = self.diagonals(contours, skeleton)
        text = (self.horizontal(contours, skeleton, accents, n, diagonals)
                + self.vertical(contours, skeleton, accents, lower) + "IUP[0]\nIUP[1]\n")
        for i, (_, dy) in diagonals.items():
            if i not in self.rows and round(dy * 64):
                text += f"PUSH[] {i} {round(dy * 64)} {F_THIN_Y}\nCALL[]\n"
        p = Program()
        p.fromAssembly([line for line in text.split("\n") if line])
        return p


# ---- The fonts

def build(source, style, out):
    design, hinter = Design(style), None
    hinter = Hinter(design)
    glyphs = {g["ucs4"]: g for g in source["glyphs"]}
    order, cmap, glyf, metrics, programs = [], {}, {}, {}, {}
    for code, g in sorted(glyphs.items()):
        name = ".notdef" if code == 0 else UV2AGL.get(code, f"uni{code:04X}")
        if name in glyf:
            name = f"uni{code:04X}"
        order.append(name)
        if code:
            cmap[code] = name
        lower = unicodedata.category(chr(code)) == "Ll" if code else False
        skeleton = [[[(design.x(x), design.y(y, lower)) for x, y in s] for s in stroke] for stroke in strokes(g["outline"])]
        # Dots keep their size whatever the style does to the letters.
        for k, stroke in enumerate(strokes(g["outline"])):
            if is_dot(stroke):
                x0, y0 = (min(p[i] for s in stroke for p in s) for i in (0, 1))
                cx = design.x(x0 + 1) - 1
                cy = design.y(y0, lower)
                skeleton[k] = [[(p[0] - x0 + cx, p[1] - y0 + cy) for p in s] for s in stroke]
        width = g["metrics"]["width"] * design.widen + design.space
        if code in PAIRS:       # a wider pen needs the marks farther apart
            more = design.w - STYLES["Regular"][0]
            skeleton[1] = [[(x + more, y) for x, y in s] for s in skeleton[1]]
            width += more
        if code == 0x2017:
            skeleton[1] = [[(x, y + design.h - STYLES["Regular"][1]) for x, y in s] for s in skeleton[1]]
        accents = accent_strokes(code, glyphs) if code else set()
        for k in accents:       # a taller pen needs accents higher
            low = min(p[1] for s in skeleton[k] for p in s)
            if low > XH:
                up = design.h - STYLES["Regular"][1] + (CAPITAL_ACCENTS if low > design.cap + 2 else 0)
                skeleton[k] = [[(x, y + up) for x, y in s] for s in skeleton[k]]
        dots = [k for k, stroke in enumerate(skeleton) if is_dot(stroke)]
        if len(dots) == 2 and abs(skeleton[dots[0]][0][0][1] - skeleton[dots[1]][0][0][1]) < 0.1:
            # A diaeresis: keep white between its dots.
            more = max(0, design.w + 4.5 - (skeleton[dots[1]][0][0][0] - skeleton[dots[0]][0][0][0])) / 2
            for k, side in zip(dots, (-1, 1)):
                skeleton[k] = [[(x + side * more, y) for x, y in s] for s in skeleton[k]]
        pen = TTGlyphPen(None)
        if skeleton:
            slanted = [[[(x + design.slant * y, y) for x, y in s] for s in stroke] for stroke in skeleton]
            contours = trace(slanted, design)
            for c in contours:
                draw(pen, c)
        glyf[name] = pen.glyph(dropImpliedOnCurves=False)
        if skeleton:
            placed = [[(x, y, f & 1) for (x, y), f in zip(*chunk)] for chunk in chunks(glyf[name])]
            programs[name] = hinter.mark(placed, code in QUOTES) if code in MARKS else hinter.program(placed, skeleton, accents, lower)
        metrics[name] = round(width * K)
    fb = FontBuilder(UPM, isTTF=True)
    fb.setupGlyphOrder(order)
    fb.setupCharacterMap(cmap)
    fb.setupGlyf(glyf)
    table = fb.font["glyf"]
    fb.setupHorizontalMetrics({n: (metrics[n], getattr(table[n], "xMin", 0) if table[n].numberOfContours else 0) for n in order})
    top = max(table[n].yMax for n in order if table[n].numberOfContours)
    bottom = min(table[n].yMin for n in order if table[n].numberOfContours)
    bold, italic = style in ("Bold", "BoldItalic"), design.slant > 0
    weight = WEIGHTS.get(style, 700 if bold else 400)
    fb.setupHorizontalHeader(ascent=top, descent=bottom)
    family, sub = "Twin Sans", {"BoldItalic": "Bold Italic", "SemiBold": "SemiBold"}.get(style, style)
    # A weight that is neither regular nor bold is its own family to older software, its
    # regular style, and Twin Sans SemiBold by the typographic names.
    legacy, legacy_sub = (f"{family} {sub}", "Regular") if style in WEIGHTS else (family, sub)
    extra = {"typographicFamily": family, "typographicSubfamily": sub} if style in WEIGHTS else {}
    fb.setupNameTable({
        "copyright": "Copyright 2023 Keith Packard. A derivative of Hershey Sans.",
        "familyName": legacy, "styleName": legacy_sub, **extra, "uniqueFontIdentifier": f"{VERSION};TwinSans-{style}",
        "fullName": f"{family} {sub}" if sub != "Regular" else family, "version": f"Version {VERSION}",
        "psName": f"TwinSans-{style}", "designer": "Keith Packard", "vendorURL": "https://keithp.com",
        "licenseDescription": "This Font Software is licensed under the SIL Open Font License, Version 1.1.",
        "licenseInfoURL": "https://openfontlicense.org",
    }, mac=False)
    fb.setupOS2(version=4, sTypoAscender=top, sTypoDescender=bottom, sTypoLineGap=0, usWinAscent=top, usWinDescent=-bottom,
                sxHeight=round(INK_XH * K), sCapHeight=round(INK_CAP * K), usWeightClass=weight, achVendID="KP  ",
                fsSelection=0x80 | (0x20 if bold else 0) | (0x01 if italic else 0) | (0x40 if legacy_sub == "Regular" else 0),
                sFamilyClass=0x0800, fsType=0, panose=panose(weight, italic))
    angle = -math.degrees(math.atan(design.slant))
    fb.setupPost(italicAngle=angle, underlinePosition=round(-6 * K), underlineThickness=round(design.h * K))
    if italic:
        fb.font["hhea"].caretSlopeRise, fb.font["hhea"].caretSlopeRun = 1000, round(1000 * design.slant)
    font = fb.font
    font["head"].macStyle = (1 if bold else 0) | (2 if italic else 0)
    font["head"].fontRevision = float(VERSION)
    font["head"].flags = 0x0B       # baseline at 0, side bearings at xMin, whole pixel sizes
    for name, p in programs.items():
        table[name].program = p
    cvt = [0] * (FIRST_CENTER + len(hinter.centers))
    cvt[C_W], cvt[C_H] = round(design.row * K), round(design.h * K)
    cvt[C_DOTW], cvt[C_DOTH] = round((design.row + 2) * K), round((design.h + 2) * K)
    cvt[C_XH], cvt[C_CAP] = round((design.xh + design.h / 2) * K), round((design.cap + design.h / 2) * K)
    cvt[C_BASE] = round(design.h / 2 * K)
    for c, i in hinter.centers.items():
        cvt[i] = c
    from array import array
    font["cvt "] = newTable("cvt ")
    font["cvt "].values = array("h", cvt)
    for tag, text in (("fpgm", FPGM), ("prep", prep())):
        font[tag] = newTable(tag)
        font[tag].program = Program()
        font[tag].program.fromAssembly([strip(line) for line in text_lines(text)])
    font["gasp"] = newTable("gasp")
    font["gasp"].gaspRange = {0xFFFF: 0x0F}
    maxp = font["maxp"]
    maxp.maxZones, maxp.maxTwilightPoints, maxp.maxStorage = 2, 0, 8
    maxp.maxFunctionDefs, maxp.maxInstructionDefs, maxp.maxStackElements = 13, 0, 256
    maxp.maxSizeOfInstructions = max(len(p.getBytecode()) for p in programs.values())
    path = os.path.join(out, f"TwinSans-{style}.ttf")
    font.save(path)
    return path, len(cvt)


def text_lines(text):
    """The assembly without comments."""
    import re
    return [line for line in re.sub(r"/\*.*?\*/", "", text, flags=re.S).split("\n") if line.strip()]


def strip(line):
    return line.strip()


def panose(weight, italic):
    from fontTools.ttLib.tables.O_S_2f_2 import Panose
    p = Panose()
    for k, v in dict(bFamilyType=2, bSerifStyle=15, bWeight={400: 5, 600: 7, 700: 8}[weight], bProportion=3, bContrast=2, bStrokeVariation=2,
                     bArmStyle=2, bLetterForm=9 if italic else 2, bMidline=2, bXHeight=4).items():
        setattr(p, k, v)
    return p


def draw(pen, contour):
    """A contour of on- and off-curve points; it starts at an on-curve one."""
    start = next(i for i, p in enumerate(contour) if p[2])
    c = contour[start:] + contour[:start]
    pen.moveTo(c[0][:2])
    off = []
    for x, y, on in c[1:] + c[:1]:
        if not on:
            off.append((x, y))
        else:
            pen.qCurveTo(*off, (x, y)) if off else pen.lineTo((x, y))
            off = []
    pen.closePath()


def chunks(glyph):
    start = 0
    for end in glyph.endPtsOfContours:
        yield list(glyph.coordinates[start:end + 1]), list(glyph.flags[start:end + 1])
        start = end + 1


if __name__ == "__main__":
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--source", default="/usr/share/gcode-text/TwinSans.stf")
    ap.add_argument("--out", default=here)
    args = ap.parse_args()
    data = json.load(open(args.source))
    for name in STYLES:
        path, n = build(data, name, args.out)
        print(path, os.path.getsize(path), "bytes,", n, "control values")
