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

"""check.py TOKEN-BOUND [BOOKS]: TokenBound, through the token-bound program, over made-up
documents (each read in pieces of several pseudo-random sizes) and, given BOOKS, every XML
file of the EPUBs under it. Each output must hold no token past the bound; a document Expat
reads must still be one Expat reads; one within the bounds must pass unchanged; and each
byte passed on must be the byte of the input its offset names."""

import os, random, re, subprocess, sys, tempfile, xml.parsers.expat, zipfile

PROGRAM = sys.argv[1]
TOKEN_MOST = 2048
# Tokens as Expat holds them: a DOCTYPE's ends at its internal subset's "[".
TOKEN = re.compile(rb'<!--.*?-->|<\?.*?\?>|<!\[CDATA\[.*?\]\]>|<![A-Za-z][^>\[]*[>\[]|</?[A-Za-z][^>]*>|&[^;<\s"\']*;?', re.S)
NAME = re.compile(rb'</?([^\s/>=]+)|\s([^\s/>="\']+)\s*=')
ATTRIBUTES_MOST, NAME_MOST = 32, 64

DEPTH_MOST = 64
ELEMENT = re.compile(rb'<(/?)([A-Za-z][^\s/>]*)(?:[^>"\']|"[^"]*"|\'[^\']*\')*?(/?)>|<!--.*?-->|<!\[CDATA\[.*?\]\]>|<\?.*?\?>', re.S)

def deepest(data):
    """The depth of the deepest element, empty ones too (which are visited a level deeper)."""
    depth = most = 0
    for m in ELEMENT.finditer(data):
        if not m.group(2): continue
        if m.group(1): depth -= 1
        elif m.group(3): most = max(most, depth + 1)
        else:
            depth += 1
            most = max(most, depth)
    return most

def within(data):
    """Whether no bound applies: tokens short enough, names and references too, few attributes,
    elements nested no deeper than the bound."""
    if longest(data) > TOKEN_MOST - 2 * 64 - 16: return False
    if deepest(data) > DEPTH_MOST: return False
    for m in TOKEN.finditer(data):
        t = m.group(0)
        if t.startswith(b'&') and len(t) > NAME_MOST + 1: return False
        if t.startswith(b'<') and not t.startswith((b'<!', b'<?')):
            names = [a or b for a, b in NAME.findall(t)]
            if len(names) - 1 > ATTRIBUTES_MOST or any(len(n) > NAME_MOST for n in names): return False
    return True
# What filter writes in place of what it left out, which need not match the input byte its
# offset names: a comment's or processing instruction's closing, an empty element's "/", a
# reference's ";".
WRITTEN = set(b'-?/;')

def parses(data):
    p = xml.parsers.expat.ParserCreate()
    p.UseForeignDTD(True)
    p.SetParamEntityParsing(xml.parsers.expat.XML_PARAM_ENTITY_PARSING_NEVER)
    p.DefaultHandler = lambda s: None
    try:
        p.Parse(data, True)
        return True
    except xml.parsers.expat.ExpatError:
        return False

def longest(data):
    return max((len(m.group(0)) for m in TOKEN.finditer(data) if not m.group(0).startswith(b'<![CDATA[')), default=0)

failures = 0
def check(name, data, seeds=(1, 2, 3)):
    global failures
    with tempfile.TemporaryDirectory() as d:
        for seed in seeds:
            src, out, mp = os.path.join(d, 'in'), os.path.join(d, 'out'), os.path.join(d, 'map')
            open(src, 'wb').write(data)
            r = subprocess.run([PROGRAM, str(seed), out, mp], stdin=open(src, 'rb'), capture_output=True, text=True)
            if r.returncode:
                print('FAIL %s (seed %d): exit %d %s' % (name, seed, r.returncode, r.stderr[-400:])); failures += 1; return
            got = open(out, 'rb').read()
            problems = []
            if longest(got) > TOKEN_MOST + 8: problems.append('a token of %d bytes' % longest(got))
            if deepest(got) > DEPTH_MOST: problems.append('elements %d deep' % deepest(got))
            if parses(data) and not parses(got): problems.append('no longer well-formed')
            # Control characters become spaces: compare against that.
            expect = bytes(b if b >= 0x20 or b in b'\t\n\r' else 0x20 for b in data)
            if within(data) and got != expect: problems.append('changed within the bounds')
            last = -1
            for line in open(mp):
                f, s = map(int, line.split())
                if s < last: problems.append('offsets go back at %d' % f); break
                last = s
                if got[f] not in WRITTEN and (s >= len(expect) or expect[s] != got[f]):
                    problems.append('byte %d (%r) maps to %d (%r)' % (f, bytes([got[f]]), s, expect[s:s + 1])); break
            if problems:
                print('FAIL %s (seed %d): %s' % (name, seed, '; '.join(problems))); failures += 1; return
    print('ok   %s' % name)

def doc(body, head=b''):
    return b'<?xml version="1.0" encoding="utf-8"?>\n' + head + b'<html xmlns="http://www.w3.org/1999/xhtml"><body>' + body + b'</body></html>\n'

r = random.Random(7)
def text(n):
    words = ['alpha', 'beta', 'gamma', 'déjà', '日本語', 'العربية', '&amp;', '&lt;', '&#x263A;']
    return ' '.join(r.choice(words) for _ in range(n)).encode()

check('small document', doc(b'<p class="a">' + text(50) + b'</p>'))
check('every kind of markup', doc(b'<!-- a comment --><?pi data?><p><![CDATA[ <not> & markup ]]></p><br/><img src="x.jpg" alt=""/>',
                                  b'<!DOCTYPE html [ <!ENTITY e "entity"> <!-- in the subset --> ]>\n'))
for n in (1000, 2100, 5000, 100000):
    check('attribute of %d bytes' % n, doc(b'<p title="' + (b'x' * n) + b'">' + text(20) + b'</p><p>after</p>'))
    check('attribute of %d bytes of UTF-8' % n, doc(b'<p title="' + ('é日' * (n // 5)).encode() + b'">t</p>'))
    check('attribute of %d bytes of references' % n, doc(b'<p title="' + (b'&amp;&#x263A;' * (n // 13)) + b'">t</p>'))
    check('empty element with an attribute of %d bytes' % n, doc(b'<img src="' + (b'y' * n) + b'"/><p>after</p>'))
    check('comment of %d bytes' % n, doc(b'<!--' + (b'c-' * (n // 2)) + b'--><p>after</p>'))
    check('comment of %d bytes of dashes' % n, doc(b'<!--' + (b'a-b' * (n // 3)) + b'--><p>after</p>'))
    check('processing instruction of %d bytes' % n, doc(b'<?pi ' + (b'?q' * (n // 2)) + b'?><p>after</p>'))
    check('DOCTYPE entity of %d bytes' % n, doc(b'<p>t</p>', b'<!DOCTYPE html [ <!ENTITY e "' + (b'v' * n) + b'"> ]>\n'))
    check('text of %d bytes' % n, doc(b'<p>' + text(n // 6) + b'</p>'))
    check('CDATA of %d bytes' % n, doc(b'<p><![CDATA[' + (b'<x>&]' * (n // 5)) + b']]></p>'))
for n in (10, 33, 100, 2000):
    check('%d attributes' % n, doc(b'<p ' + b' '.join(b'a%d="v%d"' % (i, i) for i in range(n)) + b'>t</p><p>after</p>'))
    check('%d attributes on an empty element' % n, doc(b'<br ' + b' '.join(b'a%d="v"' % i for i in range(n)) + b'/><p>after</p>'))
for n in (60, 70, 3000):
    check('element name of %d bytes' % n, doc(b'<' + b'n' * n + b'>t</' + b'n' * n + b'>'))
    check('attribute name of %d bytes' % n, doc(b'<p ' + b'a' * n + b'="v">t</p>'))
    check('reference of %d bytes' % n, doc(b'<p>a &' + b'r' * n + b'; b</p>'))
    check('unterminated reference of %d bytes' % n, doc(b'<p>a &' + b'r' * n + b' b</p>'))
check('control characters', doc(b'<p>a\x0cb\x01c</p>'))
# The document's html and body are two levels: n more nest the content n + 2 deep.
for n in (60, 62, 63, 100, 3000):
    check('%d nested divs' % n, doc(b'<div>' * n + text(20) + b'</div>' * n + b'<p>after</p>'))
    check('%d nested spans, text at each' % n, doc(b'<p>' + b''.join(b'<span class="s">x ' for _ in range(n)) + b'y' + b'</span>' * n + b'</p><p>after</p>'))
    check('%d nested, an empty element and a comment deepest' % n,
          doc(b'<div>' * n + b'<br/><img src="a.jpg" alt="x"/><!-- c --><?pi d?>' + text(5) + b'</div>' * n))
    check('%d nested, with long attributes' % n, doc(b''.join(b'<div title="%s">' % (b't' * 300) for _ in range(n)) + b'z' + b'</div>' * n))
check('deep, then shallow again, twice', doc((b'<div>' * 100 + b'deep' + b'</div>' * 100 + b'<p>shallow</p>') * 2))

if len(sys.argv) > 2:
    files = 0
    for root, _, names in os.walk(sys.argv[2]):
        for f in names:
            if not f.endswith('.epub'): continue
            try: z = zipfile.ZipFile(os.path.join(root, f))
            except Exception: continue
            for i in z.infolist():
                if not re.search(r'\.(x?html?|xml|opf|ncx|svg)$', i.filename, re.I): continue
                try: data = z.read(i)
                except Exception: continue
                files += 1
                if not within(data) or data[:2] in (b'\xfe\xff', b'\xff\xfe'):
                    check('%s: %s' % (f, i.filename), data, seeds=(1,))
                    continue
                # Within the bounds: must pass unchanged (checked once, quickly, here).
                with tempfile.TemporaryDirectory() as d:
                    src, out, mp = os.path.join(d, 'in'), os.path.join(d, 'out'), os.path.join(d, 'map')
                    open(src, 'wb').write(data)
                    subprocess.run([PROGRAM, '5', out, mp], stdin=open(src, 'rb'))
                    expect = bytes(b if b >= 0x20 or b in b'\t\n\r' else 0x20 for b in data)
                    if open(out, 'rb').read() != expect:
                        print('FAIL %s: %s changed within the bounds' % (f, i.filename)); failures += 1
    print('%d files of the books' % files)
print('%d failures' % failures)
sys.exit(1 if failures else 0)
