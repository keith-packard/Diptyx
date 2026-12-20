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

// A page's frame: two bit planes of a page's pixels (board.h), the low plane first. A pixel's two
// bits are its level of ink: white 00, light gray 10 (high, low), dark gray 01, black 11, as
// the panels' gray update takes them (the high plane sent as its old data, the low as new).
// Drawing in black and white sets both planes alike, so the low plane alone is the page in
// black and white, which is what the panels' black-and-white updates send.
#define PLANE_BYTES (PAGE_PIXELS / 8)
#define FRAME_BYTES (2 * PLANE_BYTES)

// The frame every screen is drawn in on a board of one page (reader.cpp).
unsigned char *boardFrame();
