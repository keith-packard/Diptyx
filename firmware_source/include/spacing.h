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
#include <math.h>
#include <stdlib.h>

// The spacing settings (line and paragraph spacing, paragraph indent, and the margins) are
// fixed point with 8 fraction bits, each in its own unit: lines, ems, or points. Settings
// files store them as decimal numbers of those units, marked with SPACING_UNITS; files
// without the mark hold older units, which are ignored.
static constexpr int SPACING_ONE = 1 << 8;
static constexpr int SPACING_UNITS = 2;

// This returns a spacing setting times an amount of its unit (a line height, an em),
// rounded down.
static inline int spacingOf(int spacing, int amount) { return spacing * amount / SPACING_ONE; }
// The same, rounded to the nearest, for factors such as line heights, where 1.2 (307/256)
// times 15 pixels should be 18 rather than 17.
static inline int spacingRounded(int spacing, int amount) { return (spacing * amount + SPACING_ONE / 2) / SPACING_ONE; }
static inline double spacingToJSON(int spacing) { return (double)spacing / SPACING_ONE; }
static inline int spacingFromJSON(double value) { return (int)lround(value * SPACING_ONE); }

// The line heights Book settings offers, as factors on the book's line heights (CSS
// line-height, or the font's own where the book sets none); 1 is "As book".
static constexpr int LINE_HEIGHTS[] = {9 * SPACING_ONE / 10, SPACING_ONE, 11 * SPACING_ONE / 10, 5 * SPACING_ONE / 4,
                                       3 * SPACING_ONE / 2, 7 * SPACING_ONE / 4, 2 * SPACING_ONE};

// The offered line height nearest a factor.
static inline int nearestLineHeight(int factor)
{
    int best = LINE_HEIGHTS[0];
    for (int height : LINE_HEIGHTS)
        if (abs(height - factor) < abs(best - factor)) best = height;
    return best;
}
