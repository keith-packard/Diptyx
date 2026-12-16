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
"""Write firmware_source/src/bidiTables.h, the tables of the bidirectional algorithm
(src/bidi.cpp), from the Unicode Character Database: each code point's Bidi_Class, from
extracted/DerivedBidiClass.txt (with its @missing defaults for unassigned code points), and
the paired brackets of BidiBrackets.txt.

Usage: bidi-tables.py [--unchecked] UCD-DIR [OUTPUT]

UCD-DIR holds the two files, as https://www.unicode.org/Public/18.0.0/ucd/ has them (the
first in extracted/ there, or beside the other); each is checked against the SHA-256 below,
so the tables always come from the same data. --unchecked takes a distribution's copy of
another version (Debian's unicode-data, /usr/share/unicode) as it is, naming its version from
DerivedBidiClass.txt's first line."""

import hashlib
import os
import re
import sys

VERSION = '18.0.0'
FILES = {
    'DerivedBidiClass.txt': 'd9e23222522551348ea1ccfbb4f62efbf98982afb95840f8959c08ed992c5607',
    'BidiBrackets.txt': '4b3b62e4a14b84ee752808c810c602534921c09a4a1bf78cfbee566d66c125b3',
}
# The order of Bidi::Class (include/bidi.h).
CLASSES = ['L', 'R', 'AL', 'EN', 'ES', 'ET', 'AN', 'CS', 'NSM', 'BN', 'B', 'S', 'WS', 'ON',
           'LRE', 'LRO', 'RLE', 'RLO', 'PDF', 'LRI', 'RLI', 'FSI', 'PDI']
LONG = {'Left_To_Right': 'L', 'Right_To_Left': 'R', 'Arabic_Letter': 'AL', 'European_Number': 'EN',
        'European_Separator': 'ES', 'European_Terminator': 'ET', 'Arabic_Number': 'AN',
        'Common_Separator': 'CS', 'Nonspacing_Mark': 'NSM', 'Boundary_Neutral': 'BN',
        'Paragraph_Separator': 'B', 'Segment_Separator': 'S', 'White_Space': 'WS',
        'Other_Neutral': 'ON', 'Left_To_Right_Embedding': 'LRE', 'Left_To_Right_Override': 'LRO',
        'Right_To_Left_Embedding': 'RLE', 'Right_To_Left_Override': 'RLO',
        'Pop_Directional_Format': 'PDF', 'Left_To_Right_Isolate': 'LRI',
        'Right_To_Left_Isolate': 'RLI', 'First_Strong_Isolate': 'FSI',
        'Pop_Directional_Isolate': 'PDI'}
BLOCK = 128          # code points a second-stage block covers
LIMIT = 0x110000


CHECKED = True


def read(directory, name):
    for path in (os.path.join(directory, name), os.path.join(directory, 'extracted', name)):
        if os.path.exists(path):
            data = open(path, 'rb').read()
            digest = hashlib.sha256(data).hexdigest()
            if CHECKED and digest != FILES[name]:
                sys.exit(f'{path}: SHA-256 {digest}, not Unicode {VERSION}\'s {FILES[name]}')
            return data.decode('utf-8').splitlines()
    sys.exit(f'{name} not found in {directory}')


def span(field):
    first, _, last = field.strip().partition('..')
    return int(first, 16), int(last or first, 16)


def classes(lines):
    table = [CLASSES.index('L')] * LIMIT
    # The @missing lines give the defaults for code points the data does not list; later
    # lines take precedence over earlier ones, and listed code points over all of them.
    for line in lines:
        if line.startswith('# @missing:'):
            fields = line[len('# @missing:'):].split(';')
            first, last = span(fields[0])
            value = CLASSES.index(LONG[fields[1].strip()])
            for c in range(first, last + 1):
                table[c] = value
    for line in lines:
        line = line.split('#', 1)[0].strip()
        if not line:
            continue
        fields = line.split(';')
        first, last = span(fields[0])
        value = CLASSES.index(fields[1].strip())
        for c in range(first, last + 1):
            table[c] = value
    return table


def brackets(lines):
    pairs = []
    for line in lines:
        line = line.split('#', 1)[0].strip()
        if not line:
            continue
        code, pair, kind = (f.strip() for f in line.split(';'))
        pairs.append((int(code, 16), int(pair, 16), kind == 'o'))
    return sorted(pairs)


def main():
    global CHECKED, VERSION
    args = sys.argv[1:]
    if args[:1] == ['--unchecked']:
        CHECKED = False
        args = args[1:]
    if len(args) not in (1, 2):
        sys.exit(__doc__)
    directory = args[0]
    output = args[1] if len(args) == 2 else os.path.join(
        os.path.dirname(os.path.abspath(__file__)), '..', 'firmware_source', 'src', 'bidiTables.h')
    derived = read(directory, 'DerivedBidiClass.txt')
    if not CHECKED:
        m = re.match(r'# DerivedBidiClass-([0-9.]+)\.txt', derived[0])
        VERSION = m.group(1) if m else 'unknown'
    table = classes(derived)
    pairs = brackets(read(directory, 'BidiBrackets.txt'))

    blocks, index = [], []
    seen = {}
    for start in range(0, LIMIT, BLOCK):
        block = tuple(table[start:start + BLOCK])
        if block not in seen:
            seen[block] = len(blocks)
            blocks.append(block)
        index.append(seen[block])
    assert len(blocks) < 65536
    index_type = 'uint8_t' if len(blocks) < 256 else 'uint16_t'

    out = []
    out.append(f'''/*
 * Generated by tools/bidi-tables.py from the Unicode Character Database {VERSION}
 * (extracted/DerivedBidiClass.txt and BidiBrackets.txt). Do not edit.
 *
 * Unicode data: © 1991-2026 Unicode, Inc.
 * Distributed under the Unicode License v3
 * (https://www.unicode.org/license.txt): permission is granted, free of charge, to deal in
 * the data files without restriction, provided that this copyright and permission notice
 * appear with all copies of the data files and any derivative works.
 */
#pragma once
#include <stdint.h>

// Each code point's Bidi_Class (a Bidi::Class): bidiClassBlocks[bidiClassIndex[c / {BLOCK}]][c % {BLOCK}].
static const unsigned BIDI_CLASS_BLOCK = {BLOCK};
static const {index_type} bidiClassIndex[{len(index)}] = {{''')
    for i in range(0, len(index), 24):
        out.append('    ' + ', '.join(str(v) for v in index[i:i + 24]) + ',')
    out.append('};')
    out.append(f'static const uint8_t bidiClassBlocks[{len(blocks)}][{BLOCK}] = {{')
    for block in blocks:
        out.append('    {')
        for i in range(0, BLOCK, 32):
            out.append('        ' + ', '.join(str(v) for v in block[i:i + 32]) + ',')
        out.append('    },')
    out.append('};')
    out.append('')
    out.append('// The paired brackets (Bidi_Paired_Bracket and Bidi_Paired_Bracket_Type), by code point.')
    out.append('struct BidiBracket {\n    uint32_t code;\n    uint32_t pair;\n    bool opening;\n};')
    out.append(f'static const BidiBracket bidiBrackets[{len(pairs)}] = {{')
    for code, pair, opening in pairs:
        out.append(f'    {{0x{code:04X}, 0x{pair:04X}, {"true" if opening else "false"}}},')
    out.append('};')
    open(output, 'w').write('\n'.join(out) + '\n')
    size = len(index) * (1 if index_type == 'uint8_t' else 2) + len(blocks) * BLOCK + len(pairs) * 12
    print(f'{output}: {len(blocks)} blocks of {BLOCK}, {len(pairs)} brackets, about {size} bytes')


if __name__ == '__main__':
    main()
