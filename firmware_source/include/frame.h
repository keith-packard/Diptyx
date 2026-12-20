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

#include "board.h"
#include "displayList.h"
#include <stddef.h>

// A page's frame: two bit planes of a page's pixels (board.h), the low plane first. A pixel's two
// bits are its level of ink: white 00, light gray 10 (high, low), dark gray 01, black 11, as
// the panels' gray update takes them (the high plane sent as its old data, the low as new).
// Drawing in black and white sets both planes alike, so the low plane alone is the page in
// black and white, which is what the panels' black-and-white updates send.
// On a board of one plane (BOARD_ONE_PLANE), the frame is the plane of any ink alone, and
// the grays are drawn again from the display list for each plane the panel takes.
#define PLANE_BYTES (PAGE_PIXELS / 8)
#define FRAME_BYTES ((BOARD_ONE_PLANE ? 1 : 2) * PLANE_BYTES)

// The frame every screen is drawn in on a board of one page (reader.cpp).
unsigned char *boardFrame();

// The frame lent as scratch while nothing is drawn, on a board of one page without PSRAM:
// its 104 KB holds the inflate windows, tables, and read buffers of a book's zip while the
// book loads (EpubParser::load), which the heap, smaller than a window and a frame
// together, could not give without breaking itself apart. The panel's controller keeps
// what it shows, so the frame need hold nothing between updates, but whatever is drawn next
// starts afresh: the loan leaves the frame white. Loans do not nest; one taken while another
// is held, or on another board, lends nothing.
class FrameLoan {
public:
    FrameLoan();
    ~FrameLoan();
    FrameLoan(const FrameLoan &) = delete;
    FrameLoan &operator=(const FrameLoan &) = delete;
    // Size bytes of the loan, or null when there is none or no room; given back with give.
    static void *take(size_t size);
    // True when pointer was the loan's, given back here; false when it is the heap's.
    static bool give(void *pointer);
    static bool holds(const void *pointer);
private:
    bool lent = false;
};
