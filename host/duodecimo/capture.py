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

"""Capture the Diptyx's screens as one spread image, as a screenshot.

  duodecimo capture NAME       write NAME.png (".png" is added if missing)
  duodecimo capture -i [DIR]   interactive: each Enter captures the next numbered
                               spread into DIR (default: shots); type a name first
                               to add it to the file name; "q" or EOF quits

The left and right pages sit side by side on a gray frame, as the panels do in
the device. --scale enlarges by whole pixels, keeping the 1-bit edges sharp;
--pages also writes each page alone (NAME-L.png, NAME-R.png); --photo also
writes NAME-photo.png, the pages set into a photograph of the device
(top_view_6.JPG from diptyx.dev, by Martijn den Hoed, fetched once into
~/.cache/duodecimo).
"""

import argparse
import urllib.request
import os
import re
import sys

from . import console as cmd
from . import env

FRAME = 160   # the gray around and between the pages
BORDER = 24   # frame width at scale 1
GUTTER = 40   # gap between the pages at scale 1


PHOTO_URL = "https://www.diptyx.dev/images_high_res/top_view_6.JPG"
PHOTO = "top_view_6.JPG"  # its name in the cache folder
# each screen's corners in the photo (top left, top right, bottom right, bottom
# left), from straight lines fit to its edges: the camera sat below the device,
# so the screens widen toward the bottom
SCREENS = {
    "L": [(231.4, 172), (706.0, 172), (700.0, 797), (182.1, 797)],
    "R": [(892.0, 171), (1363.5, 171), (1419.4, 796), (901.8, 796)],
}
PAPER = (224, 233, 232)  # the blank right screen, lit unevenly; see paper()
INK = (45, 50, 53)       # the highlighted library entry


def grab(port, timeout):
    out = cmd.send(port, cmd.RATES["screens"], timeout, until=b"FBDUMP END")
    if b"FBDUMP END" not in out:
        raise RuntimeError("no complete screen dump arrived")
    pages = cmd.pages(out)
    # The dump leaves out white runs, so a blank page sends nothing at all.
    for name in ("L", "R"):
        pages.setdefault(name, [bytearray([255]) * cmd.WIDTH for _ in range(cmd.HEIGHT)])
    return pages


def scaled(rows, scale):
    if scale == 1:
        return rows
    out = []
    for row in rows:
        wide = bytearray(b for b in row for _ in range(scale))
        out.extend(bytearray(wide) for _ in range(scale))
    return out


def spread(pages, scale):
    left, right = scaled(pages["L"], scale), scaled(pages["R"], scale)
    border, gutter = BORDER * scale, GUTTER * scale
    width = 2 * border + gutter + len(left[0]) + len(right[0])
    edge = bytearray([FRAME]) * width
    rows = [bytearray(edge) for _ in range(border)]
    for l, r in zip(left, right):
        rows.append(bytearray([FRAME]) * border + l + bytearray([FRAME]) * gutter + r + bytearray([FRAME]) * border)
    rows.extend(bytearray(edge) for _ in range(border))
    return rows


def solve(a, b):
    """Solve the linear system a x = b by Gaussian elimination."""
    n = len(b)
    m = [list(row) + [v] for row, v in zip(a, b)]
    for i in range(n):
        k = max(range(i, n), key=lambda r: abs(m[r][i]))
        m[i], m[k] = m[k], m[i]
        for r in range(n):
            if r != i:
                f = m[r][i] / m[i][i]
                m[r] = [x - f * y for x, y in zip(m[r], m[i])]
    return [m[i][n] / m[i][i] for i in range(n)]


def perspective(dst, src):
    """PIL PERSPECTIVE coefficients mapping each dst point to its src point."""
    a, b = [], []
    for (x, y), (u, v) in zip(dst, src):
        a.append([x, y, 1, 0, 0, 0, -u * x, -u * y]); b.append(u)
        a.append([0, 0, 0, x, y, 1, -v * x, -v * y]); b.append(v)
    return solve(a, b)


def paper(photo, quad):
    """Fit each color channel of a screen's blank paper as a plane, a + b x + c y.

    The left screen of the photo shows the library; its text is skipped by
    sampling only pixels near the paper color."""
    from PIL import Image
    px = photo.load()
    x0, x1 = min(p[0] for p in quad) + 20, max(p[0] for p in quad) - 20
    y0, y1 = min(p[1] for p in quad) + 20, max(p[1] for p in quad) - 20
    samples = [(x, y, px[x, y]) for x in range(int(x0), int(x1), 8) for y in range(int(y0), int(y1), 8)
               if sum(abs(c - p) for c, p in zip(px[x, y], PAPER)) < 30]
    planes = []
    for ch in range(3):
        sums = [[0.0] * 3 for _ in range(3)]
        rhs = [0.0] * 3
        for x, y, c in samples:
            v = (1, x, y)
            for i in range(3):
                rhs[i] += v[i] * c[ch]
                for j in range(3):
                    sums[i][j] += v[i] * v[j]
        planes.append(solve(sums, rhs))
    w, h = photo.size
    # build each channel from its plane on a coarse grid, then smooth it up
    gw, gh = w // 8 + 1, h // 8 + 1
    chans = []
    for a, b, c in planes:
        g = Image.new("L", (gw, gh))
        g.putdata([max(0, min(255, round(a + b * x * 8 + c * y * 8))) for y in range(gh) for x in range(gw)])
        chans.append(g.resize((gw * 8, gh * 8), Image.BILINEAR).crop((0, 0, w, h)))
    return Image.merge("RGB", chans)


def photo_of(pages, path):
    """Set the pages into the photograph of the device."""
    try:
        from PIL import Image, ImageChops, ImageDraw, ImageFilter
    except ImportError:
        raise RuntimeError("--photo needs Pillow (python3-pil)")
    cached = os.path.join(env.cache_dir(), PHOTO)
    if not os.path.exists(cached):
        os.makedirs(os.path.dirname(cached), exist_ok=True)
        urllib.request.urlretrieve(PHOTO_URL, cached)
    photo = Image.open(cached).convert("RGB")
    over = 4  # warp from an enlarged page, so the edges antialias
    for name, quad in SCREENS.items():
        rows = pages[name]
        page = Image.frombytes("L", (len(rows[0]), len(rows)), b"".join(bytes(r) for r in rows))
        page = page.resize((page.width * over, page.height * over), Image.NEAREST)
        corners = [(0, 0), (page.width, 0), (page.width, page.height), (0, page.height)]
        coeffs = perspective(quad, corners)
        shade = page.transform(photo.size, Image.PERSPECTIVE, coeffs, Image.BICUBIC, fillcolor=255)
        shade = shade.filter(ImageFilter.GaussianBlur(0.6))  # the photo's softness
        mask = Image.new("L", photo.size)
        ImageDraw.Draw(mask).polygon(quad, fill=255)
        # the bezel's opening has rounded corners: keep the photo's dark bezel there
        bezel = photo.convert("L").point(lambda v: 255 if v > 120 else 0)
        rounded = Image.new("L", photo.size)
        for x, y in quad:
            ImageDraw.Draw(rounded).rectangle((x - 14, y - 14, x + 14, y + 14), fill=255)
        mask = ImageChops.subtract(mask, ImageChops.subtract(rounded, bezel))
        ink = Image.new("RGB", photo.size, INK)
        screen = Image.composite(paper(photo, quad), ink, shade)
        photo = Image.composite(screen, photo, mask)
    photo.save(path)


def save(pages, base, scale, separate, photo=False):
    cmd.png(base + ".png", spread(pages, scale))
    print(base + ".png")
    if photo:
        photo_of(pages, base + "-photo.png")
        print(base + "-photo.png")
    if separate:
        for name in ("L", "R"):
            cmd.png(f"{base}-{name}.png", scaled(pages[name], scale))
            print(f"{base}-{name}.png")


def interactive(args):
    os.makedirs(args.dir, exist_ok=True)
    taken = [int(m.group(1)) for f in os.listdir(args.dir) if (m := re.match(r"(\d+)", f))]
    n = max(taken, default=0) + 1
    while True:
        try:
            label = input(f"[{n:02d}] name (Enter captures, q quits): ").strip()
        except EOFError:
            print()
            return 0
        if label == "q":
            return 0
        slug = re.sub(r"[^A-Za-z0-9]+", "-", label).strip("-").lower()
        base = os.path.join(args.dir, f"{n:02d}" + (f"-{slug}" if slug else ""))
        try:
            save(grab(args.port, args.timeout), base, args.scale, args.pages, args.photo)
            n += 1
        except RuntimeError as e:
            print(e, file=sys.stderr)


def main(argv=None):
    ap = argparse.ArgumentParser(prog="duodecimo capture", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("name", nargs="?", help="output file (one capture)")
    ap.add_argument("-i", "--interactive", nargs="?", const="shots", metavar="DIR", dest="dir",
                    help="capture numbered spreads into DIR (default: shots)")
    ap.add_argument("--scale", type=int, default=1, help="enlarge by this whole factor (default 1)")
    ap.add_argument("--pages", action="store_true", help="also write each page alone")
    ap.add_argument("--photo", action="store_true", help="also set the pages into a photo of the device")
    ap.add_argument("--port", default=None, help="the device's serial port (default: found by its USB ID)")
    ap.add_argument("--timeout", type=float, default=120, help="seconds to wait for a dump (default 120)")
    args = ap.parse_args(argv)
    args.port = cmd.require_port(args.port)
    # The screens are dumped by the main loop, which waits while the device asks about USB.
    state = cmd.status(args.port)
    if state and state.get("usb") == "question":
        sys.exit(cmd.QUESTION)

    if args.dir:
        return interactive(args)
    if not args.name:
        ap.error("give a NAME or -i")
    base = args.name[:-4] if args.name.endswith(".png") else args.name
    try:
        save(grab(args.port, args.timeout), base, args.scale, args.pages, args.photo)
    except RuntimeError as e:
        print(e, file=sys.stderr)
        return 1
    return 0

