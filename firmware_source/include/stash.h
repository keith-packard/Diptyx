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

// The stash: data kept in files on the card, read and written through a fixed set of blocks
// in memory, so that what a book makes, however much of it there is, costs the memory of those
// blocks alone.
//
// A stash file (Stash::File) is read and written a block (BLOCK bytes) at a time. A block in
// use is pinned (Stash::Pin), for reading or for writing, and stays where it is until the pin
// ends; a block not pinned may be given up for another, the least recently used first. A block
// pinned for writing is marked changed, and a changed block is written back to its file before
// its place is given to another, or when its file is flushed or closed; one only read is not
// written. The blocks are shared by every stash file, made once as the firmware starts
// (Stash::prepare), at the heap's bottom, and kept.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string>

namespace Stash {

constexpr uint32_t BLOCK = 512;

// The blocks, made now (as the firmware starts, so they lie at the heap's bottom, where they
// leave no hole), and how many.
void prepare();
uint32_t blocks();

class File {
public:
    File() = default;
    ~File();
    File(const File &) = delete;
    File &operator=(const File &) = delete;
    // The file at path: read alone, or (writable) read and written, made if create and it is
    // missing (else whether it was there). Any file this was open on is closed first.
    bool open(const std::string &path, bool writable = false, bool create = false);
    // Its changed blocks written back, its blocks given up, and the file closed.
    void close();
    bool isOpen() const { return file != nullptr; }
    // Its changed blocks written back.
    bool flush();
    // Its contents forgotten: its blocks given up unwritten and its length none, so what is
    // read before it is written again is zeros. For scratch whose contents are done with
    // (the point store's, a glyph's points past those in memory): what never left the
    // blocks never reaches the card.
    void discard();
    // Bytes at an offset, read through its blocks: whether all of them were there.
    bool read(uint32_t at, void *out, uint32_t length);
    // Bytes written at an offset through its blocks, the file growing as it must.
    bool write(uint32_t at, const void *in, uint32_t length);
    // Its length, written blocks counted as they will be.
    uint32_t size() const { return length; }
    // A read or write failed: the rest fail too.
    bool failed() const { return broken; }
    const std::string &path() const { return name; }

private:
    friend class Pin;
    friend struct Access;
    std::string name;
    FILE *file = nullptr;
    uint32_t length = 0;
    bool writable = false, broken = false;
};

// A block of a stash file held where it is for as long as the pin lasts: bytes() is its
// BLOCK bytes, of which length() are the file's (a block past the end reads as zeros, and a
// pin for writing makes the file reach it). A pin that could not be had (every block pinned,
// or the read failed) is not ok().
class Pin {
public:
    enum Mode { READ, WRITE };
    Pin(File &file, uint32_t number, Mode mode = READ);
    ~Pin();
    Pin(const Pin &) = delete;
    Pin &operator=(const Pin &) = delete;
    bool ok() const { return slot >= 0; }
    uint8_t *bytes();
    uint32_t length() const;
    // The bytes written through it reach the file at least to end (an offset in the block).
    void wrote(uint32_t end);

private:
    File &file;
    int slot = -1;
};

} // namespace Stash
