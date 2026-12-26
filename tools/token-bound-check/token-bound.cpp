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

// token-bound SEED OUT MAP < IN: IN filtered by TokenBound as the firmware feeds Expat, in
// pieces of pseudo-random sizes up to 2 KB (from SEED), each filtered (in parts, where filter
// stops early) into a buffer of its own; the output to OUT, and to MAP, after each part, each
// of its output bytes' offsets in IN, as sourceOffset gives them then ("OUTPUT SOURCE" a line).

#include "tokenBound.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: token-bound SEED OUT MAP < IN\n");
        return 2;
    }
    unsigned seed = (unsigned)strtoul(argv[1], nullptr, 10);
    FILE *out = fopen(argv[2], "wb"), *map = fopen(argv[3], "w");
    if (!out || !map) return 2;
    xml::TokenBound bound;
    std::vector<char> raw(2048), buffer(2048 + xml::TokenBound::SLACK);
    long long written = 0;
    for (;;) {
        seed = seed * 1103515245u + 12345u;
        size_t want = 1 + (seed >> 8) % 2048;
        size_t n = fread(raw.data(), 1, want, stdin);
        if (n == 0) break;
        for (size_t at = 0; at < n;) {
            size_t used = 0;
            size_t w = bound.filter(buffer.data(), raw.data() + at, n - at, used);
            if (w > used + xml::TokenBound::SLACK || (used == 0 && at < n)) {
                fprintf(stderr, "wrote %zu bytes from %zu\n", w, used);
                return 1;
            }
            at += used;
            fwrite(buffer.data(), 1, w, out);
            for (size_t k = 0; k < w; k++)
                fprintf(map, "%lld %lld\n", written + (long long)k, bound.sourceOffset(written + (long long)k));
            written += (long long)w;
        }
    }
    fclose(out);
    fclose(map);
    return 0;
}
