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

// The logo's pictures (art.h).
#include "art.h"

#define EMBEDDED_ART(name, symbol) \
    extern const uint8_t name##_start[] asm("_binary_" symbol "_art_start"); \
    extern const uint8_t name##_end[] asm("_binary_" symbol "_art_end");
EMBEDDED_ART(logoName, "logo_name")
EMBEDDED_ART(logoBook, "logo_book")
EMBEDDED_ART(logoDormouse, "logo_dormouse")
EMBEDDED_ART(logoWord, "logo_word")
EMBEDDED_ART(logoLineSmall, "logo_line_small")
EMBEDDED_ART(logoLine, "logo_line")

namespace Art {
namespace {
struct Embedded {
    const uint8_t *start, *end;
};
const Embedded pictures[PICTURES] = {
    {logoName_start, logoName_end},
    {logoBook_start, logoBook_end},
    {logoDormouse_start, logoDormouse_end},
    {logoWord_start, logoWord_end},
    {logoLineSmall_start, logoLineSmall_end},
    {logoLine_start, logoLine_end},
};
}

const uint8_t *data(Picture picture, const uint8_t **end)
{
    *end = pictures[picture].end;
    return pictures[picture].start;
}

int width(Picture picture) { return pictures[picture].start[0] | pictures[picture].start[1] << 8; }
int height(Picture picture) { return pictures[picture].start[2] | pictures[picture].start[3] << 8; }

}
