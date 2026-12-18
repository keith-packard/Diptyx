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
"""Write firmware_source/src/langTables.h, the languages whose orthographies the firmware
knows (FontHandler's language-aware font choice): for each, its tag, its script (ISO 15924),
and the letters it is written with, from the Unicode Common Locale Data Repository's main
exemplar characters (common/main/LOCALE.xml), as fontconfig's orthographies are used: a
font that has them all supports the language.

Usage: lang-tables.py [--unchecked] CLDR-COMMON.zip|CLDR-DIR [OUTPUT]

Han, kana, and Hangul are tested by a sample of SAMPLE letters (below). The zip is cldr-common-49.zip from https://unicode.org/Public/cldr/49/, checked against the
SHA-256 below, so the tables always come from the same data. --unchecked takes a
distribution's copy of another version as it is: the zip, or a folder holding common/main
(Debian's unicode-cldr-core, /usr/share/unicode/cldr). A precomposed letter (ū) is kept
with its canonical decomposition (u and a combining macron), which HarfBuzz composes or
decomposes as the font has them, so either covers it."""

import hashlib
import os
import re
import sys
import unicodedata
import zipfile

VERSION = '49'
SHA256 = '78403d8d6fb1fed6e208bf9001bf5be00bb5abfd9f8110dae062bf49309d6a89'

# The languages, by CLDR locale, with the script each is written in here (the locale's
# default unless named). Those of the scripts the firmware shapes come first, then the
# others a book's text may lack in the reader's font.
LANGUAGES = [
    # Arabic script; Urdu and Kashmiri are customarily set in Nastaliq.
    ('ar', 'Arab'), ('fa', 'Arab'), ('ur', 'Arab'), ('ks', 'Arab'), ('ps', 'Arab'), ('sd', 'Arab'),
    ('ckb', 'Arab'), ('pa_Arab', 'Arab'),
    ('he', 'Hebr'), ('yi', 'Hebr'),
    ('hi', 'Deva'), ('mr', 'Deva'), ('ne', 'Deva'), ('sa', 'Deva'),
    ('bn', 'Beng'), ('as', 'Beng'), ('pa', 'Guru'), ('gu', 'Gujr'), ('or', 'Orya'),
    ('ta', 'Taml'), ('te', 'Telu'), ('kn', 'Knda'), ('ml', 'Mlym'), ('si', 'Sinh'),
    ('th', 'Thai'), ('lo', 'Laoo'), ('km', 'Khmr'), ('my', 'Mymr'), ('bo', 'Tibt'), ('dz', 'Tibt'),
    ('am', 'Ethi'), ('ti', 'Ethi'), ('ka', 'Geor'), ('hy', 'Armn'),
    ('el', 'Grek'),
    ('ru', 'Cyrl'), ('uk', 'Cyrl'), ('be', 'Cyrl'), ('bg', 'Cyrl'), ('sr', 'Cyrl'), ('mk', 'Cyrl'),
    ('kk', 'Cyrl'), ('mn', 'Cyrl'),
    ('ja', 'Jpan'), ('zh', 'Hans'), ('zh_Hant', 'Hant'), ('ko', 'Kore'),
    ('en', 'Latn'), ('fr', 'Latn'), ('de', 'Latn'), ('es', 'Latn'), ('it', 'Latn'), ('pt', 'Latn'),
    ('nl', 'Latn'), ('sv', 'Latn'), ('da', 'Latn'), ('no', 'Latn'), ('fi', 'Latn'), ('is', 'Latn'),
    ('pl', 'Latn'), ('cs', 'Latn'), ('sk', 'Latn'), ('sl', 'Latn'), ('hr', 'Latn'), ('hu', 'Latn'),
    ('ro', 'Latn'), ('tr', 'Latn'), ('lt', 'Latn'), ('lv', 'Latn'), ('et', 'Latn'), ('ga', 'Latn'),
    ('cy', 'Latn'), ('ca', 'Latn'), ('eu', 'Latn'), ('vi', 'Latn'), ('sq', 'Latn'), ('mt', 'Latn'),
]
LIMIT = 128   # bits in a font's language set (FontHandler::fontFamily::langs)
# Han, kana, and Hangul sets run to thousands (Korean lists all 11,172 syllables); a font of
# these scripts has the set or a small part of it, so an evenly spaced sample of this many
# tells them apart.
SAMPLE = 600


def unicode_set(text):
    """The code points of a CLDR UnicodeSet such as [a b c {ch} ā-ă \\u0644]: its single
    characters, ranges, and the characters of its strings."""
    text = text.strip()
    assert text.startswith('[') and text.endswith(']'), text
    body = text[1:-1]
    chars, i = [], 0

    def one(i):
        if body[i] == '\\':
            if body[i + 1] == 'u':
                return chr(int(body[i + 2:i + 6], 16)), i + 6
            if body[i + 1] == 'U':
                return chr(int(body[i + 2:i + 10], 16)), i + 10
            if body[i + 1] == 'x' and body[i + 2] == '{':
                end = body.index('}', i)
                return chr(int(body[i + 3:end], 16)), end + 1
            return body[i + 1], i + 2
        return body[i], i + 1

    while i < len(body):
        if body[i].isspace():
            i += 1
            continue
        if body[i] == '{':
            end = body.index('}', i)
            j = i + 1
            while j < end:
                c, j = one(j)
                if not c.isspace():
                    chars.append(c)
            i = end + 1
            continue
        c, i = one(i)
        if i < len(body) and body[i] == '-' and i + 1 < len(body):
            last, i = one(i + 1)
            chars += [chr(x) for x in range(ord(c), ord(last) + 1)]
        else:
            chars.append(c)
    return sorted(set(chars))


class Folder:
    """A CLDR folder, read as the release's zip is."""
    def __init__(self, path):
        self.path = path

    def read(self, name):
        try:
            return open(os.path.join(self.path, name), 'rb').read()
        except FileNotFoundError:
            raise KeyError(name)


def exemplars(archive, locale):
    """The locale's main exemplar characters, from the locale or the language it falls back to."""
    for name in (locale, locale.split('_')[0]):
        path = f'common/main/{name}.xml'
        try:
            xml = archive.read(path).decode('utf-8')
        except KeyError:
            continue
        m = re.search(r'<exemplarCharacters>([^<]*)</exemplarCharacters>', xml)
        if m:
            text = m.group(1).replace('&amp;', '&').replace('&lt;', '<').replace('&gt;', '>')
            return unicode_set(text)
    sys.exit(f'{locale}: no exemplar characters')


def main():
    global VERSION
    args = sys.argv[1:]
    checked = args[:1] != ['--unchecked']
    if not checked:
        args = args[1:]
    if len(args) not in (1, 2):
        sys.exit(__doc__)
    if checked:
        data = open(args[0], 'rb').read()
        digest = hashlib.sha256(data).hexdigest()
        if digest != SHA256:
            sys.exit(f'{args[0]}: SHA-256 {digest}, not CLDR {VERSION}\'s {SHA256}')
    if os.path.isdir(args[0]):
        archive = Folder(args[0])
        VERSION = f'(as found in {args[0]})'
    else:
        archive = zipfile.ZipFile(args[0])
        if not checked:
            VERSION = f'(as found in {args[0]})'
    output = args[1] if len(args) == 2 else os.path.join(
        os.path.dirname(os.path.abspath(__file__)), '..', 'firmware_source', 'src', 'langTables.h')
    assert len(LANGUAGES) <= LIMIT

    # Each letter is a word, or for one with a canonical decomposition, the composed letter
    # with DECOMPOSED and the count, then the decomposition.
    items, entries = [], []
    for locale, script in LANGUAGES:
        first = len(items)
        letters = [c for c in exemplars(archive, locale) if unicodedata.category(c)[0] in 'LMN']
        if len(letters) > SAMPLE:
            letters = [letters[i * len(letters) // SAMPLE] for i in range(SAMPLE)]
        for c in letters:
            nfd = unicodedata.normalize('NFD', c)
            # A Hangul syllable is drawn whole, as fonts have them; its jamo are not used.
            if nfd != c and not 0xAC00 <= ord(c) <= 0xD7A3:
                items.append(0x80000000 | (len(nfd) << 24) | ord(c))
                items += [ord(d) for d in nfd]
            else:
                items.append(ord(c))
        tag = locale.replace('_', '-')
        entries.append((tag, script, first, len(items) - first, len(letters)))

    table_id = hashlib.sha256(repr((VERSION, LANGUAGES, items)).encode()).hexdigest()[:8]
    out = [f'''/*
 * Generated by tools/lang-tables.py from the Unicode Common Locale Data Repository {VERSION}
 * (each locale's common/main/LOCALE.xml, its main exemplar characters). Do not edit.
 *
 * CLDR data: © 1991-2026 Unicode, Inc.
 * Distributed under the Unicode License v3
 * (https://www.unicode.org/license.txt): permission is granted, free of charge, to deal in
 * the data files without restriction, provided that this copyright and permission notice
 * appear with all copies of the data files and any derivative works.
 */
#pragma once
#include <stdint.h>

// Names these tables, so a font index made with others is made again.
#define LANG_TABLE_ID "{table_id}"

// A language's letters in langLetters: each a code point, or a composed letter marked
// LANG_DECOMPOSED with its decomposition's length in bits 24 to 30, followed by it.
static const uint32_t LANG_DECOMPOSED = 0x80000000u;
static const uint32_t langLetters[{len(items)}] = {{''']
    for i in range(0, len(items), 10):
        out.append('    ' + ', '.join(f'0x{v:x}' for v in items[i:i + 10]) + ',')
    out.append('};')
    out.append('')
    out.append('// Each language: its BCP 47 tag, its script (ISO 15924), and its letters in langLetters.')
    out.append('struct LangOrthography {\n    const char *tag;\n    const char *script;\n    uint32_t first;\n    uint32_t count;\n};')
    out.append(f'static const LangOrthography langOrthographies[{len(entries)}] = {{')
    for tag, script, first, count, letters in entries:
        out.append(f'    {{"{tag}", "{script}", {first}, {count}}}, // {letters} letters')
    out.append('};')
    open(output, 'w').write('\n'.join(out) + '\n')
    print(f'{output}: {len(entries)} languages, {len(items)} words, {len(items) * 4 + len(entries) * 16} bytes, '
          f'table {table_id}')


if __name__ == '__main__':
    main()
