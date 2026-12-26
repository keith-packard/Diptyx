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
#include <stdio.h>
#include <functional>
#include <string>

// A book's own fonts (@font-face) are kept on the card in /sdcard/book_data/fonts,
// uncompressed and de-obfuscated, so reopening a book, or another book with the same font,
// reuses them. Faces are read from these files as glyphs are needed, keeping PSRAM free.
// The cache holds at most a tenth of the card, and never fills the card past nine tenths;
// the fonts used least recently are removed to make room. A font that does not fit is not
// used.
namespace BookFontCache {
    // This returns the cached font's path for a key, or an empty string when it is not
    // cached. fontClass is the OutlineFont::Class recorded with it.
    std::string find(const std::string &key, int &fontClass);
    // Add a font of size bytes, which write writes to the file it is given, returning
    // whether it succeeded. This returns the cached font's path, or an empty string when
    // the font does not fit, cannot be written, or is not a font FreeType reads.
    std::string add(const std::string &key, size_t size, const std::function<bool(FILE *)> &write,
                    int &fontClass);
    // Empty the cache when the firmware next starts, before any face reads from it: for
    // measuring a book's first opening (the console's "cache forget").
    void forgetAtStart();
    // Empty it now if forgetAtStart asked, as the firmware starts.
    void emptyIfAsked();
    // This says whether a path names a cached font.
    bool holds(const std::string &path);
    // Close the files that faces read from the cache hold open, as before the card is
    // handed to a computer or another book opened, and write the uses counted since.
    void closeFiles();
    // That, and the index let go, as a mode ends (Memory::enterMode): read again from the card
    // when a book next asks for a font, as it grows with each font the card holds.
    void endMode();
}
