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

// One budget for the caches of content (cachePool.h).
#include "cachePool.h"
#include "allocation.h"
#include "board.h"

namespace CachePool {

static uint64_t uses;
static Member *members;
static size_t total;
static CacheStats::Counter poolStats("cache pool", BOARD_CACHE_POOL);

uint64_t tick()
{
    return ++uses;
}

// When an allocation fails, the members' least recently used entries above their floors give
// way, a quarter of the pool or what there is, before it is tried again (Memory::onShortage).
static bool giveWay()
{
    size_t goal = total > budget() / 4 ? total - budget() / 4 : 0;
    bool freed = false;
    while (total > goal) {
        Member *chosen = nullptr;
        uint64_t when = UINT64_MAX;
        for (Member *m = members; m; m = m->next) {
            if (m->held <= m->floor) continue;
            uint64_t o = m->oldest();
            if (o < when) {
                when = o;
                chosen = m;
            }
        }
        if (!chosen) break;
        chosen->evictOldest();
        chosen->stats.evicted();
        freed = true;
    }
    return freed;
}

void join(Member &member)
{
    static bool giving = false;
    if (!giving) {
        giving = true;
        Memory::onShortage(giveWay);
    }
    for (Member *m = members; m; m = m->next)
        if (m == &member) return;
    member.next = members;
    members = &member;
}

void leave(Member &member)
{
    for (Member **m = &members; *m; m = &(*m)->next)
        if (*m == &member) {
            *m = member.next;
            break;
        }
    total -= member.held < total ? member.held : total;
    member.held = 0;
    member.next = nullptr;
    poolStats.holds(total, 0);
}

size_t budget()
{
    return poolStats.budget;
}

size_t held()
{
    return total;
}

bool makeRoom(Member &member, size_t bytes)
{
    join(member);
    size_t cap = member.stats.budget;
    if (bytes > cap || bytes > budget()) return false;
    // Past its cap, its own entries give way.
    while (member.held + bytes > cap) {
        if (member.oldest() == UINT64_MAX) return false;
        member.evictOldest();
        member.stats.evicted();
    }
    // Past the pool's budget, the least recently used of any member above its floor; the one
    // asking gives way down to nothing, as its own addition is to come.
    while (total + bytes > budget()) {
        Member *chosen = nullptr;
        uint64_t when = UINT64_MAX;
        for (Member *m = members; m; m = m->next) {
            if (m != &member && m->held <= m->floor) continue;
            uint64_t o = m->oldest();
            if (o < when) {
                when = o;
                chosen = m;
            }
        }
        if (!chosen) return false;
        chosen->evictOldest();
        chosen->stats.evicted();
    }
    return true;
}

void added(Member &member, size_t bytes)
{
    member.held += bytes;
    total += bytes;
    poolStats.holds(total, 0);
}

void removed(Member &member, size_t bytes)
{
    bytes = bytes < member.held ? bytes : member.held;
    member.held -= bytes;
    total -= bytes < total ? bytes : total;
    poolStats.holds(total, 0);
}

}
