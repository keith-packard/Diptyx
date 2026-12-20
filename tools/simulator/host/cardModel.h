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
// The card's calls as the device's card layer takes them, and their modeled cost
// (host/cardModel.cpp).
#pragma once
#include <cstdio>
#include <string>
#include "response.h"

namespace CardModel {

// What each call reaching the device's card layer costs it, in microseconds (--card-costs).
// Fitted (2026-12-19) to 93 per-press accounts on the device at the 128-byte block size, by
// least squares kept non-negative: their card time within 3 ms a press on average. Opens,
// seeks, and stats come with reads, which carry their cost.
struct Costs {
    double open = 0, close = 0, read = 900, readByte = 0.352, write = 10400, writeByte = 0;
    double seek = 0, stat = 0, folder = 340000, folderEntry = 0, other = 1400;
};
extern Costs costs;
// The block size the card layer reports, which picolibc sizes each file's buffer by.
extern int blockSize;
void configure(const char *spec);

// A card file opened as the firmware's fopen opens it (host is its path on the computer).
FILE *open(const std::string &host, const char *cardPath, const char *mode);
// Other calls on the card: a name looked up (stat, access), a folder listed (with its
// entries), anything else.
void lookup();
void folder(size_t entries);
void other();
Response::Kinds totals(bool resetPeak);
// A scenario's name, in the trace ($DUODECIMO_CARD_TRACE).
void mark(const std::string &name);

}
