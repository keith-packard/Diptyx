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

// inflater-check FILE...: check the firmware's inflater (src/inflater.c) against zlib. Each
// file is deflated by zlib at several levels and strategies, raw and in zlib's wrapping, then
// inflated with input and output given in pieces of random sizes (often a single byte), and
// compared; then deflated streams with bits flipped are inflated, which must end without
// reading or writing out of bounds (build with the sanitizers, as the Makefile does).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#include "inflater.h"

static unsigned seed = 1;

static unsigned next(void)
{
    seed = seed * 1103515245 + 12345;
    return seed >> 8;
}

// A piece's size: a single byte, a few, or up to most.
static size_t piece(size_t most)
{
    switch (next() % 4) {
    case 0: return 1;
    case 1: return next() % 17 + 1;
    default: return next() % (most ? most : 1) + 1;
    }
}

static unsigned char *deflated(const unsigned char *data, size_t size, int level, int strategy, int raw, int memLevel,
                               size_t *packedSize)
{
    z_stream z;
    memset(&z, 0, sizeof z);
    if (deflateInit2(&z, level, Z_DEFLATED, raw ? -15 : 15, memLevel, strategy) != Z_OK) return NULL;
    size_t bound = deflateBound(&z, size) + 64;
    unsigned char *packed = malloc(bound);
    z.next_in = (unsigned char *)data;
    z.avail_in = size;
    z.next_out = packed;
    z.avail_out = bound;
    int status = deflate(&z, Z_FINISH);
    *packedSize = z.total_out;
    deflateEnd(&z);
    if (status != Z_STREAM_END) {
        free(packed);
        return NULL;
    }
    return packed;
}

static int same(const unsigned char *data, size_t size, int level, int strategy, int raw, int memLevel)
{
    size_t packedSize;
    unsigned char *packed = deflated(data, size, level, strategy, raw, memLevel, &packedSize);
    if (!packed) return 0;
    unsigned char *out = malloc(size + 1);
    Inflater *inflater = inflaterNew(!raw, NULL, NULL, NULL);
    const uint8_t *in = packed;
    size_t inLeft = packedSize, got = 0;
    InflaterStatus status = INFLATER_MORE;
    while (status == INFLATER_MORE) {
        size_t inGiven = piece(4096), outGiven = piece(8192);
        if (inGiven > inLeft) inGiven = inLeft;
        if (outGiven > size + 1 - got) outGiven = size + 1 - got;
        size_t inLength = inGiven, outLength = outGiven;
        uint8_t *o = out + got;
        status = inflaterRun(inflater, &in, &inLength, &o, &outLength);
        inLeft -= inGiven - inLength;
        got += outGiven - outLength;
        if (status == INFLATER_MORE && !inLeft && inGiven == inLength && outGiven == outLength) break;
    }
    int ok = status == INFLATER_END && got == size && !memcmp(out, data, size);
    if (!ok)
        fprintf(stderr, "differs: level %d, strategy %d, %s: status %d, %zu bytes of %zu\n", level, strategy,
                raw ? "raw" : "zlib", status, got, size);
    inflaterFree(inflater);
    free(out);
    free(packed);
    return ok;
}

static long flipped;

// Inflate corrupted copies of the file's stream, counting them in flipped; those found malformed.
static long corrupted(const unsigned char *data, size_t size)
{
    size_t packedSize;
    unsigned char *packed = deflated(data, size, 6, Z_DEFAULT_STRATEGY, 0, 8, &packedSize);
    if (!packed || !packedSize) {
        free(packed);
        return 0;
    }
    size_t room = size + 65536;
    unsigned char *out = malloc(room);
    long malformed = 0;
    for (int k = 0; k < 50; k++) {
        unsigned char *bad = malloc(packedSize);
        memcpy(bad, packed, packedSize);
        for (int j = 0; j <= k % 4; j++) bad[next() % packedSize] ^= (unsigned char)(1 << (next() & 7));
        Inflater *inflater = inflaterNew(1, NULL, NULL, NULL);
        const uint8_t *in = bad;
        size_t inLength = packedSize, outLength = room;
        uint8_t *o = out;
        malformed += inflaterRun(inflater, &in, &inLength, &o, &outLength) == INFLATER_ERROR;
        flipped++;
        inflaterFree(inflater);
        free(bad);
    }
    free(out);
    free(packed);
    return malformed;
}

int main(int argc, char **argv)
{
    static const int levels[] = {0, 1, 6, 9};
    static const int strategies[] = {Z_DEFAULT_STRATEGY, Z_FILTERED, Z_HUFFMAN_ONLY, Z_RLE, Z_FIXED};
    long checks = 0, differ = 0, malformed = 0;
    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        if (!f) {
            perror(argv[i]);
            continue;
        }
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        unsigned char *data = malloc(size + 1);
        size_t read = fread(data, 1, size, f);
        fclose(f);
        for (int l = 0; l < 4; l++)
            for (int s = 0; s < 5; s++)
                for (int raw = 0; raw < 2; raw++, checks++) differ += !same(data, read, levels[l], strategies[s], raw, (l + s) % 9 + 1);
        malformed += corrupted(data, read);
        free(data);
    }
    printf("%ld streams inflated, %ld differ; %ld corrupted, %ld found malformed\n", checks, differ, flipped, malformed);
    return differ != 0;
}
