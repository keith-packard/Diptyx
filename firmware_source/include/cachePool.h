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

// One budget for the caches of content (a book's chapters and items, its pictures as dithered,
// the fonts' glyphs), so what one does not need another can use: an addition that would pass
// the budget takes room from whichever member holds the least recently used entry, its own
// included, down to each member's floor, which no other takes. Each member also has its cap,
// its own budget (CacheStats::Counter::budget), past which it gives up its own entries.
//
// The pool's budget is the board's (BOARD_CACHE_POOL). On the Diptyx it is its members' caps
// together, so no member takes from another, as before the pool; on the X3, much less, and
// the members share it.
#pragma once

#include "cacheStats.h"
#include <stddef.h>
#include <stdint.h>

namespace CachePool {

// The order of use of every member's entries: a use takes the next.
uint64_t tick();

struct Member {
    CacheStats::Counter &stats;   // its counts; its budget is its cap
    size_t floor;                 // what no other member takes from it
    size_t held = 0;
    Member *next = nullptr;
    Member(CacheStats::Counter &stats, size_t floor) : stats(stats), floor(floor) {}
    virtual ~Member() = default;
    // The use of the least recently used entry it can give up (none in use), or UINT64_MAX.
    virtual uint64_t oldest() = 0;
    // Give it up, telling the pool (removed).
    virtual void evictOldest() = 0;
};

void join(Member &member);
// A member going away (a book's parser) leaves, its entries freed by it.
void leave(Member &member);
// Room for bytes more in member: its own entries past its cap, then the pool's least recently
// used past the budget, give way. Returns whether it may add them; then it calls added.
bool makeRoom(Member &member, size_t bytes);
void added(Member &member, size_t bytes);
void removed(Member &member, size_t bytes);
size_t budget();
size_t held();

}
