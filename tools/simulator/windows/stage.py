#!/usr/bin/env python3
#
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
"""Lay out what the Windows installer installs, for installer.nsi:

    stage.py --program EXE --sdl SDL3-FOLDER --firmware FIRMWARE_SOURCE --cjson CJSON-FOLDER
             --collections FONTS-FOLDER --out STAGE

STAGE/program holds the simulator, SDL3.dll, the firmware's assets (the manual), and
licenses/, the notices of everything the program is made of. STAGE/card/ID holds each
collection of the font-collections branch (FONTS-FOLDER, its fonts/ folder), unpacked as it
goes on the card, each checked against index.json's SHA-256; Microsoft's fonts are left out,
as their license allows only their own installers to be passed on. STAGE/collections.nsh and
STAGE/descriptions.nsh are the installer's sections for them, those for historic scripts and
the full Unifont unchosen at first, and a collection with nothing in it (translations, before
any is reviewed) left out.
"""

import argparse
import hashlib
import io
import json
import os
import re
import shutil
import zipfile

UNCHOSEN = {"historic", "unifont"}


def comment(path, start, end):
    """The text of a source file's notice, from the line matching start to the one matching end."""
    lines = open(path, encoding="utf-8", errors="replace").read().split("\n")
    a = next(i for i, l in enumerate(lines) if re.search(start, l))
    b = next(i for i, l in enumerate(lines) if i > a and re.search(end, l))
    return "\n".join(lines[a:b + 1]) + "\n"


def nsis(text):
    return text.replace("$", "$$").replace('"', "$\\\"")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ("program", "sdl", "firmware", "cjson", "collections", "out"):
        ap.add_argument("--" + name, required=True)
    args = ap.parse_args()
    fw = args.firmware
    shutil.rmtree(args.out, ignore_errors=True)
    program = os.path.join(args.out, "program")
    licenses = os.path.join(program, "licenses")
    os.makedirs(licenses)
    shutil.copy(args.program, os.path.join(program, "duodecimo-simulator.exe"))
    shutil.copy(os.path.join(args.sdl, "bin", "SDL3.dll"), program)
    shutil.copytree(os.path.join(fw, "data"), os.path.join(program, "assets"))

    # Each license's text, and what it covers (NOTICES.txt).
    copies = {
        "Duodecimo.txt": (os.path.join(fw, "..", "host", "LICENSE"), "The Duodecimo firmware and this simulator"),
        "SDL3.txt": (os.path.join(args.sdl, "..", "LICENSE.txt"), "SDL3, the window and keyboard (SDL3.dll)"),
        "FreeType.txt": (os.path.join(fw, "components", "freetype", "freetype", "docs", "FTL.TXT"),
                         "FreeType, under the FreeType License"),
        "HarfBuzz.txt": (os.path.join(fw, "components", "harfbuzz", "COPYING"), "HarfBuzz"),
        "Expat.txt": (os.path.join(fw, "components", "expat", "COPYING"), "Expat"),
        "miniz.txt": (os.path.join(fw, "lib", "miniz", "LICENSE"), "miniz"),
        "JPEGDEC.txt": (os.path.join(fw, "lib", "JPEGDEC-master", "LICENSE"),
                        "JPEGDEC, and the glyphs of Material Icons in the interface's icons, both under the Apache License 2.0"),
        "PNGdec.txt": (os.path.join(fw, "lib", "png", "PNGdec", "LICENSE"), "PNGdec"),
        "cJSON.txt": (os.path.join(args.cjson, "LICENSE"), "cJSON"),
        "Vera-DejaVu.txt": (os.path.join(fw, "src", "fonts", "LICENSE-Vera-DejaVu.txt"),
                            "The built-in Bitstream Vera and DejaVu fonts, and the interface's icons drawn from DejaVu"),
    }
    notices = ["The notices of what the Duodecimo simulator is made of, and what each covers.", ""]
    for name, (path, what) in copies.items():
        shutil.copy(path, os.path.join(licenses, name))
        notices.append(f"{name}: {what}")
    extracted = {
        "zlib.txt": (comment(os.path.join(fw, "lib", "png", "PNGdec", "src", "zlib.h"), r"zlib\.h --", r"\*/"),
                     "zlib, within PNGdec"),
        "TJpgDec.txt": (comment(os.path.join(fw, "lib", "tjpgd3", "src", "tjpgd.c"), r"TJpgDec - Tiny", r"Redistributions of source code must retain"),
                        "TJpgDec"),
        "stb_image.txt": (comment(os.path.join(fw, "lib", "stb_image", "src", "stb_image.h"),
                                  r"This software is available under 2 licenses", r"^\*/"),
                          "stb_image, under the MIT License or in the public domain"),
    }
    for name, (text, what) in extracted.items():
        open(os.path.join(licenses, name), "w").write(text)
        notices.append(f"{name}: {what}")
    hyphenation = os.path.join(fw, "src", "hyphenation", "licenses")
    for name in sorted(os.listdir(hyphenation)):
        shutil.copy(os.path.join(hyphenation, name), os.path.join(licenses, "hyphenation-" + name))
        notices.append(f"hyphenation-{name}: the built-in hyphenation patterns, {name[:-4]}")

    # The collections.
    index = json.load(open(os.path.join(args.collections, "index.json")))
    sections, descriptions = [], []
    unifont_license = None
    for c in index["collections"]:
        data = open(os.path.join(args.collections, c["file"]), "rb").read()
        if hashlib.sha256(data).hexdigest() != c["sha256"]:
            raise SystemExit(f"{c['file']}: not the SHA-256 index.json gives")
        folder = os.path.join(args.out, "card", c["id"])
        count = 0
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            for name in z.namelist():
                if name.endswith("/"):
                    continue
                target = os.path.join(folder, *name.split("/"))
                os.makedirs(os.path.dirname(target), exist_ok=True)
                open(target, "wb").write(z.read(name))
                count += 1
                if c["id"] == "unifont" and name.endswith("licenses/unifont.txt"):
                    unifont_license = z.read(name)
        if not count:
            continue
        # NSIS's /o, a section left unchosen at first, is a flag before the quoted name.
        chosen = "" if c["id"] not in UNCHOSEN else "/o "
        sections.append(f'Section {chosen}"{nsis(c["title"])}" sec_{c["id"]}\n'
                        f'  SetOutPath "$INSTDIR\\card"\n'
                        f'  File /r "${{STAGE}}\\card\\{c["id"]}\\*"\n'
                        f'SectionEnd\n')
        descriptions.append(f'  !insertmacro MUI_DESCRIPTION_TEXT ${{sec_{c["id"]}}} "{nsis(c["description"])}"\n')
    # The interface's fallback is a subset of Unifont, built in.
    if unifont_license:
        open(os.path.join(licenses, "Unifont.txt"), "wb").write(unifont_license)
        notices.append("Unifont.txt: GNU Unifont, whose subset is built in for characters no other font has")
    open(os.path.join(licenses, "NOTICES.txt"), "w").write("\n".join(notices) + "\n")
    open(os.path.join(args.out, "collections.nsh"), "w").write("\n".join(sections))
    open(os.path.join(args.out, "descriptions.nsh"), "w").write("".join(descriptions))
    print(f"{args.out}: the program, {len(notices) - 2} notices, {len(sections)} collections")


if __name__ == "__main__":
    main()
