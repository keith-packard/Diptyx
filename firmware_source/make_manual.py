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

"""Build data/userManual.epub, the manual the device opens from its main menu, from manual/.

manual/ holds the EPUB's files as they are packed: mimetype, META-INF, and OEBPS, with a
chapter per file in OEBPS/Text and pictures in OEBPS/Images (most of them captures of the
device's pages, 480 by 648 pixels, which the device draws as whole pages). Run it from
firmware_source after editing them, then "pio run -t buildfs" to build the assets partition:

    python3 make_manual.py
"""

import os
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
SOURCE = os.path.join(HERE, "manual")
EPUB = os.path.join(HERE, "data", "userManual.epub")


def main():
    with zipfile.ZipFile(EPUB, "w") as epub:
        # An EPUB's mimetype comes first and uncompressed, so readers can identify it.
        epub.write(os.path.join(SOURCE, "mimetype"), "mimetype", zipfile.ZIP_STORED)
        for top in ("META-INF", "OEBPS"):
            for folder, dirs, files in sorted(os.walk(os.path.join(SOURCE, top))):
                dirs.sort()
                for name in sorted(files):
                    path = os.path.join(folder, name)
                    epub.write(path, os.path.relpath(path, SOURCE), zipfile.ZIP_DEFLATED, 9)
    print(f"wrote {os.path.relpath(EPUB, HERE)}")


if __name__ == "__main__":
    main()
