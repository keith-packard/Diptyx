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


#include <cstdio>

#include "stdioFix.h"

bool StdioFix::check(const char *path)
{
    // Issue 1374's case: a buffer filled exactly by fwrites, then a putc, with a guard byte
    // just past the buffer's end.
    const int SIZE = 128, CHUNK = 16;
    char buffer[SIZE + 1];
    buffer[SIZE] = 0x55;
    FILE *f = fopen(path, "w");
    if (!f) return false;
    setvbuf(f, buffer, _IOFBF, SIZE);
    char data[SIZE];
    for (int i = 0; i < SIZE; i++) data[i] = (char)i;
    for (int at = 0; at < SIZE; at += CHUNK) fwrite(data + at, 1, CHUNK, f);
    fputc('\n', f);
    fclose(f);
    remove(path);
    return buffer[SIZE] == 0x55;
}
