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

#include <string>

class Book;

// A book's record on the card (or in flash): what is known of the book, its reading position,
// its page counts and pages' starts, its bookmarks, and the settings it was laid out with.
//
// The file, NAME.book beside the books' other records (NAME the book's file name), is written
// and read a piece at a time, with no tree of it in memory: as JSON, a record of a long book
// took 25 KB of the X3's heap to read or write, and could only be read whole. Its parts are
// at known places, so a chapter's own data can be read alone:
//
//   the header (HEADER_BYTES), little endian: the magic "DXBOOK 1\n" (9 bytes, a newline so a
//   listing shows what the file is) and a pad; its flags (FLAG_*); the book's page and chapter
//   counts, its reading position (page, chapter, element), its word count, its metadata's
//   version, its series index (a float), each 4 bytes; its render settings, each 4 bytes,
//   their spacing in SPACING_ONE units (spacing.h) as SPACING_UNITS marks; then where each
//   section below begins and its bytes, 8 bytes a section, in SECTION order;
//   STRINGS, each a 2-byte length and its bytes: path, file name, title, author, sort title,
//   sort author, series, parse error, the parse and file fingerprints, the font's family;
//   CHAPTERS, 20 bytes a chapter: its page count (negative while estimated, 4 bytes), the side
//   it began on and its last page (2 bytes each, -1 when unknown), the index of its first page
//   start (4 bytes) and their number, the index of its first resume point and their number
//   (2 bytes each), and a pad;
//   STARTS, 12 bytes a page start: its element and offset (4 bytes each), its flags (forced,
//   usable, first letter, leading space, each a bit, and the bidi state in the high four),
//   and the text nodes before it its paragraph began (2 bytes, -1 for none), and a pad;
//   RESUMES, a resume point each: its page (4 bytes), offset and body offset (8 bytes each),
//   and the elements it reopens (a 2-byte length and its bytes);
//   TOC, 4 bytes a table of contents entry's page; MARKS, 12 bytes a bookmark (its page,
//   chapter, and element).
//
// A summary (the library's index, Book::partial) has the header and strings alone.
namespace BookRecord {
    // The record's file in folder for a book's file name.
    std::string path(const std::string &folder, const std::string &fileName);
    // The file its record had as JSON, before (Book::toJSON).
    std::string jsonPath(const std::string &folder, const std::string &fileName);
    // Write book's record, to a file beside path renamed over it once written whole; whether
    // it was.
    bool write(const Book &book, const std::string &path, bool summary = false);
    // Read a record; null if it is not one, or cannot be read.
    Book *read(const std::string &path);
    // Read the record of a book's file name in folder: its own, else its JSON one, which is
    // written again as its own and then removed; null if it has neither.
    Book *readIn(const std::string &folder, const std::string &fileName);
    // Whether a file in a records' folder is a record of either kind, and the book's file name
    // it is for.
    bool isRecord(const std::string &file, std::string *fileName = nullptr);
}
