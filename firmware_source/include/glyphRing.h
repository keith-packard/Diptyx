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

#pragma once
#include <stddef.h>
#include <stdint.h>
#include "outlineFont.h"

// The rendered glyphs of a board without PSRAM, every font's, in memory set aside once and
// never more: BOARD_GLYPH_RING bytes filled round and round, each glyph (its metrics, then
// its bitmap) set down after the last, the oldest overwritten as the newest need their room.
// Nothing is allocated for a glyph, so drawing one cannot run short, and the memory cannot
// break up; a glyph overwritten is rendered again when next drawn. (With PSRAM, each font
// keeps a map of its glyphs, the least recently used of them all giving way within a
// budget: outlineFont.cpp.)
//
// A glyph is found by its font's serial number (OutlineFont takes a new one whenever its
// glyphs change: another size, the face closed) and its key, through a table of places
// which a later glyph of the same place in it replaces. A glyph is given as an
// OutlineFont::Glyph in one of a few records here, good until that many more have been
// given, its bits in the ring, good until overwritten: no sooner than the next glyph is
// added, and callers use each glyph before asking for the next.
namespace GlyphRing {

#if BOARD_PSRAM
// None with PSRAM: nothing is found, and nothing kept.
inline OutlineFont::Glyph *find(uint32_t, int) { return nullptr; }
inline OutlineFont::Glyph *add(uint32_t, int, const OutlineFont::Glyph &, size_t) { return nullptr; }
inline void dropLast() {}
inline void banded(const OutlineFont::Glyph &, unsigned) {}
inline void clear() {}
const size_t WHOLE_MOST = 0;
inline void held(size_t &glyphs, size_t &bytes) { glyphs = bytes = 0; }
}   // namespace GlyphRing
#else

// The most bytes of bitmap a glyph is kept whole with, so that the newest glyphs are never
// overwritten by the next: a larger one is kept a band of its rows at a time (the glyph's
// bandRows, as it is added), the bitmap's memory that band's.
const size_t WHOLE_MOST = BOARD_GLYPH_RING / 4;

// The glyph kept under serial and key, or null.
OutlineFont::Glyph *find(uint32_t serial, int key);

// The rows a banded glyph's bitmap now holds begin at top.
void banded(const OutlineFont::Glyph &glyph, unsigned top);

// Room for a glyph of bytes of bitmap, zeroed, its metrics as given (bits aside), kept
// under serial and key: the glyph, its bits to be drawn into; or null if it is larger than
// the ring.
OutlineFont::Glyph *add(uint32_t serial, int key, const OutlineFont::Glyph &metrics, size_t bytes);

// The glyph added last taken out again (it could not be drawn).
void dropLast();

// Every glyph forgotten.
void clear();

// How many glyphs are kept, and the bytes they take, for the caches' statistics.
void held(size_t &glyphs, size_t &bytes);

}   // namespace GlyphRing
#endif
