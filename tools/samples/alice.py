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
"""Make the sample Alice: our edition of Alice's Adventures in Wonderland (Standard Ebooks'
edition with Tenniel's illustrations, its pictures placed and pages set as Macmillan's first
edition of 1866 sets them), published as ours rather than under Standard Ebooks' name. Their
work, and ours, is dedicated to the public domain (CC0); their credit stays in the imprint
and colophon, which say what we changed. Their certification of the book's accessibility,
and their catalog record (onix.xml), are of their edition, so they are left out.

    alice.py INPUT.epub OUTPUT.epub
    alice.py INPUT-DIR OUTPUT.epub

INPUT.epub must be our edition, checked by its SHA-256. INPUT-DIR is the same edition
unpacked (as Debian's source package carries it, the EPUB being a zip of its source); it is
not checked. Either way the book is written with the mimetype first and the rest in name
order, so both make the same file.
"""

import hashlib
import os
import re
import sys
import uuid
import zipfile

INPUT_SHA256 = "926be13e5f393f21a4fc39dbd2e0072a43e947de1101f931eeadb03e34f3f832"
SE_URL = "https://standardebooks.org/ebooks/lewis-carroll/alices-adventures-in-wonderland/john-tenniel"
IDENTIFIER = "urn:uuid:" + str(uuid.uuid5(uuid.NAMESPACE_URL, SE_URL + "#diptyx-first-edition-layout"))
PROJECT = "https://github.com/keith-packard/Diptyx"
MODIFIED = "2026-12-18T00:42:00Z"   # when the layout was last changed
FIXED_DATE = (2026, 12, 7, 19, 5, 42)


def opf(text):
    text = text.replace(f'<dc:identifier id="uid">{SE_URL}</dc:identifier>',
                        f'<dc:identifier id="uid">{IDENTIFIER}</dc:identifier>\n\t\t<dc:source>{SE_URL}</dc:source>')
    text = re.sub(r'<meta property="dcterms:modified">[^<]*</meta>', f'<meta property="dcterms:modified">{MODIFIED}</meta>', text)
    text = text.replace('<dc:publisher id="publisher">Standard Ebooks</dc:publisher>',
                        '<dc:publisher id="publisher">The Diptyx project, after Standard Ebooks</dc:publisher>')
    text = text.replace('<meta property="file-as" refines="#publisher">Standard Ebooks</meta>',
                        '<meta property="file-as" refines="#publisher">Diptyx project, The</meta>')
    text = text.replace('<link href="https://standardebooks.org/" refines="#publisher" rel="schema:url"/>',
                        f'<link href="{PROJECT}" refines="#publisher" rel="schema:url"/>')
    for role in ("bkd", "mdc"):
        text = text.replace(f'\t\t<meta property="role" refines="#publisher" scheme="marc:relators">{role}</meta>\n', '')
    text = re.sub(r'\t\t<meta id="conformance-statement"[^\n]*\n', '', text)
    text = re.sub(r'\t\t<meta property="a11y:certifiedBy"[^\n]*\n', '', text)
    text = re.sub(r'\t\t<link href="onix.xml"[^\n]*\n', '', text)
    return text


def colophon(text):
    ours = ('<p>This edition was adapted from Standard Ebooks’ for the<br/>\n'
            f'\t\t\t<a href="{PROJECT}">Diptyx</a> e-reader:<br/>\n'
            '\t\t\tits pictures are placed, and its pages set,<br/>\n'
            '\t\t\tas Macmillan’s first edition of <time>1866</time> sets them.<br/>\n'
            '\t\t\tThe wording is Standard Ebooks’.<br/>\n'
            '\t\t\tIt too is dedicated to the public domain.</p>\n\t\t\t')
    return text.replace('<p class="nth-last-child-2">This edition was released on',
                        ours + '<p class="nth-last-child-2">Standard Ebooks’ edition was released on')


def entries(path):
    """The input's files as (name, bytes), the mimetype first and the rest in name order, so
    the EPUB and its unpacked copy make the same book, byte for byte."""
    if os.path.isdir(path):
        names = [os.path.relpath(os.path.join(top, f), path).replace(os.sep, "/")
                 for top, _, files in os.walk(path) for f in files]
        read = lambda name: open(os.path.join(path, name), "rb").read()
    else:
        data = open(path, "rb").read()
        digest = hashlib.sha256(data).hexdigest()
        if digest != INPUT_SHA256:
            sys.exit(f"{path}: SHA-256 {digest}, not our edition's {INPUT_SHA256}")
        source = zipfile.ZipFile(path)
        names = [name for name in source.namelist() if not name.endswith("/")]
        read = source.read
    for name in sorted(names, key=lambda name: (name != "mimetype", name)):
        yield name, read(name)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    with zipfile.ZipFile(sys.argv[2], "w") as out:
        for name, body in entries(sys.argv[1]):
            if name == "epub/onix.xml":
                continue
            if name == "epub/content.opf":
                body = opf(body.decode()).encode()
            elif name == "epub/toc.ncx":
                body = body.replace(SE_URL.encode(), IDENTIFIER.encode())
            elif name == "epub/text/colophon.xhtml":
                body = colophon(body.decode()).encode()
            entry = zipfile.ZipInfo(name, FIXED_DATE)
            entry.external_attr = 0o644 << 16
            # The mimetype first and stored, as EPUB requires; the rest compressed.
            entry.compress_type = zipfile.ZIP_STORED if name == "mimetype" else zipfile.ZIP_DEFLATED
            out.writestr(entry, body)


if __name__ == "__main__":
    main()
