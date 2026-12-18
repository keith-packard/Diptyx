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

// What host.cpp's stand-ins share with layout-check's driver.
#pragma once
#include <stddef.h>
#include <string>

// A book's result, in memory shared with the driver, so that what a book had reached is
// known even when its process crashes or is killed.
struct BookResult {
    bool loaded;           // EpubParser::load succeeded
    bool indexed;          // indexChapters returned
    int chapters;          // spine items
    int pages;             // the book's total page count
    int lowMemory;         // chapters cut short because free PSRAM ran low
    int malformed;         // chapters tinyxml2 found malformed
    long peak;             // the most bytes allocated at once while the book was read
    double seconds;        // the time load and indexChapters took
    int spreads;           // spreads drawn (--draw, --render)
    int drawing;           // the first page of the spread being drawn, or -1
    int slowestPage;       // the first page of the spread slowest to draw
    double slowestSpread;  // and the seconds it took
    int startsChecked;     // spreads drawn both from the chapter's start and from their own (--check-starts)
    int startsDiffer;      // and how many came out different
    int startsUsable;      // and how many were drawn from their starts
    int firstDiffer;       // the first page of the first that did, or -1
    double opening[4];     // --open: seconds to load the paginated book, draw its spread, and lay out the next and previous
    int injectTried;       // --inject: openings with an allocation failed on purpose
    int injectCaught;      // and how many of those failures reached the book's boundary
    unsigned injectAllocations; // the allocations of one opening, over which they were spread
    char chapter[256];     // the chapter being laid out
    char error[512];       // the last error logged
};

struct HostState {
    bool verbose = false;
    BookResult *result = nullptr;   // the book being read, or none
    std::string bookPath;           // and its path, for reports
    long allocated = 0;             // bytes allocated now
    long peak = 0;                  // and at most, since it was last reset
    long bookBase = 0;              // bytes allocated when the book was opened
    size_t psram = 64 << 20;        // the emulated PSRAM free when the book was opened
    std::string cardDir;            // where /sdcard is
    std::string dataDir;            // where /sdcard/book_data is
};
extern HostState host;

// Begin counting heap use (host.allocated and host.peak).
void hostCountHeap();
// layout-check --tlsf: the firmware's heap is ESP-IDF's own allocator (TLSF) over a region
// of the PSRAM's size, as on the device, so its free space breaks up as the device's does.
// Each book's number marks what is allocated while it is read; the walk reports the free
// space and its largest block after each, and hostTlsfDump writes the blocks still in use,
// in address order, with where each was allocated.
bool hostTlsfStart(size_t bytes);
void hostTlsfBook(int book);
void hostTlsfInfo(size_t &free, size_t &largest, long &failures);
void hostTlsfDump(const char *path);
// Return the host path for a path the firmware uses.
std::string hostPath(const char *path);
