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


// The scratch file of an open book's arrays, without PSRAM (bookArray.h).
#include "bookArray.h"

#if !BOARD_PSRAM
#include "esp_log.h"
#include "stash.h"
#include <new>
#include <stdio.h>

static const char *TAG = "arrays";
static const char ARRAYS_PATH[] = "/sdcard/book_data/arrays.tmp";

namespace {
// The file, made in static memory as the first array's block is, and destroyed as the last is
// given back, so nothing of it (its path among them) outlives the mode its arrays were made in.
alignas(Stash::File) unsigned char fileSpace[sizeof(Stash::File)];
Stash::File *file = nullptr;
uint32_t used = 0;     // the file's bytes taken
uint32_t blocks = 0;   // the arrays' blocks not given back
bool warned = false;

Stash::File *opened()
{
    if (file) return file;
    file = new (fileSpace) Stash::File();
    // Afresh: what an earlier book left there is its record's, saved.
    remove(ARRAYS_PATH);
    if (!file->open(ARRAYS_PATH, true, true) && !warned) {
        ESP_LOGW(TAG, "%s not made: arrays past their first elements are lost", ARRAYS_PATH);
        warned = true;
    }
    used = 0;
    return file;
}
}

namespace BookArrays {

bool take(uint32_t bytes, uint32_t &at)
{
    Stash::File *f = opened();
    if (!f->isOpen() || f->failed()) return false;
    at = used;
    used += bytes;
    return true;
}

void read(uint32_t at, void *out, uint32_t length)
{
    if (!file || !file->read(at, out, length)) memset(out, 0, length);
}

void write(uint32_t at, const void *in, uint32_t length)
{
    if (file && !file->write(at, in, length) && !warned) {
        ESP_LOGW(TAG, "%s: a write failed", ARRAYS_PATH);
        warned = true;
    }
}

void *made(size_t bytes)
{
    void *block = Memory::poolAllocate(Memory::view, bytes);
    blocks++;
    return block;
}

void given(void *block)
{
    if (!block) return;
    memoryFree(block);
    if (--blocks || !file) return;
    file->close();
    file->~File();
    file = nullptr;
    used = 0;
}

} // namespace BookArrays
#endif
