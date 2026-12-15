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

"""Copy a firmware source file for the host build, dropping or keeping function definitions.

    extract.py SRC DST --drop NAME...    copy SRC, leaving out each function named
    extract.py SRC DST --keep NAME...    write only the functions named, after SRC's own
                                         #include lines given with --include

A NAME is a qualified function name such as Renderer::init; every overload of it is
matched. A name that matches nothing is an error, so a renamed function is noticed.
"""
import argparse
import re
import sys


def skip_literal(text, i):
    """Return the index past the string, character literal, or comment starting at i, or i."""
    if text.startswith("//", i):
        end = text.find("\n", i)
        return len(text) if end < 0 else end
    if text.startswith("/*", i):
        return text.index("*/", i) + 2
    if text[i] in "\"'":
        quote, i = text[i], i + 1
        while text[i] != quote:
            i += 2 if text[i] == "\\" else 1
        return i + 1
    return i


def definitions(text, name):
    """Yield (start, end) for each definition of the function name in text."""
    pattern = re.compile(r"^(?:[A-Za-z_][^\n;{}]*?)?(?<![\w:])%s\s*\(" % re.escape(name), re.M)
    for m in pattern.finditer(text):
        # The definition's body is the first brace after the signature; a semicolon first
        # means a declaration or a call.
        i = m.end()
        depth = 1
        while depth:
            j = skip_literal(text, i)
            if j != i:
                i = j
                continue
            depth += {"(": 1, ")": -1}.get(text[i], 0)
            i += 1
        while text[i] not in "{;":
            j = skip_literal(text, i)
            i = j if j != i else i + 1
        if text[i] == ";":
            continue
        depth = 0
        while True:
            j = skip_literal(text, i)
            if j != i:
                i = j
                continue
            depth += {"{": 1, "}": -1}.get(text[i], 0)
            i += 1
            if depth == 0:
                break
        yield m.start(), i


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("src")
    ap.add_argument("dst")
    ap.add_argument("--drop", nargs="+", default=[])
    ap.add_argument("--keep", nargs="+", default=[])
    ap.add_argument("--include", nargs="+", default=[], help="with --keep, the headers the copy includes")
    args = ap.parse_args()
    text = open(args.src).read()
    spans = {}
    for name in args.drop + args.keep:
        found = list(definitions(text, name))
        if not found:
            sys.exit("%s: no definition of %s" % (args.src, name))
        spans[name] = found
    header = "// Extracted from %s for the host build by extract.py.\n" % args.src
    if args.keep:
        out = [header] + ['#include "%s"\n' % h for h in args.include]
        for start, end in sorted(s for name in args.keep for s in spans[name]):
            out.append("\n#line %d \"%s\"\n" % (text.count("\n", 0, start) + 1, args.src))
            out.append(text[start:end] + "\n")
        open(args.dst, "w").write("".join(out))
        return
    out, last = [header, '#line 1 "%s"\n' % args.src], 0
    for start, end in sorted(s for name in args.drop for s in spans[name]):
        out.append(text[last:start])
        # Blank lines keep the line numbers the same as the source's, for backtraces.
        out.append("// %s removed for the host build\n" % text[start:text.index("(", start)].split()[-1])
        out.append("\n" * (text.count("\n", start, end) - 1))
        last = end
    out.append(text[last:])
    open(args.dst, "w").write("".join(out))


main()
