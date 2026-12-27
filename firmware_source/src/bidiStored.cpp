/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of this
 * software and associated documentation files (the "Software"), to deal in the Software
 * without restriction, including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
 * to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or
 * substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
 * PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
 * FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#include "bidi.h"

// Paragraphs resolved in arrays on the card (bidiStored.h).
#include "bidiStored.h"

#if !BOARD_PSRAM
#include "bidiResolve.h"

namespace Bidi {

struct Stored::Scratch : Resolving::Work<BookArray<uint8_t>, BookArray<uint32_t>> {
    Scratch() : Work(BookArrays::bidi) {}
};

namespace {
// What resolving reads and writes, as windows on the arrays: the classes gathered from a
// paragraph's first; the code points there, of brackets alone (0 for the others, which pair
// nothing), found by their places; and the levels written from a place on.
struct Classes {
    const BookArray<uint8_t, Stored::KEPT> &all;
    size_t from;
    uint8_t operator[](size_t i) const { return all[from + i]; }
};
struct Codes {
    const BookArray<Stored::Bracket> &brackets;
    size_t from;
    uint32_t operator[](size_t i) const
    {
        uint32_t at = (uint32_t)(from + i);
        size_t low = 0, high = brackets.size();
        while (low < high) {
            size_t middle = (low + high) / 2;
            if (brackets[middle].at < at) low = middle + 1;
            else high = middle;
        }
        if (low == brackets.size()) return 0;
        Stored::Bracket b = brackets[low];
        return b.at == at ? b.code : 0;
    }
};
struct Levels {
    BookArray<uint8_t> &all;
    size_t from;
    BookArray<uint8_t>::Ref operator[](size_t i) { return all[from + i]; }
};
}

Stored::Stored() : classes(BookArrays::bidi), brackets(BookArrays::bidi), scratch(new Scratch) {}

Stored::~Stored() { delete scratch; }

void Stored::add(uint32_t code)
{
    Class c = classOf(code);
    if (c == ON) {
        bool opening;
        if (bracketPair(code, opening)) brackets.push_back({(uint32_t)classes.size(), code});
    }
    classes.push_back((uint8_t)c);
}

void Stored::truncate(size_t n)
{
    if (n >= classes.size()) return;
    classes.resize(n);
    size_t keep = brackets.size();
    while (keep > 0 && brackets.get((uint32_t)(keep - 1)).at >= n) keep--;
    brackets.resize(keep);
}

void Stored::clear()
{
    classes.clear();
    brackets.clear();
}

int Stored::resolve(size_t from, size_t n, int paragraph, BookArray<uint8_t> &out, size_t outAt)
{
    if (out.size() < outAt + n) out.resize(outAt + n, 0);
    Classes in{classes, from};
    Codes codes{brackets, from};
    Levels levels{out, outAt};
    return Resolving::resolve(*scratch, in, &codes, n, paragraph, levels);
}

} // namespace Bidi
#endif
