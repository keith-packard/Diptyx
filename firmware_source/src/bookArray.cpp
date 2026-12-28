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


// The scratch files of an open book's arrays and of a paragraph's resolving, without PSRAM
// (bookArray.h).
#include "bookArray.h"

#if !BOARD_PSRAM
#include "esp_log.h"
#include "stash.h"
#include <new>
#include <stdio.h>

static const char *TAG = "arrays";

namespace BookArrays {

// An arena: its file, made in static memory as its first array's block is, and destroyed as
// the last is given back, so nothing of it (its path among them) outlives the mode its arrays
// were made in; and the pool its arrays' blocks come from.
struct Arena {
    const char *path;
    // Lasting, as the view's (Memory::View), for the book's arrays; else the current one, the layout's arena for a
    // layout's arrays, so their blocks, which come and go with each layout, are not mixed
    // with the book's.
    bool viewPool;
    alignas(Stash::File) unsigned char fileSpace[sizeof(Stash::File)];
    Stash::File *file = nullptr;
    uint32_t used = 0;     // the file's bytes taken
    uint32_t blocks = 0;   // the arrays' blocks not given back
    bool warned = false;

    Arena(const char *path, bool viewPool) : path(path), viewPool(viewPool) {}

    Stash::File *opened()
    {
        if (file) return file;
        file = new (fileSpace) Stash::File();
        // Afresh: what an earlier book or layout left there is spent (a book's arrays are its
        // record's, saved).
        remove(path);
        if (!file->open(path, true, true) && !warned) {
            ESP_LOGW(TAG, "%s not made: arrays past their first elements are lost", path);
            warned = true;
        }
        used = 0;
        return file;
    }
};

// The book's arrays last with its view; a paragraph's resolving, a layout.
Arena book("/sdcard/book_data/arrays.tmp", true);
Arena bidi("/sdcard/book_data/bidi.tmp", false);
Arena floats("/sdcard/book_data/floats.tmp", false);
Arena line("/sdcard/book_data/line.tmp", false);

bool take(Arena &arena, uint32_t bytes, uint32_t &at)
{
    Stash::File *f = arena.opened();
    if (!f->isOpen() || f->failed()) return false;
    at = arena.used;
    arena.used += bytes;
    return true;
}

void read(Arena &arena, uint32_t at, void *out, uint32_t length)
{
    if (!arena.file || !arena.file->read(at, out, length)) memset(out, 0, length);
}

void write(Arena &arena, uint32_t at, const void *in, uint32_t length)
{
    if (arena.file && !arena.file->write(at, in, length) && !arena.warned) {
        ESP_LOGW(TAG, "%s: a write failed", arena.path);
        arena.warned = true;
    }
}

void *made(Arena &arena, size_t bytes)
{
    void *block = arena.viewPool ? Memory::poolAllocate(Memory::lasting, bytes) : ::operator new(bytes);
    arena.blocks++;
    return block;
}

void given(Arena &arena, void *block)
{
    if (!block) return;
    memoryFree(block);
    if (--arena.blocks || !arena.file) return;
    arena.file->close();
    arena.file->~File();
    arena.file = nullptr;
    arena.used = 0;
}

} // namespace BookArrays
#endif
