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

// How well each cache serves, for choosing their sizes: every cache keeps a Counter of its
// lookups that hit and missed, the entries it let go to make room (evictions) or dropped all
// at once (a book closed, memory short), and the bytes and entries it holds now and at most.
// Work done again each time because nothing keeps its result counts as a Counter too, with
// misses alone. The console's "cache stats" prints them and "cache reset" zeroes them;
// layout-check prints them with --cache-stats.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace CacheStats {

struct Counter {
    const char *name;
    // What it may hold, in bytes; 0 when it is bounded otherwise, or not at all. A cache with
    // a budget reads it here, so it can be changed for measuring (the console's "cache budget").
    std::atomic<size_t> budget;
    std::atomic<uint32_t> hits{0}, misses{0}, evictions{0}, drops{0};
    std::atomic<uint64_t> missBytes{0};   // the bytes read or made again on a miss, where known
    std::atomic<uint64_t> micros{0};      // time spent, where timed (the card's operations)
    std::atomic<size_t> bytes{0}, entries{0}, peakBytes{0}, peakEntries{0};
    // For a cache that keeps its own counts (FreeType's, in C): copies them in, or zeroes
    // them with reset, before they are printed or reset.
    void (*sync)(Counter &, bool reset) = nullptr;
    Counter *next;

    Counter(const char *name, size_t budget = 0) : name(name), budget(budget), next(head()) { head() = this; }
    Counter(const Counter &) = delete;
    Counter &operator=(const Counter &) = delete;

    void hit() { hits.fetch_add(1, std::memory_order_relaxed); }
    void miss(size_t made = 0)
    {
        misses.fetch_add(1, std::memory_order_relaxed);
        missBytes.fetch_add(made, std::memory_order_relaxed);
    }
    void evicted(uint32_t n = 1) { evictions.fetch_add(n, std::memory_order_relaxed); }
    void dropped() { drops.fetch_add(1, std::memory_order_relaxed); }
    // What the cache holds now, after a change.
    void holds(size_t nowBytes, size_t nowEntries)
    {
        bytes = nowBytes;
        entries = nowEntries;
        if (nowBytes > peakBytes) peakBytes = nowBytes;
        if (nowEntries > peakEntries) peakEntries = nowEntries;
    }

    static Counter *&head()
    {
        static Counter *first = nullptr;
        return first;
    }
};

// Set the budget of the cache named name, or of the one whose name's first word it is
// ("dithered" for "dithered pictures"); whether there was one.
inline bool setBudget(const std::string &name, size_t bytes)
{
    for (Counter *c = Counter::head(); c; c = c->next) {
        std::string n = c->name;
        if (c->budget && (n == name || n.substr(0, n.find(' ')) == name)) {
            c->budget = bytes;
            return true;
        }
    }
    return false;
}

// Zero every count, and start the peaks from what is held now.
inline void reset()
{
    for (Counter *c = Counter::head(); c; c = c->next) {
        if (c->sync) c->sync(*c, true);
        c->hits = 0;
        c->misses = 0;
        c->evictions = 0;
        c->drops = 0;
        c->missBytes = 0;
        c->micros = 0;
        c->peakBytes = c->bytes.load();
        c->peakEntries = c->entries.load();
    }
}

// One line a cache: "PREFIX NAME hits=H misses=M evictions=E drops=D missBytes=B bytes=N
// entries=N peakBytes=N peakEntries=N budget=N us=N", then "PREFIX end", written in one piece, so
// other tasks' output does not land among the lines.
inline void print(FILE *out, const char *prefix)
{
    for (Counter *c = Counter::head(); c; c = c->next)
        if (c->sync) c->sync(*c, false);
    std::string text;
    char line[256];
    for (Counter *c = Counter::head(); c; c = c->next) {
        snprintf(line, sizeof line,
                 "%s %s hits=%u misses=%u evictions=%u drops=%u missBytes=%llu bytes=%u entries=%u peakBytes=%u peakEntries=%u budget=%u us=%llu\n",
                 prefix, c->name, (unsigned)c->hits, (unsigned)c->misses, (unsigned)c->evictions, (unsigned)c->drops,
                 (unsigned long long)c->missBytes, (unsigned)c->bytes, (unsigned)c->entries, (unsigned)c->peakBytes,
                 (unsigned)c->peakEntries, (unsigned)c->budget.load(), (unsigned long long)c->micros);
        text += line;
    }
    text += std::string(prefix) + " end\n";
    fwrite(text.data(), 1, text.size(), out);
    fflush(out);
}

}
