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

// Where a press's time goes, from its latching to "ready": the main task's own computing,
// its card operations, its waits for the panels, and its idle waits for input; and the
// panels' updates in that time, the first of which is when the reader sees the change begin.
// One "account" line a press, with -D DIPTYX_PROFILE; the simulator prints the same line
// from its model of the device's time, so the two can be compared.
#pragma once
#include <stdint.h>
#include <string.h>
#include <strings.h>

namespace Response {

// What the card did, by the layer below the file calls: commands, sectors, and time.
struct Card {
    uint32_t reads = 0, readSectors = 0, writes = 0, writeSectors = 0;
    int64_t readUs = 0, writeUs = 0;
};
// The card's totals so far (the device's sector layer, or the simulator's model of it).
extern Card (*cardTotals)();
// The card's file calls by the kind of file (book, font, record, index, other), and the
// most descriptors open at once since the last asking, which resetPeak starts again.
static const int KINDS = 5;
enum Kind { BOOK, FONT, RECORD, INDEX, OTHER };
// A file's kind, by its name.
static inline int kindOf(const char *path)
{
    size_t n = strlen(path);
    auto ends = [&](const char *s) {
        size_t k = strlen(s);
        return n >= k && strcasecmp(path + n - k, s) == 0;
    };
    if (ends(".epub") || ends(".cbz") || ends(".txt")) return BOOK;
    if (ends(".ttf") || ends(".otf") || ends(".otb") || ends(".pfb") || ends(".pfa") || strstr(path, "/book_data/fonts/"))
        return FONT;
    if (ends(".book") || ends(".json")) return RECORD;
    if (ends(".idx") || ends(".log") || ends(".chars")) return INDEX;
    return OTHER;
}
struct Kinds {
    uint32_t calls[KINDS] = {};
    uint64_t bytes[KINDS] = {}, us[KINDS] = {};
    int peakOpen = 0;
};
extern Kinds (*cardKinds)(bool resetPeak);

#ifdef DIPTYX_PROFILE
void latched(unsigned number, int64_t queuedAt);
void panelWait(int64_t from);          // the main task waited for the panels since from
void idle(int64_t from);               // the main loop waited for input since from
// An update the display task did: from start to end, its SPI and busy-wait time, and whether
// it refreshed a panel (a job that only powers the panels up shows nothing).
void update(int64_t start, int64_t end, int64_t spiUs, int64_t busyUs, bool refreshed);
void ready(unsigned number);
#else
static inline void latched(unsigned, int64_t) {}
static inline void panelWait(int64_t) {}
static inline void idle(int64_t) {}
static inline void update(int64_t, int64_t, int64_t, int64_t, bool) {}
static inline void ready(unsigned) {}
#endif

}
