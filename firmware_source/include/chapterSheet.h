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

// A chapter's style sheet as its <style> and <link> elements build it, in the order they
// come: the reader's defaults, then each sheet the chapter links (kept by the book for its
// later chapters linking the same ones, EpubParser::styleSheetAfter), and its own <style>
// blocks. Both the layout (HtmlParser) and the compiler (compiledChapter.h) build it alike,
// so a compiled chapter's styles are those the layout would have found.
#pragma once
#include "miniCSS.h"
#include <functional>
#include <string>

namespace xml { class XMLElement; }
class EpubParser;
class ByteSource;

// A path in an attribute with its XML entities replaced (htmlParser.cpp).
std::string attributePath(const char *value);
// A path relative to the file at base_file, or within the book from its root (epub_base) when
// it begins with "/"; empty for a URL outside the book (htmlParser.cpp).
std::string resolve_relative_path(const std::string &base_file, const std::string &relative, const std::string &epub_base);

class ChapterSheet {
public:
    // With shared false, the sheets it reads are its own, freed with it, neither taken from
    // nor left in the book's (the compiler's, which outlive nothing it compiles).
    ChapterSheet(EpubParser *epub, const std::string &basePath, bool shared = true)
        : epub(epub), basePath(basePath), shared(shared) {}
    StyleSheet sheet;
    // Read a <style> element's text into the sheet.
    void readStyle(const xml::XMLElement &element);
    // The same for one not held, its text given in pieces by text, which passes each to each
    // in order, and returns whether it could: hashed as it passes, kept if short; if long and
    // not on the card already, given again into a file on the card that the sheet is read
    // from. So the text is never held whole.
    using Pieces = std::function<void(const char *piece, size_t length)>;
    void readStyleText(const std::function<bool(const Pieces &each)> &text);
    // A <style> element being read now, not held (its document CanReadAgain): its text read
    // again as readStyleText wants it, from what open opens, the chapter at its start tag
    // (the layout's reading of it, or the compiler's, from the book). False if it could not
    // be, when readStyle may be tried.
    bool readStyleAt(const xml::XMLElement &element, const std::function<std::unique_ptr<ByteSource>()> &open);
    // Read the sheet a <link> names, if it is a style sheet; whether it was.
    bool readLink(const xml::XMLElement &element);

private:
    EpubParser *epub;
    std::string basePath;
    std::string sequence;      // the book style sheets read so far, for EpubParser's cache
    bool shared = true;        // false once a <style> element makes the sheet the chapter's own
};
