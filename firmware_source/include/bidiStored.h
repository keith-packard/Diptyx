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

// Paragraphs resolved by the bidirectional algorithm in arrays on the card, without PSRAM:
// what is gathered of them (each character's class, and the code points of the brackets
// among them), the levels resolved, and what resolving works in are BookArrays in the bidi
// arena (bookArray.h), so a paragraph of any length is resolved whole, exactly, in the memory
// of their blocks. Each array is read and written by value through the stash, so this is
// slower than resolving in memory, and is for the paragraphs that need it.
#pragma once
#include "bidi.h"
#include "bookArray.h"

#if !BOARD_PSRAM
namespace Bidi {

struct Stored {
    Stored();
    ~Stored();
    Stored(const Stored &) = delete;
    Stored &operator=(const Stored &) = delete;

    // A bracket's code point, at its place among what is gathered; the other characters'
    // code points are not kept, as only brackets' are read (rule N0).
    struct Bracket {
        uint32_t at, code;
    };
    // A layout's paragraphs, of which most are shorter than this, kept in memory to there.
    static constexpr uint32_t KEPT = 1024;
    BookArray<uint8_t, KEPT> classes;
    BookArray<Bracket> brackets;
    size_t size() const { return classes.size(); }
    // A character gathered; a class gathered alone (with no code point, pairing nothing).
    void add(uint32_t code);
    void addClass(Class c) { classes.push_back((uint8_t)c); }
    // What was gathered from n on forgotten; everything forgotten.
    void truncate(size_t n);
    void clear();

    // Resolve the n characters gathered from from as one paragraph (Bidi::resolve), each
    // one's level written to out from outAt on; returns the paragraph's level.
    int resolve(size_t from, size_t n, int paragraph, BookArray<uint8_t> &out, size_t outAt);

private:
    struct Scratch;
    Scratch *scratch;
};

} // namespace Bidi
#endif
