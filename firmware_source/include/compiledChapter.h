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

// A book's chapters compiled on the card, so laying one out reads no style sheet and no
// attribute it does not use.
//
// Each chapter is read once and written again (book_data/compiled/BOOK/CHAPTER.xhtml) with
// every element and text node it had, byte for byte in its text, so the layout counts and
// finds them as in the original (page starts, resume points, elements read again), but with
// only the attributes the layout reads, each element given its cascaded declarations
// (StyleSheet::computed) as a place in the chapter's table of styles (CHAPTER.sty):
// diptyx-style, and diptyx-letter for its ::first-letter declarations. Style sheets and <style>
// blocks are read at compiling only. The declarations do not depend on the reader's settings,
// which apply as the layout turns them into styles (Style::apply), so changing a setting
// leaves the compiled chapters as they are.
//
// The table: "DXSTY 1\n"; the book's font faces' count and where they begin (32 bits each,
// little-endian); then each distinct set of declarations, each property's name and value
// ending in nulls, the set ending in an empty name; then the faces, each its family, URL,
// and base ending in nulls and its weights and style (two 16-bit numbers and a byte).
//
// The chapter's pictures (CHAPTER.pix, their paths in the book, one a line) are each decoded
// once into a master (BOOK/PICTURE.pic, Image::writeMaster), which every drawing of the
// picture at any size resizes as it reads, so presentation never decodes a picture. The list
// is written as CHAPTER.pix.part with the chapter and renamed once every master is made: a
// chapter is compiled when its .xhtml, .sty, and .pix are all there.
//
// A book's compiled chapters are kept until the book's file changes (its size and time, in
// BOOK/book.id, with VERSION, which a change to the compiler or to what it writes raises).
#pragma once
#include "miniCSS.h"
#include <memory>
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>

class ByteSource;
class EpubParser;
namespace xml { class XMLElement; }

namespace Compiled {

constexpr int VERSION = 2;

// Whether chapters are compiled and laid out from their compiled copies: without PSRAM by
// default (decided 2026-12-27; the X3's simulator had laid out from them in every check), and
// with PSRAM only when DUODECIMO_COMPILED says, until its layout from them is checked page for
// page. DUODECIMO_COMPILED=0 turns them off without PSRAM, as the console's "compile off" does.
bool enabled();
void enable(bool on);
// The open book's compiled chapters forgotten, so the book is compiled afresh once it is
// opened again (the console's "compile again", for testing the compiler on the device).
void forget();
// Which book's folder was checked, forgotten as the book's mode ends (Memory::enterMode), so
// the next opening checks it again.
void endMode();

// Thrown by chapter() without PSRAM for a chapter not compiled yet: there the compiler runs
// only with the book's view closed (Reader::closeView), never under a layout, so the reader
// catches it where the layout began, compiles the chapter with the view closed, and lays the
// page out again (Reader::compileNeeded).
struct Needed {
    std::string path;
};

// The compiled copy of the chapter at path (normalised) in the book epub reads; null to read
// the original instead (a chapter the compiler could not compile). Not on the card yet, it is
// compiled now with PSRAM, else Needed is thrown.
std::unique_ptr<ByteSource> chapter(EpubParser &epub, const std::string &path);
// Whether a compile of the chapter at path failed with the view closed, so it is read from the
// book: the compiler's bounds are wrong for it, which tests count as a failure.
bool refused(const std::string &path);
void refuse(const std::string &path);
// Whether the chapter at path is compiled on the card; and compile it, giving way to a press
// with abandonOnInput, as idle time compiles ahead: what it wrote is kept, with where it
// stopped, and the next compiling of the chapter goes on from there.
enum Outcome { FAILED, COMPILED, GAVE_WAY };
bool isCompiled(EpubParser &epub, const std::string &path);
// A chapter that fails without abandonOnInput is refused (refused()) while its book stays the
// one compiled for.
Outcome compileChapter(EpubParser &epub, const std::string &path, bool abandonOnInput);

// A compiled chapter's table of styles, read through a fixed cache of two blocks and the
// last two sets of declarations read.
class Styles {
public:
    // The table of the chapter at path in the book at bookPath; false if it is not there.
    bool open(const std::string &bookPath, const std::string &path);
    bool isOpen() const { return file != nullptr; }
    ~Styles();
    // The declarations an element was compiled with (its diptyx-style), or none; and its
    // ::first-letter's (diptyx-letter). Each lasts until the next call.
    const StyleMap &declarations(const xml::XMLElement &element);
    const StyleMap &firstLetter(const xml::XMLElement &element);
    // The faces of the chapter's style sheets (@font-face).
    const StyleSheet::FontFaces &fontFaces() const { return faces; }

private:
    // Two sets of declarations: an element's and its ::first-letter's, read together. Each set's
    // array is made for ENTRIES at the start, with the cache, as growing it in kept as sets of
    // more declarations were read left kept's pages in pieces too small for its next blocks.
    static constexpr int BLOCK = 512, KEPT = 2, ENTRIES = 24;
    FILE *file = nullptr;
    StyleSheet::FontFaces faces;
    struct Block {
        int64_t at = -1;
        uint32_t used = 0;
        uint8_t bytes[BLOCK];
    };
    struct Kept {
        uint32_t at = 0;   // 0 for none
        uint32_t used = 0;
        StyleMap declarations;
    };
    // Its blocks and sets, made only once a table is open: a parser holds a Styles whether
    // its chapter is compiled or not, and a parser on the main task's stack (as one once
    // was) 1.2 KB larger overran it into the heap on the X3.
    struct Cache {
        Block blocks[2];
        Kept kept[KEPT];
    };
    std::unique_ptr<Cache> cache;
    uint32_t uses = 0;
    StyleMap none;
    const StyleMap &at(const char *place);
    bool read(uint32_t at, void *out, size_t length);
    bool string(uint32_t &at, std::string &out);
    void close();
};

// The book's folder on the card made ready for it (emptied if another version of the book
// filled it): whether it can be used, as for its pictures' masters.
bool prepare(const std::string &bookPath);
// The folder of the book at bookPath's compiled chapters, and a chapter's files there.
std::string folder(const std::string &bookPath);
std::string chapterFile(const std::string &bookPath, const std::string &path, const char *extension);
// The master of the picture at imagePath (normalised) in the book at bookPath, or with alpha,
// of its alpha (a shape-outside's, Image::alphaOnly).
std::string pictureFile(const std::string &bookPath, const std::string &imagePath, bool alpha = false);

} // namespace Compiled
