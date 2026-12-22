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

// A book's spine (each item's path and the page it asks to begin on) and its table of
// contents' records, as EpubParser reads them from the package and the NCX or nav document.
//
// Both grow with the book, so without PSRAM they are not held: they are written, as they are
// read, to a file on the card (book_data/index/HASH.idx, made again each time the book is
// opened), and read back through a fixed cache of two blocks and the last few paths. With
// PSRAM they are kept in memory, as before.
//
// The file: "DXIDX 1\n"; the spine's count, the table of contents' count, and where its
// records begin (32 bits each, little-endian), and 4 bytes kept; a 12-byte entry for each
// spine item (where its path is, the path's FNV-1a hash, its side, and 3 bytes kept); the
// paths, each ending in a null; then the table of contents' 8-byte records.
#pragma once
#include <deque>
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>

class BookIndex {
public:
    struct TocRecord {
        int16_t chapter;      // its spine item, or -1
        uint8_t depth;
        uint8_t anchored;     // whether it names an element there (by anchorHash, TocAnchors)
        uint32_t anchorHash;
    };

    BookIndex() = default;
    BookIndex(const BookIndex &) = delete;
    BookIndex &operator=(const BookIndex &) = delete;
    ~BookIndex();

    // Begin again for the book at bookPath, whose spine has spineCount items: on the card
    // unless inMemory (a book only listed, whose index is soon let go) or PSRAM is there.
    void begin(const std::string &bookPath, int spineCount, bool inMemory);
    // Each spine item in turn, then each table of contents record; clearToc forgets the
    // records so far (a table of contents that could not be read, before another is tried).
    void addSpine(const char *href, uint8_t side);
    void addToc(const TocRecord &record);
    void clearToc();
    // Done writing: the counts written, and the file kept open to read.
    void finish();

    int spineCount() const { return spines; }
    std::string href(int i);
    int side(int i);
    // The spine item whose path is href, or -1: looked for from the last found on, as the
    // table of contents names them in order.
    int indexOf(const std::string &href);
    int tocCount() const { return tocs; }
    TocRecord toc(int i);

private:
    static constexpr int ENTRY = 12, RECORD = 8, HEADER = 24, BLOCK = 512, HREFS = 4;
    bool onCard = false;
    FILE *file = nullptr;
    int spines = 0, tocs = 0, added = 0;
    uint32_t tocAt = 0, end = 0;
    int lastFound = 0;
    // In memory: the paths, sides, hashes, and records.
    std::vector<std::string> paths;
    std::vector<uint8_t> sides;
    std::deque<TocRecord> records;
    // On the card: two blocks of the file, the least recently used replaced, and the last few
    // paths read.
    struct Block {
        int64_t at = -1;
        uint32_t used = 0;
        uint8_t bytes[BLOCK];
    };
    Block blocks[2];
    uint32_t uses = 0;
    struct Href {
        int index = -1;
        uint32_t used = 0;
        std::string path;
    };
    Href hrefs[HREFS];

    void close();
    bool read(uint32_t at, void *out, size_t length);
    bool entry(int i, uint32_t &pathAt, uint32_t &hash, uint8_t &side);
    static uint32_t hashOf(const char *s);
};
