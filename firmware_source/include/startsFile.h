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

// The open book's pages' starts in a file on the card (Book::Starts, without PSRAM), read and
// written through the stash's blocks (stash.h), so that however many pages its chapters have,
// they cost memory only for those blocks and a few numbers.
//
// The file is made of the stash's blocks:
//   block 0      the header: magic, key, blocks made, chapters, the free chain's head, whether
//                it is being changed, and where each index block is
//   index blocks for 42 chapters each: the first and last blocks of the chapter's starts, and
//                how many there are
//   start blocks the next block of their chapter's, how many they hold, and 42 starts, each in
//                12 bytes as the book's record keeps them
// A chapter cleared, or its starts replaced, gives its blocks back to a chain of free blocks
// (its head in the header), which new blocks are taken from first. The file is made afresh
// when its key (the book, its layout settings, the layout's version) changes, or when the
// book is paginated again; it holds at most MOST_BLOCKS.
#pragma once
#include "bookHandler.h"
#include "stash.h"
#include <string>

class Book::StartsFile {
public:
    // The file for the book at path, its starts laid out under the settings key names; made
    // afresh if it was made under another key. False if the card has no room for it.
    bool open(const std::string &bookPath, uint32_t key);
    void close();
    bool isOpen() const { return file.isOpen() && !file.failed(); }
    size_t chapters() const { return chapterCount; }
    size_t count(int chapter);
    bool at(int chapter, int page, PageStart &out);
    bool append(int chapter, const PageStart &start);
    void clear(int chapter);
    // Every chapter's cleared, the file made afresh.
    void clear();
    // A chapter's starts made those of another, from left without any: a count goes into
    // SCRATCH, and replaces what was known only once it finishes.
    bool move(int from, int to);
    static constexpr int SCRATCH = Starts::SCRATCH;   // the last chapter the index holds
    static_assert(SCRATCH == 121 * 42 - 1, "the index's last chapter");
    // Every changed block written, then the header marked whole.
    void flush();
    // A key for a book's starts laid out under settings: what their layout depends on.
    static uint32_t keyFor(const Book &book, const RenderSettings &settings);

private:
    struct Entry {
        uint32_t first = 0, last = 0, count = 0;
    };
    bool entry(int chapter, Entry &e);
    bool setEntry(int chapter, const Entry &e);
    uint32_t newBlock();
    // A chain of blocks given back, for newBlock to take again.
    void freeChain(const Entry &e);
    bool writeHeader();
    // Before its first change since it was last flushed whole, the header is written marked
    // changing: the stash writes blocks back in any order, so a file left so by a reset may
    // hold an index naming blocks never written, and is made afresh as it opens.
    void changing();
    bool unflushed = false;
    Stash::File file;
    uint32_t key = 0, blocks = 1, chapterCount = 0;
    uint32_t freeHead = 0;   // the first block given back, chained through their next words
    // Where the last start read was, so reading on through a chapter follows its blocks once.
    int seenChapter = -1;
    uint32_t seenIndex = 0, seenBlock = 0;
};
