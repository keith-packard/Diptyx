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

// Inflating deflate streams with the window in pieces (inflater.h). Codes are decoded through
// a table of their first FAST_BITS bits, and longer ones by counting through the canonical
// code, one bit at a time, as RFC 1951 defines it. Each step is decoded from a copy of the bit
// buffer and kept only once all of it was there, so running out of input anywhere leaves the
// state as it was before the step, to take it again with more.

#include "inflater.h"

#include <stdlib.h>
#include <string.h>

#define WINDOW INFLATER_WINDOW
#define FAST_BITS 9
#define MAX_BITS 15

typedef struct {
    uint16_t count[MAX_BITS + 1];   // the codes of each length
    uint16_t symbol[288];           // the symbols, by length, then by value: the canonical order
    uint16_t fast[1 << FAST_BITS];  // by the next FAST_BITS bits: symbol << 4 | length, or 0
} Huffman;

typedef enum {
    ZLIB_HEADER, BLOCK_HEADER, STORED_LENGTHS, STORED, TABLE_SIZES, CODE_LENGTH_LENGTHS,
    CODE_LENGTHS, CODES, COPY, ZLIB_TRAILER, DONE, FAILED
} State;

struct Inflater {
    InflaterAllocate allocate;
    InflaterRelease release;
    void *opaque;
    uint8_t *pieces[INFLATER_PIECES];
    uint8_t *flat;              // the output, whole, as the window (inflaterFlat), or null
    uint64_t total;             // the bytes given; its low bits are the window's position
    uint64_t bits;              // input not yet decoded, from its first bit up
    unsigned bitCount;
    State state;
    int zlib, final, tablesFixed;
    uint32_t adler;
    unsigned stored;            // a stored block's bytes left
    unsigned copyLength, copyDistance;
    unsigned literalCount, distanceCount, lengthCount, filled;
    uint8_t codeLengthLengths[19];
    uint8_t codeLengths[286 + 30];
    Huffman literals, distances;   // distances holds the code lengths' code while they are read
};

static const uint16_t lengthBase[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t lengthExtra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t distanceBase[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
    1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t distanceExtra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
static const uint8_t lengthOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

static void *defaultAllocate(void *opaque, size_t size)
{
    (void)opaque;
    return malloc(size);
}

static void defaultRelease(void *opaque, void *pointer)
{
    (void)opaque;
    free(pointer);
}

// The canonical code for these lengths, n of them (RFC 1951 section 3.2.2); an incomplete code
// is taken, as a stream may use one (a single distance code), its unused codes found invalid
// only if they appear. False for an over-subscribed code.
static int build(Huffman *h, const uint8_t *length, unsigned n)
{
    uint16_t offset[MAX_BITS + 2];
    memset(h->count, 0, sizeof h->count);
    for (unsigned i = 0; i < n; i++) h->count[length[i]]++;
    int left = 1;
    for (unsigned len = 1; len <= MAX_BITS; len++) {
        left = (left << 1) - h->count[len];
        if (left < 0) return 0;
    }
    offset[1] = 0;
    for (unsigned len = 1; len <= MAX_BITS; len++) offset[len + 1] = offset[len] + h->count[len];
    for (unsigned i = 0; i < n; i++)
        if (length[i]) h->symbol[offset[length[i]]++] = (uint16_t)i;
    // Each code of FAST_BITS or fewer fills every entry its bits begin, its bits reversed as
    // the stream holds them, first bit lowest.
    memset(h->fast, 0, sizeof h->fast);
    unsigned code = 0, k = 0;
    for (unsigned len = 1; len <= FAST_BITS; len++, code <<= 1)
        for (unsigned j = 0; j < h->count[len]; j++, k++, code++) {
            unsigned reversed = 0;
            for (unsigned b = 0; b < len; b++) reversed |= ((code >> b) & 1) << (len - 1 - b);
            for (unsigned at = reversed; at < (1u << FAST_BITS); at += 1u << len)
                h->fast[at] = (uint16_t)(h->symbol[k] << 4 | len);
        }
    return 1;
}

// The next symbol from bits, count of them there, its code's length in *used: -1 when more
// bits are needed, -2 for a code the table does not have.
static int decode(const Huffman *h, uint64_t bits, unsigned count, unsigned *used)
{
    uint16_t entry = h->fast[bits & ((1u << FAST_BITS) - 1)];
    unsigned len = entry & 15;
    if (len) {
        if (len > count) return -1;
        *used = len;
        return entry >> 4;
    }
    int code = 0, first = 0, index = 0;
    for (len = 1; len <= MAX_BITS; len++) {
        if (len > count) return -1;
        code |= (int)((bits >> (len - 1)) & 1);
        int n = h->count[len];
        if (code - n < first) {
            *used = len;
            return h->symbol[index + (code - first)];
        }
        index += n;
        first = (first + n) << 1;
        code <<= 1;
    }
    return -2;
}

static uint32_t adler32(uint32_t adler, const uint8_t *p, size_t n)
{
    uint32_t a = adler & 0xffff, b = adler >> 16;
    while (n) {
        size_t k = n < 5552 ? n : 5552;
        n -= k;
        while (k--) {
            a += *p++;
            b += a;
        }
        a %= 65521;
        b %= 65521;
    }
    return b << 16 | a;
}

// The window's piece holding position, made if it is not yet: null without memory.
static uint8_t *pieceAt(Inflater *s, unsigned position)
{
    uint8_t **piece = &s->pieces[position / INFLATER_PIECE];
    if (!*piece) {
        unsigned start = position - position % INFLATER_PIECE;
        unsigned length = INFLATER_WINDOW - start < INFLATER_PIECE ? INFLATER_WINDOW - start : INFLATER_PIECE;
        *piece = (uint8_t *)s->allocate(s->opaque, length);
    }
    return *piece;
}

static void refill(Inflater *s, const uint8_t **in, size_t *inLength)
{
    while (s->bitCount <= 56 && *inLength) {
        s->bits |= (uint64_t)*(*in)++ << s->bitCount;
        s->bitCount += 8;
        (*inLength)--;
    }
}

static void take(Inflater *s, unsigned n)
{
    s->bits >>= n;
    s->bitCount -= n;
}

static void fixedTables(Inflater *s)
{
    if (s->tablesFixed) return;
    unsigned i = 0;
    for (; i < 144; i++) s->codeLengths[i] = 8;
    for (; i < 256; i++) s->codeLengths[i] = 9;
    for (; i < 280; i++) s->codeLengths[i] = 7;
    for (; i < 288; i++) s->codeLengths[i] = 8;
    build(&s->literals, s->codeLengths, 288);
    memset(s->codeLengths, 5, 30);
    build(&s->distances, s->codeLengths, 30);
    s->tablesFixed = 1;
}

static InflaterStatus run(Inflater *s, const uint8_t **in, size_t *inLength, uint8_t **out, size_t *outLength,
                          uint8_t **counted)
{
    for (;;) {
        refill(s, in, inLength);
        switch (s->state) {
        case ZLIB_HEADER: {
            if (s->bitCount < 16) return INFLATER_MORE;
            unsigned cmf = s->bits & 255, flg = (s->bits >> 8) & 255;
            if ((cmf & 15) != 8 || (cmf >> 4) > 7 || (cmf << 8 | flg) % 31 || (flg & 0x20)) goto fail;
            take(s, 16);
            s->state = BLOCK_HEADER;
            break;
        }
        case BLOCK_HEADER: {
            if (s->bitCount < 3) return INFLATER_MORE;
            s->final = s->bits & 1;
            unsigned type = (s->bits >> 1) & 3;
            take(s, 3);
            if (type == 0) {
                take(s, s->bitCount & 7);   // to the byte
                s->state = STORED_LENGTHS;
            } else if (type == 1) {
                fixedTables(s);
                s->state = CODES;
            } else if (type == 2) {
                s->state = TABLE_SIZES;
            } else {
                goto fail;
            }
            break;
        }
        case STORED_LENGTHS: {
            if (s->bitCount < 32) return INFLATER_MORE;
            unsigned length = s->bits & 0xffff, complement = (s->bits >> 16) & 0xffff;
            if (length != (~complement & 0xffff)) goto fail;
            take(s, 32);
            s->stored = length;
            s->state = STORED;
            break;
        }
        case STORED:
            while (s->stored) {
                if (!*outLength) return INFLATER_MORE;
                unsigned position = (unsigned)(s->total & (WINDOW - 1));
                uint8_t *piece = s->flat ? NULL : pieceAt(s, position);
                if (!piece && !s->flat) return INFLATER_NO_MEMORY;
                if (s->bitCount >= 8) {
                    uint8_t c = s->bits & 255;
                    take(s, 8);
                    if (piece) piece[position % INFLATER_PIECE] = c;
                    *(*out)++ = c;
                    (*outLength)--;
                    s->total++;
                    s->stored--;
                    continue;
                }
                if (!*inLength) return INFLATER_MORE;
                size_t n = s->stored;
                if (n > *inLength) n = *inLength;
                if (n > *outLength) n = *outLength;
                if (piece) {
                    if (n > INFLATER_PIECE - position % INFLATER_PIECE) n = INFLATER_PIECE - position % INFLATER_PIECE;
                    if (n > WINDOW - position) n = WINDOW - position;   // the window wraps there
                    memcpy(piece + position % INFLATER_PIECE, *in, n);
                }
                memcpy(*out, *in, n);
                *in += n, *inLength -= n;
                *out += n, *outLength -= n;
                s->total += n;
                s->stored -= (unsigned)n;
            }
            s->state = s->final ? (s->zlib ? ZLIB_TRAILER : DONE) : BLOCK_HEADER;
            break;
        case TABLE_SIZES:
            if (s->bitCount < 14) return INFLATER_MORE;
            s->literalCount = 257 + (s->bits & 31);
            s->distanceCount = 1 + ((s->bits >> 5) & 31);
            s->lengthCount = 4 + ((s->bits >> 10) & 15);
            if (s->literalCount > 286 || s->distanceCount > 30) goto fail;
            take(s, 14);
            memset(s->codeLengthLengths, 0, sizeof s->codeLengthLengths);
            s->filled = 0;
            s->state = CODE_LENGTH_LENGTHS;
            break;
        case CODE_LENGTH_LENGTHS:
            while (s->filled < s->lengthCount) {
                if (s->bitCount < 3) {
                    refill(s, in, inLength);
                    if (s->bitCount < 3) return INFLATER_MORE;
                }
                s->codeLengthLengths[lengthOrder[s->filled++]] = s->bits & 7;
                take(s, 3);
            }
            s->tablesFixed = 0;
            if (!build(&s->distances, s->codeLengthLengths, 19)) goto fail;
            s->filled = 0;
            s->state = CODE_LENGTHS;
            break;
        case CODE_LENGTHS: {
            unsigned total = s->literalCount + s->distanceCount;
            while (s->filled < total) {
                refill(s, in, inLength);
                uint64_t b = s->bits;
                unsigned n = s->bitCount, used;
                int symbol = decode(&s->distances, b, n, &used);
                if (symbol == -1) return INFLATER_MORE;
                if (symbol < 0) goto fail;
                b >>= used, n -= used;
                if (symbol < 16) {
                    s->codeLengths[s->filled++] = (uint8_t)symbol;
                } else {
                    unsigned extra = symbol == 16 ? 2 : symbol == 17 ? 3 : 7;
                    if (n < extra) return INFLATER_MORE;
                    unsigned repeat = (symbol == 16 ? 3 : symbol == 17 ? 3 : 11) + (unsigned)(b & ((1u << extra) - 1));
                    b >>= extra, n -= extra;
                    if (symbol == 16 && !s->filled) goto fail;
                    if (s->filled + repeat > total) goto fail;
                    uint8_t value = symbol == 16 ? s->codeLengths[s->filled - 1] : 0;
                    memset(s->codeLengths + s->filled, value, repeat);
                    s->filled += repeat;
                }
                s->bits = b, s->bitCount = n;
            }
            if (!s->codeLengths[256]) goto fail;   // a block must be able to end
            if (!build(&s->literals, s->codeLengths, s->literalCount) ||
                !build(&s->distances, s->codeLengths + s->literalCount, s->distanceCount))
                goto fail;
            s->state = CODES;
            break;
        }
        case CODES:
            for (;;) {
                // Flat, the output may be full with the block's end still to read: the code is
                // decoded first, and only one that gives output waits for room.
                if (!*outLength && !s->flat) return INFLATER_MORE;
                unsigned position = (unsigned)(s->total & (WINDOW - 1));
                uint8_t *piece = s->flat ? NULL : pieceAt(s, position);
                if (!piece && !s->flat) return INFLATER_NO_MEMORY;
                refill(s, in, inLength);
                uint64_t b = s->bits;
                unsigned n = s->bitCount, used;
                int symbol = decode(&s->literals, b, n, &used);
                if (symbol == -1) return INFLATER_MORE;
                if (symbol < 0) goto fail;
                if (symbol != 256 && !*outLength) return INFLATER_MORE;
                if (symbol < 256) {
                    take(s, used);
                    if (piece) piece[position % INFLATER_PIECE] = (uint8_t)symbol;
                    *(*out)++ = (uint8_t)symbol;
                    (*outLength)--;
                    s->total++;
                    continue;
                }
                if (symbol == 256) {
                    take(s, used);
                    s->state = s->final ? (s->zlib ? ZLIB_TRAILER : DONE) : BLOCK_HEADER;
                    break;
                }
                symbol -= 257;
                if (symbol >= 29) goto fail;
                b >>= used, n -= used;
                unsigned extra = lengthExtra[symbol];
                if (n < extra) return INFLATER_MORE;
                unsigned length = lengthBase[symbol] + (unsigned)(b & ((1u << extra) - 1));
                b >>= extra, n -= extra;
                int d = decode(&s->distances, b, n, &used);
                if (d == -1) return INFLATER_MORE;
                if (d < 0 || d >= 30) goto fail;
                b >>= used, n -= used;
                extra = distanceExtra[d];
                if (n < extra) return INFLATER_MORE;
                unsigned distance = distanceBase[d] + (unsigned)(b & ((1u << extra) - 1));
                b >>= extra, n -= extra;
                if (distance > s->total) goto fail;
                s->bits = b, s->bitCount = n;
                s->copyLength = length;
                s->copyDistance = distance;
                s->state = COPY;
                break;
            }
            break;
        case COPY:
            while (s->copyLength && s->flat) {
                // From the output itself: a run where the copy overlaps what it writes.
                if (!*outLength) return INFLATER_MORE;
                size_t n = s->copyLength;
                if (n > *outLength) n = *outLength;
                const uint8_t *source = s->flat + (size_t)(s->total - s->copyDistance);
                uint8_t *to = *out;
                if (n <= s->copyDistance) memcpy(to, source, n);
                else
                    for (size_t i = 0; i < n; i++) to[i] = source[i];
                *out += n, *outLength -= n;
                s->total += n;
                s->copyLength -= (unsigned)n;
            }
            while (s->copyLength) {
                if (!*outLength) return INFLATER_MORE;
                unsigned position = (unsigned)(s->total & (WINDOW - 1));
                unsigned from = (position - s->copyDistance) & (WINDOW - 1);
                uint8_t *piece = pieceAt(s, position);
                if (!piece) return INFLATER_NO_MEMORY;
                size_t n = s->copyLength;
                if (n > *outLength) n = *outLength;
                if (n > INFLATER_PIECE - position % INFLATER_PIECE) n = INFLATER_PIECE - position % INFLATER_PIECE;
                if (n > INFLATER_PIECE - from % INFLATER_PIECE) n = INFLATER_PIECE - from % INFLATER_PIECE;
                // Nor past the window's end, where it wraps, for either.
                if (n > WINDOW - position) n = WINDOW - position;
                if (n > WINDOW - from) n = WINDOW - from;
                uint8_t *to = piece + position % INFLATER_PIECE;
                const uint8_t *source = s->pieces[from / INFLATER_PIECE] + from % INFLATER_PIECE;
                if (n <= s->copyDistance) {
                    memmove(to, source, n);
                } else {
                    for (size_t i = 0; i < n; i++) to[i] = source[i];   // overlapping: a run
                }
                memcpy(*out, to, n);
                *out += n, *outLength -= n;
                s->total += n;
                s->copyLength -= (unsigned)n;
            }
            s->state = CODES;
            break;
        case ZLIB_TRAILER: {
            take(s, s->bitCount & 7);
            if (s->bitCount < 32) return INFLATER_MORE;
            uint32_t expected = (uint32_t)((s->bits & 255) << 24 | ((s->bits >> 8) & 255) << 16 |
                                           ((s->bits >> 16) & 255) << 8 | ((s->bits >> 24) & 255));
            take(s, 32);
            s->adler = adler32(s->adler, *counted, (size_t)(*out - *counted));
            *counted = *out;
            if (s->adler != expected) goto fail;
            s->state = DONE;
            break;
        }
        case DONE:
            return INFLATER_END;
        case FAILED:
            return INFLATER_ERROR;
        }
    }
fail:
    s->state = FAILED;
    return INFLATER_ERROR;
}

Inflater *inflaterNew(int zlib, InflaterAllocate allocate, InflaterRelease release, void *opaque)
{
    if (!allocate) allocate = defaultAllocate;
    if (!release) release = defaultRelease;
    Inflater *s = (Inflater *)allocate(opaque, sizeof *s);
    if (!s) return NULL;
    memset(s, 0, sizeof *s);
    s->allocate = allocate;
    s->release = release;
    s->opaque = opaque;
    inflaterReset(s, zlib);
    return s;
}

void inflaterReset(Inflater *s, int zlib)
{
    s->zlib = zlib;
    s->state = zlib ? ZLIB_HEADER : BLOCK_HEADER;
    s->total = 0;
    s->bits = 0;
    s->bitCount = 0;
    s->final = 0;
    s->tablesFixed = 0;
    s->adler = 1;
    s->stored = s->copyLength = s->copyDistance = 0;
    s->flat = NULL;
}

void inflaterFlat(Inflater *s, uint8_t *base)
{
    s->flat = base;
}

void inflaterFree(Inflater *s)
{
    if (!s) return;
    for (unsigned i = 0; i < INFLATER_PIECES; i++)
        if (s->pieces[i]) s->release(s->opaque, s->pieces[i]);
    s->release(s->opaque, s);
}

InflaterStatus inflaterRun(Inflater *s, const uint8_t **in, size_t *inLength, uint8_t **out, size_t *outLength)
{
    uint8_t *counted = *out;
    InflaterStatus status = run(s, in, inLength, out, outLength, &counted);
    if (s->zlib && s->state != DONE) s->adler = adler32(s->adler, counted, (size_t)(*out - counted));
    return status;
}

uint64_t inflaterTotalOut(const Inflater *s)
{
    return s->total;
}
