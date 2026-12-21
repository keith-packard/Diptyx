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

#include <algorithm>
#include <stdint.h>
#include <string_view>
#include <utility>
#include <vector>

// The table of contents' entries that name elements of one chapter, by a hash of the id each
// names, to the entry's index: what laying out the chapter looks each element's id up in, to
// find the pages its entries begin on. Kept as hashes, sorted, as a long table of contents
// held as strings took more memory than a board without PSRAM has (EpubParser::tocAnchors).
// Two ids of one chapter with the same hash would place an entry at the other's page.
struct TocAnchors {
    std::vector<std::pair<uint32_t, int>> entries; // (hash, entry), by hash

    // FNV-1a, 32 bits.
    static uint32_t hash(std::string_view id)
    {
        uint32_t h = 2166136261u;
        for (unsigned char c : id) h = (h ^ c) * 16777619u;
        return h;
    }
    bool empty() const { return entries.empty(); }
    // The first entry naming id, or -1.
    int find(std::string_view id) const
    {
        uint32_t h = hash(id);
        auto at = std::lower_bound(entries.begin(), entries.end(), std::make_pair(h, -1));
        return at != entries.end() && at->first == h ? at->second : -1;
    }
};
