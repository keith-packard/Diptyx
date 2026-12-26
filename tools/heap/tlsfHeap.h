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

// ESP-IDF's heap allocator (TLSF) for the computer's builds of the firmware (layout-check and
// the simulator, --tlsf): a region the size of the device's PSRAM, from which every
// allocation is made as the device makes it, so its free space breaks up as the device's
// does. Each block in use records the mark (a book's number) it was allocated under and its
// call stack, so a dump shows what is left where.

#pragma once
#include <stddef.h>

bool tlsfHeapStart(size_t bytes);
// A heap of several regions, each a TLSF heap of its own holding about its size free, tried
// in the order given, as ESP-IDF tries a board's heaps by the priorities of their
// capabilities: on the X3, DRAM, then the retention RAM, then RTC memory.
bool tlsfHeapStartRegions(const size_t *sizes, int count);
bool tlsfHeapActive();
// A block from the heap, or null: not started, full (counted as a failure, and *refused set),
// or asked for while the heap records a block.
void *tlsfHeapTake(size_t size, size_t align, bool *refused = nullptr);
// Strict: an allocation the heap refuses fails, as on the device, rather than coming from the
// C library's heap. Set once the program's own start is over, so the host's libraries are
// served as before.
void tlsfHeapStrict(bool on);
bool tlsfHeapIsStrict();
bool tlsfHeapOwns(const void *p);
size_t tlsfHeapUsable(void *p);
void tlsfHeapRelease(void *p);
// Mark the blocks allocated from now on (heap dumps show each block's mark), and start
// counting tlsfHeapStats afresh.
void tlsfHeapMark(int mark);
struct TlsfHeapStats {
    long taken = 0, released = 0;   // allocations and frees
    size_t bytesTaken = 0;          // bytes allocated
    size_t peakInUse = 0;           // the most in use at once
    size_t lowLargest = ~size_t(0); // the smallest largest free block seen (sampled)
    // The largest block asked for, granted or not, and where: on a board without PSRAM (the
    // X3), what a heap broken into small pieces cannot give.
    size_t largestAsked = 0;
    int largestDepth = 0;
    void *largestFrames[16];
};
TlsfHeapStats tlsfHeapStats();
void tlsfHeapInfo(size_t &free, size_t &largest, long &failures);
// Each block, used or free, in address order: offset, size, used or free, and for one in use
// its mark and call stack as module+offset, for addr2line.
void tlsfHeapDump(const char *path);
// Write each allocation from now on to path, a line each: its size, then its call stack as a
// dump gives it; null or empty stops.
void tlsfHeapTrace(const char *path);
// While tracing, an allocation made elsewhere (a pool's block within its pages, which the heap
// sees only as the page), written as the heap's own are, from the stack its caller took.
void tlsfHeapTraceNote(size_t size, void *const *frames, int depth);
// The cap: from now on, a request of more than bytes (0 for none) is reported on standard
// error with its call stack, once per stack (and again when larger), and with refuse it is
// refused, as one the heap could not meet. tlsfHeapCapRefuses is the check, for the pools'
// blocks too; tlsfHeapOverCap counts the requests over it since the cap was set.
void tlsfHeapCap(size_t bytes, bool refuse);
bool tlsfHeapCapRefuses(size_t size);
long tlsfHeapOverCap();
// Allocations by call stack, from the first call on: each stack's largest, count, and bytes,
// written to path (a line each, then the stack as a dump gives it) and counted afresh.
void tlsfHeapSites(const char *path);
// Dump the heap to path at each new peak of use (4 KB past the last dumped), so the file left
// shows what was held at the highest; null stops it.
void tlsfHeapPeakDump(const char *path);
// Which of the heap's 4 KB pages the program reads and writes: from tlsfHeapAccessStart, each
// page is protected, and the first read or write of it noted (the allocator's own walks are
// not counted); tlsfHeapAccessDump writes a line per page touched (its offset, then the ticks
// it was only read in and those it was written in) and stops, leaving every page open, so the
// heap can be dumped before the next start.
void tlsfHeapAccessStart();
// The end of an operation: the pages it touched are counted, and closed again for the next.
void tlsfHeapAccessTick();
void tlsfHeapAccessDump(const char *path);
// A system call's buffer in the heap, faulted in first, as the kernel cannot fault for it.
void tlsfHeapTouch(const void *p, size_t n, bool write);
