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

// The library's catalog on the card: runs, each a file holding some books, sorted in each of
// the library's orders, read a screen at a time rather than kept in memory (the notes'
// reports/2026-12-19-catalog-design.md). The catalog knows nothing of how the library sorts:
// each book comes with a key for each order whose bytes, compared plainly, give that order,
// and the books whose keys agree up to their first NUL byte are a group (an author, a folder),
// named by the first one's group name.
//
// A run, little-endian:
//   header   the magic, its batches, its books, the firmware's fingerprint, and the sections
//   books    a 40-byte entry each: its strings' offsets (title, author, path, record), its
//            progress and flags (one 32-bit word, written in place), its book file's and
//            record file's sizes and times, and its detail's offset
//   strings  NUL-terminated UTF-8, of any length
//   per order: each position's book number and key's offset (8 bytes), and the groups
//            (first position, count, name's offset)
// The strings' offsets, keys' and groups' names' too, count from the strings' start, and
// every string lies within the strings section. The path order's keys are the paths with
// '/' made the lowest byte (pathKey), so a walk of the card visiting each folder's names in
// byte order finds its books in that order, and the catalog can be compared with the card
// a book at a time (LibraryCatalog::update).
#pragma once

#include "stash.h"
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>

namespace Catalog {

// AUTHOR lists an author's books by title, AUTHOR_DATE by date, AUTHOR_SERIES by series
// (BookOrder); the three group alike.
enum Order { AUTHOR, TITLE, FOLDER, AUTHOR_DATE, AUTHOR_SERIES, PATH, ORDERS };
enum Flags : uint16_t { FAVORITE = 1, REMOVED = 2, PARSE_ERROR = 4, DRM = 8 };

// A book as a run is given it to write, and as it is read back.
struct Book {
    std::string title, author, path, record;
    std::string detail;             // the line beneath its title in the library: its series, year
    std::string key[ORDERS];       // bytes ordered as the order sorts, a group's up to a NUL;
                                    // the path order's is made from the path (pathKey)
    std::string groupName[ORDERS];  // the name of the group it begins, if it is the first
    uint16_t progress = 0;          // per mille
    uint16_t flags = 0;
    uint32_t fileSize = 0, fileTime = 0, recordSize = 0, recordTime = 0;
};

struct Group {
    uint32_t first = 0, count = 0;  // positions in its order
    std::string name;
};

// A path's key in the path order: its bytes, with '/' made the lowest (1).
std::string pathKey(const std::string &path);

// At most the bytes a book adds to a run's strings (its fields, keys, and group names, each
// with its NUL or length), which writeRun holds as one block: writeRun reserves their sum, and
// a batch's is kept within a budget (libraryCatalog.cpp).
size_t stringBytes(const Book &book);

// Write a run of the books, sorted by each order's keys, to path (as path + ".new", then
// renamed). The books are reordered. Returns whether it was written whole.
bool writeRun(const std::string &path, uint32_t firstBatch, uint32_t lastBatch, uint64_t fingerprint,
              std::vector<Book> &books);

class Run;
// Write the books of runs that are not removed as one run to path, as writeRun would have
// written them (.new, then renamed), holding none of them in memory: each order is a merge of
// the runs' own, and what cannot be written in place goes through files beside path, deleted
// after (each run open, the run written, and three more files open at once). The runs are
// left as they were. Returns whether it was written whole.
bool mergeRuns(const std::string &path, const std::vector<Run *> &runs, uint32_t firstBatch, uint32_t lastBatch,
               uint64_t fingerprint);

// A run, read from the card as needed: nothing of it is kept but its header and the file,
// which is read and written through the stash's shared blocks (stash.h): its positions,
// entries, and keys lie together, so a screen's books come from a few blocks, where each of
// their small reads went to the card.
class Run {
public:
    ~Run();
    bool open(const std::string &path);
    void close();
    bool isOpen() const { return store.isOpen(); }
    uint32_t count() const { return books; }
    uint32_t firstBatch() const { return first; }
    uint32_t lastBatch() const { return last; }
    uint64_t fingerprint() const { return firmware; }

    // The book at a position in an order: its number, its key, and the book itself.
    uint32_t bookAt(Order order, uint32_t position);
    std::string keyAt(Order order, uint32_t position);
    bool book(uint32_t number, Book &book);
    // A book as a list shows it: its title, path, detail, progress, and flags, the rest not read.
    bool listing(uint32_t number, Book &book);
    // A book's progress, flags, and files' sizes and times, without its strings.
    bool state(uint32_t number, Book &book);
    const std::string &name() const { return path; }
    // The books at count positions from first, as a screen shows them, in few reads: the
    // positions at once, the entries at once where their numbers run on (in the author order
    // they do), and the strings from one window, where they lie together.
    bool screen(Order order, uint32_t first, uint32_t count, std::vector<Book> &books);
    // The first position whose key is not below key.
    uint32_t lowerBound(Order order, const std::string &key);
    uint32_t groups(Order order) const { return groupCount[order]; }
    bool group(Order order, uint32_t index, Group &group);
    // A book's progress and flags, written in place.
    bool setState(uint32_t number, uint16_t progress, uint16_t flags);

private:
    friend bool mergeRuns(const std::string &, const std::vector<Run *> &, uint32_t, uint32_t, uint64_t);
    bool read(uint32_t at, void *buffer, size_t length);
    uint32_t word(uint32_t at);
    std::string string(uint32_t offset);
    Stash::File store;
    std::string path;
    uint32_t books = 0, first = 0, last = 0;
    uint64_t firmware = 0;
    uint32_t booksAt = 0, stringsAt = 0, stringsSize = 0;
    uint32_t positionsAt[ORDERS] = {}, groupsAt[ORDERS] = {}, groupCount[ORDERS] = {};
};

}
