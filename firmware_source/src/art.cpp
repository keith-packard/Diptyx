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

// The pictures (art.h).
#include "art.h"

#define EMBEDDED_ART(name, symbol) \
    extern const uint8_t name##_start[] asm("_binary_" symbol "_art_start"); \
    extern const uint8_t name##_end[] asm("_binary_" symbol "_art_end");
EMBEDDED_ART(logoName, "logo_name")
EMBEDDED_ART(logoLineSmall, "logo_line_small")
EMBEDDED_ART(logoLine, "logo_line")
#define EMBEDDED_SPREAD(name, symbol) \
    EMBEDDED_ART(name##Left, "vignette_" symbol "_left") \
    EMBEDDED_ART(name##Right, "vignette_" symbol "_right") \
    EMBEDDED_ART(name##X3, "vignette_" symbol "_x3")
EMBEDDED_SPREAD(transfer, "transfer")
EMBEDDED_SPREAD(opening, "opening")
EMBEDDED_SPREAD(indexing, "indexing")
EMBEDDED_SPREAD(standby, "standby")
EMBEDDED_SPREAD(off, "off")
EMBEDDED_SPREAD(error, "error")
EMBEDDED_ART(menuInset, "vignette_menu")
EMBEDDED_ART(libraryInset, "vignette_library")
EMBEDDED_ART(settingsInset, "vignette_settings")
EMBEDDED_ART(noticeInset, "vignette_notice")

namespace Art {
namespace {
struct Embedded {
    const uint8_t *start, *end;
};
#define SPREAD(name) {name##Left_start, name##Left_end}, {name##Right_start, name##Right_end}, {name##X3_start, name##X3_end}
const Embedded pictures[PICTURES] = {
    {logoName_start, logoName_end},
    {logoLineSmall_start, logoLineSmall_end},
    {logoLine_start, logoLine_end},
    SPREAD(transfer),
    SPREAD(opening),
    SPREAD(indexing),
    SPREAD(standby),
    SPREAD(off),
    SPREAD(error),
    {menuInset_start, menuInset_end},
    {libraryInset_start, libraryInset_end},
    {settingsInset_start, settingsInset_end},
    {noticeInset_start, noticeInset_end},
};
#undef SPREAD
}

const uint8_t *data(Picture picture, const uint8_t **end)
{
    *end = pictures[picture].end;
    return pictures[picture].start;
}

int width(Picture picture) { return pictures[picture].start[0] | pictures[picture].start[1] << 8; }
int height(Picture picture) { return pictures[picture].start[2] | pictures[picture].start[3] << 8; }

}
