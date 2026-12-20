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

#include <stdint.h>

// The logo's pictures, drawn at build time by art/logos.5c (make_art.py) from art/logo.5c in
// its four grays, and embedded: each a width and a height, two bytes each, least significant
// first, then runs of pixels, rows from the top, a byte a run, its ink in the top two bits
// (0 white, left as the page has it, to 3 black) and its length less one in the rest.
// Renderer::drawPicture draws one; on a board of one plane, the display list draws it again
// for each of its grays.
namespace Art {

enum Picture : uint8_t {
    LOGO_NAME,     // the dormouse asleep on its name: starting, and the firmware's version
    LOGO_BOOK,     // asleep on its book: powered off
    LOGO_DORMOUSE, // the dormouse alone, filling a page: standby
    LOGO_WORD,     // the name alone: standby's other page
    LOGO_LINE_SMALL, // the name, the dormouse after it, 212 pixels wide: the main menu's title
    LOGO_LINE,     // the same, 318 pixels wide, for larger menu text
    PICTURES
};

// Its embedded data: the header, then the runs, to end.
const uint8_t *data(Picture picture, const uint8_t **end);
int width(Picture picture);
int height(Picture picture);

}
