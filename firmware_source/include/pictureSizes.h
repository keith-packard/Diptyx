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

// The open book's pictures' own sizes, by path, on the card on every board
// (book_data/index/HASH.pic). Each picture the manifest lists is measured once, as the book
// opens with nothing else drawing (EpubParser::load, the frame lent on a board without
// PSRAM), and the file is kept for later openings while the book's file is unchanged. A
// layout then finds a size here rather than reading the picture's header, which needs an
// inflate window in the middle of the layout, where a board without PSRAM often has none.
//
// A picture missing from the manifest is the book's fault (EPUB requires every resource
// listed), so it has no size, and is left out.
//
// The file: "DXPIC 1\n"; the book file's size and modification time, the pictures' count, the
// table's slots (a power of two), and where they begin (32 bits each, little-endian), and 4
// bytes kept; the book's path, then each picture's, each ending in a null; then the table,
// a 12-byte slot for each (where its path is, 0 for an empty slot; the path's FNV-1a hash;
// its width and height, 16 bits each, both 0 when its size could not be read), found by
// probing from its hash. Read through a fixed cache of two blocks.
#pragma once
#include <functional>
#include <stdint.h>
#include <stdio.h>
#include <string>

class PictureSizes {
public:
    // The table of the book being read; one book is read at a time.
    static PictureSizes &shared();

    // At the opening of the book at bookPath: whether its table on the card is current. If
    // not, it is begun again: each picture is given to add as the manifest is read, then
    // measure reads their sizes.
    bool open(const std::string &bookPath);
    void add(const std::string &path);
    // Each picture's size from readSize, which returns false when it runs out of memory; then
    // the table is given up (none for the book, so each layout reads headers itself).
    void measure(const std::function<bool(const std::string &path, int &width, int &height)> &readSize);

    enum Found { NO_TABLE, FOUND, MISSING };
    // The size of the picture at path in the book at bookPath: FOUND (0 by 0 when it could not
    // be read), MISSING from the book's manifest, or NO_TABLE when the book has none here.
    Found find(const std::string &bookPath, const std::string &path, int &width, int &height);

    // Whether a path names a picture the firmware decodes, by its extension, as Image does.
    static bool isPicture(const std::string &path);
    // Its file closed and its book forgotten, as the book's mode ends (Memory::enterMode).
    void endMode();

private:
    static constexpr int HEADER = 32, SLOT = 12, BLOCK = 512;
    FILE *file = nullptr;
    std::string book;        // its path, the table's when ready
    bool ready = false, building = false;
    uint32_t count = 0, slots = 0, slotsAt = 0, end = 0;

    struct Block {
        int64_t at = -1;
        uint32_t used = 0;
        uint8_t bytes[BLOCK];
    };
    Block blocks[2];
    uint32_t uses = 0;

    void close(bool discard);
    bool read(uint32_t at, void *out, size_t length);
    bool write(uint32_t at, const void *data, size_t length);
    bool pathAt(uint32_t at, std::string &path);
    static std::string key(const std::string &path);
    static uint32_t hashOf(const std::string &s);
    static std::string fileName(const std::string &bookPath);
};
