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
#include "bidiTables.h"
#include "bidiResolve.h"

#include <algorithm>
#include <vector>

namespace Bidi {

using Resolving::isolateInitiator;

Class classOf(uint32_t c)
{
    if (c >= 0x110000) return L;
    return (Class)bidiClassBlocks[bidiClassIndex[c / BIDI_CLASS_BLOCK]][c % BIDI_CLASS_BLOCK];
}

uint32_t bracketPair(uint32_t c, bool &opening)
{
    size_t low = 0, high = sizeof bidiBrackets / sizeof bidiBrackets[0];
    while (low < high) {
        size_t middle = (low + high) / 2;
        if (bidiBrackets[middle].code < c) low = middle + 1;
        else high = middle;
    }
    if (low == sizeof bidiBrackets / sizeof bidiBrackets[0] || bidiBrackets[low].code != c) return 0;
    opening = bidiBrackets[low].opening;
    return bidiBrackets[low].pair;
}

// Brackets pair with their canonical equivalents (BD16): U+2329 and U+232A decompose to
// U+3008 and U+3009, the only paired brackets with decompositions.
uint32_t Resolving::canonicalBracket(uint32_t c)
{
    return c == 0x2329 ? 0x3008 : c == 0x232A ? 0x3009 : c;
}

bool removed(Class c)
{
    return c == LRE || c == RLE || c == LRO || c == RLO || c == PDF || c == BN;
}

namespace {
// Arrays given by their first element, as resolve's callers hold them.
template <typename T>
struct Span {
    T *p;
    T &operator[](size_t i) const { return p[i]; }
};
template <typename T>
using Vector = std::vector<T>;
}

int firstStrongLevel(const Class *classes, size_t from, size_t to, int otherwise)
{
    return Resolving::firstStrong(Span<const Class>{classes}, from, to, otherwise);
}

int resolve(const Class *classes, const uint32_t *text, size_t n, int paragraph, uint8_t *levels)
{
    Resolving::Work<Vector<uint8_t>, Vector<uint32_t>> work;
    Span<uint8_t> out{levels};
    Span<const uint32_t> codes{text};
    return Resolving::resolve(work, Span<const Class>{classes}, text ? &codes : nullptr, n, paragraph, out);
}

void lineLevels(const Class *classes, size_t from, size_t to, int paragraph, uint8_t *levels)
{
    // Whitespace, isolate formatting characters, and characters X9 removed among them.
    auto trailing = [&](size_t i) {
        Class c = classes[i];
        return c == WS || isolateInitiator(c) || c == PDI || removed(c);
    };
    for (size_t i = from; i < to; i++)
        if (classes[i] == S || classes[i] == B) {
            levels[i] = paragraph;
            for (size_t j = i; j-- > from && trailing(j);) levels[j] = paragraph;
        }
    for (size_t j = to; j-- > from && trailing(j);) levels[j] = paragraph;
}

void visualOrder(const uint8_t *levels, size_t from, size_t to, std::vector<uint32_t> &order)
{
    order.clear();
    if (from >= to) return;
    uint8_t highest = 0, lowest = 255;
    for (size_t i = from; i < to; i++) {
        order.push_back((uint32_t)i);
        highest = std::max(highest, levels[i]);
        lowest = std::min(lowest, levels[i]);
    }
    int lowestOdd = lowest | 1;
    // From the highest level to the lowest odd one, each run at that level or higher reverses.
    for (int level = highest; level >= lowestOdd; level--)
        for (size_t k = 0; k < order.size();) {
            if (levels[order[k]] < level) {
                k++;
                continue;
            }
            size_t end = k;
            while (end < order.size() && levels[order[end]] >= level) end++;
            std::reverse(order.begin() + k, order.begin() + end);
            k = end;
        }
}

} // namespace Bidi
