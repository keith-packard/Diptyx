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
// The simulator's program, shared by its parts.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace Sim {
extern bool verbose;
// Start the program again, with its arguments (esp_restart).
[[noreturn]] void restart();
// The panels as shown: each page 480 by 648, a byte of gray per pixel (0 black, 255 white),
// and a count that grows with each update.
const std::vector<uint8_t> &page(bool left);
uint32_t updates();
// Called by the panel (host/epd.cpp) when a page is shown.
void showPage(bool left, const unsigned char *frame);
// Write both pages, side by side, as a PNG.
bool savePng(const std::string &path);
}
