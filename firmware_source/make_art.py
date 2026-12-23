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

# Before each build (platformio.ini's extra_scripts): draws the art the firmware embeds
# from its programs in art/, into generated/, when a drawing is missing or older than its
# programs: the dog-ear for every board (art/dogears), as each build embeds all, and the
# pictures of art.h (art/logos.5c: the logo's, from art/logo.5c, and the vignettes, from
# art/vignettes.5c and art/cast.5c). Needs Nickle and cairo-5c (Debian's nickle and cairo-5c).

import os
import shutil
import subprocess
import sys

Import("env")

project = env.subst("$PROJECT_DIR")
art = os.path.join(project, "art")
generated = os.path.join(project, "generated")
nickle = shutil.which("nickle")


def stale(output, *inputs):
    if not os.path.exists(output):
        return True
    return any(os.path.getmtime(i) > os.path.getmtime(output) for i in inputs)


def draw(program, args, output):
    if not nickle:
        sys.stderr.write("make_art.py: drawing %s needs nickle (Debian's nickle and cairo-5c)\n" % os.path.basename(output))
        env.Exit(1)
    os.makedirs(generated, exist_ok=True)
    # From art/, where a program loads another (logos.5c loads vignettes.5c, and so on)
    if subprocess.call([nickle, program] + args, stdout=subprocess.DEVNULL, cwd=art) != 0:
        sys.stderr.write("make_art.py: %s failed\n" % os.path.basename(program))
        env.Exit(1)


program = os.path.join(art, "dogear.5c")
sizes = os.path.join(art, "dogears")
with open(sizes) as table:
    for line in table:
        fields = line.split()
        if not fields or fields[0].startswith("#"):
            continue
        name, size, levels = fields
        out = os.path.join(generated, "dogear-" + name)
        if stale(out + ".bin", program, sizes):
            draw(program, [size, levels, out], out + ".bin")

# The pictures, as art.h lists them
LOGOS = ["logo-name", "logo-line-small", "logo-line"]
LOGOS += ["vignette-%s-%s" % (name, page) for name in ("transfer", "opening", "indexing", "standby", "off", "error")
          for page in ("left", "right", "x3")]
LOGOS += ["vignette-" + name for name in ("menu", "library", "settings", "notice")]
LOGOS += ["title-%s%s-%s-%s" % (creature, mirrored, board, size)
          for creature in ("squirrel", "hedgehog", "badger", "mole", "rabbit", "wren")
          for mirrored in ("", "-mirrored") for board in ("diptyx", "x3") for size in ("small", "large")]
programs = [os.path.join(art, name) for name in ("logos.5c", "vignettes.5c", "cast.5c", "logo.5c")]
# The logo's name is set in the titles' face, which fonts.conf finds among the built-in fonts.
inputs = programs + [os.path.join(art, "fonts.conf"), os.path.join(art, "..", "src", "fonts", "Didymus-Bold.ttf")]
if any(stale(os.path.join(generated, name + ".art"), *inputs) for name in LOGOS):
    draw(programs[0], [generated], os.path.join(generated, LOGOS[0] + ".art"))
