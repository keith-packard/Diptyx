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
#include <vector>

// The Unicode Bidirectional Algorithm (UAX #9), written from the standard, through rule L2:
// the embedding levels of a paragraph's characters, then each line's visual order. Rules L3
// and L4 are the caller's: shaping keeps combining marks with their letters, and mirrors
// characters at odd levels. Its tables come from the Unicode Character Database by
// tools/bidi-tables.py, and tools/layout-check's bidi-check runs Unicode's BidiTest.txt and
// BidiCharacterTest.txt against it.
namespace Bidi {

// Bidi_Class, in the order of tools/bidi-tables.py's CLASSES.
enum Class : uint8_t {
    L, R, AL, EN, ES, ET, AN, CS, NSM, BN, B, S, WS, ON,
    LRE, LRO, RLE, RLO, PDF, LRI, RLI, FSI, PDI,
};

// A code point's Bidi_Class.
Class classOf(uint32_t c);
// A paired bracket's other bracket (Bidi_Paired_Bracket), and whether it opens; 0 for a code
// point that is not one.
uint32_t bracketPair(uint32_t c, bool &opening);
// Whether rule X9 removes a character of this class (embeddings, overrides, PDF, and BN):
// it takes no part in resolving levels, and is given the level of the character before it.
bool removed(Class c);

// The level of the first strong character in [from, to), skipping isolates (rules P2 and
// P3): 1 for R or AL, 0 for L, otherwise when there is none.
int firstStrongLevel(const Class *classes, size_t from, size_t to, int otherwise);

// Resolve the embedding levels of one paragraph of n characters (rules P2 to I2): classes
// are their Bidi_Class values; text their code points, for pairing brackets (rule N0), or
// null to pair none. paragraph is the paragraph's level, 0 or 1, or -1 to find it by rules P2
// and P3. Each character's level is written to levels; characters X9 removes take the level
// of the one before them, or the paragraph's. Returns the paragraph's level.
int resolve(const Class *classes, const uint32_t *text, size_t n, int paragraph, uint8_t *levels);

// Rule L1 on the line [from, to) of a resolved paragraph: segment and paragraph separators,
// the whitespace and isolate formatting characters before them, and those ending the line
// return to the paragraph's level.
void lineLevels(const Class *classes, size_t from, size_t to, int paragraph, uint8_t *levels);

// Rule L2: the line [from, to)'s characters (their indexes) in visual order, left to right.
void visualOrder(const uint8_t *levels, size_t from, size_t to, std::vector<uint32_t> &order);

// Whether a character's class asks for the algorithm: right-to-left letters, Arabic
// numbers, and the explicit formatting characters. Text with none is left to right.
inline bool needsResolving(Class c)
{
    return c == R || c == AL || c == AN || (c >= LRE && c <= PDI);
}

} // namespace Bidi
