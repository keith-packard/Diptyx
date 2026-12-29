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

// Inflating deflate streams (RFC 1951), raw or in zlib's wrapping (RFC 1950), for every reader
// of compressed data in the firmware: the book's zip (miniz) and PNG pictures (PNGdec). The
// window that back-references copy from is kept in pieces (INFLATER_PIECE bytes each), made
// as output first reaches them, so no allocation is larger than a piece: a single 32 KB
// window, as zlib and miniz keep one, is often not to be had on a board without PSRAM, and a
// short stream makes only the pieces its output fills. Input and output are given in pieces
// of any size, as zlib's are, and inflating stops and resumes anywhere.

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// A 32 KB window in pieces of a little less than 4 KB, so two of them, each with its heap's
// few bytes, fill one page of the pools' (allocation.h): at 4 KB each piece took a page of
// its own, and the window eight pages rather than five. A piece is a multiple of 128 bytes:
// a pool's TLSF heap (16 second-level classes, as its segments are under 256 KB) looks for
// a block of 2 to 4 KB as one rounded up to that, so a piece of 4,064 bytes was looked for as
// 4,096, which the 4,084 left beside another piece in its page could not give. The last
// piece is only as long as the window needs.
enum { INFLATER_WINDOW = 32768, INFLATER_PIECE = 3968, INFLATER_PIECES = (INFLATER_WINDOW + INFLATER_PIECE - 1) / INFLATER_PIECE };

typedef enum {
    INFLATER_MORE = 0,        // all input taken or all output given; call again with more
    INFLATER_END = 1,         // the stream is complete
    INFLATER_ERROR = -1,      // the stream is malformed
    INFLATER_NO_MEMORY = -2,  // a piece of the window could not be made
} InflaterStatus;

typedef struct Inflater Inflater;

// Allocation, for the inflater and its window's pieces: null for malloc and free.
typedef void *(*InflaterAllocate)(void *opaque, size_t size);
typedef void (*InflaterRelease)(void *opaque, void *pointer);

// A new inflater, for a zlib stream when zlib is set, else raw deflate; null without memory.
Inflater *inflaterNew(int zlib, InflaterAllocate allocate, InflaterRelease release, void *opaque);
void inflaterFree(Inflater *inflater);
// Start a new stream, keeping the window's pieces.
void inflaterReset(Inflater *inflater, int zlib);
// Inflate from *in (*inLength bytes) into *out (*outLength bytes), advancing both and
// reducing both lengths by what was taken and given.
InflaterStatus inflaterRun(Inflater *inflater, const uint8_t **in, size_t *inLength, uint8_t **out, size_t *outLength);
// Inflate the stream just begun into one buffer, from base, given as *out across the calls:
// back-references copy from the output itself, so no window is made. For a file read whole
// into memory, whose output is all kept anyway.
void inflaterFlat(Inflater *inflater, uint8_t *base);
// The bytes given since the stream began.
uint64_t inflaterTotalOut(const Inflater *inflater);

#ifdef __cplusplus
}
#endif
