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
#include <memory>
#include <unordered_map>
#include <stdint.h>
#include "stash.h"
#include <string>
#include <vector>

// Hyphenation by Liang's patterns, as TeX hyphenates, from TeX's hyph-utf8 converted to one
// .hyph file a language (font-collections' tools/hyphenation.py): its minimum lengths, its
// patterns, and its exception words. US and British English are built in; the other languages
// are read from the card's hyphenation folder, whose index.txt maps the language tags books
// give to files ("de de-1996"). A copy on the card takes the place of a built-in one.
class Hyphenator {
public:
    // A number standing for a language tag ("en-US", "de"), for a Style to carry; -1 for none.
    static int languageId(const std::string &tag);
    // The tag a language id stands for, lowercase ("en-us"), or nullptr for -1.
    static const char *languageTag(int id);
    // The hyphenator for a language, loaded when first asked for, or nullptr if there are no
    // patterns for it.
    static const Hyphenator *forLanguage(int id);
    // Release the languages loaded so far, as a new book is opened.
    static void forget();
    // That, and the language tags known: as a mode ends (Memory::enterMode), the ids given
    // out being the mode's alone.
    static void forgetAll();

    // The most letters a word hyphenated has, as TeX's limit is 63: a longer word has no breaks
    // but its soft hyphens. And the most letters a pattern is searched with, beyond any
    // language's longest.
    static const int WORD_MOST = 64;
    static const int KEY_MOST = 48;
    // Where a word may break: for a word of n letters (lowercase code points), sets breaks[p]
    // for each p from 1 to n-1 at which a hyphen may come before letter p (breaks has room for
    // n + 1, or WORD_MOST + 1, whichever is less). Within fixed buffers, allocating nothing.
    void breaks(const int *word, int n, bool *breaks) const;
    // The same, as a vector (tools/layout-check).
    void breaks(const int *word, int n, std::vector<bool> &breaks) const;

    int left = 2;   // the fewest letters a break may leave before it
    int right = 3;  // and after it

private:
    struct Source;
    bool parse(Source &source);
    // A file read where it is: its patterns' lines are searched as they are, and its
    // exceptions read along, so it takes no memory. A built-in one, in flash (useBuiltIn); and
    // without PSRAM, one on the card, read through the stash (useCard), in place of a table
    // of its patterns as large as they are (German's 342 KB).
    bool useBuiltIn(const char *begin, const char *end);
    bool useCard(const std::string &path);
    bool raw = false;
    const char *rawMemory = nullptr;
    std::unique_ptr<Stash::File> rawFile;
    size_t rawSize = 0;
    size_t rawPatterns = 0, rawPatternsEnd = 0;
    size_t rawExceptions = 0, rawExceptionsEnd = 0;
    // The file's bytes from at (at most n) into out, and how many; where the line after the
    // one at at begins, at most end; where the line holding at begins, at least floor; and
    // the line at at, up to its newline or end, into out (at most size bytes), its length, or
    // -1 when it is longer.
    size_t rawBytes(size_t at, char *out, size_t n) const;
    size_t rawLineAfter(size_t at, size_t end) const;
    size_t rawLineStart(size_t at, size_t floor) const;
    int rawLine(size_t at, size_t end, char *out, size_t size) const;
    // Whether a pattern has these letters, its digits (one a gap, from before its first
    // letter) then in digits; and whether a longer pattern begins with them, so a longer key
    // can match.
    bool find(const char *key, size_t length, bool &longer, uint8_t *digits) const;
    bool findBuiltIn(const char *key, size_t length, bool &longer, uint8_t *digits) const;
    // An exception word's marks (exceptions), up to WORD_MOST of them in marks, or false.
    bool exception(const char *letters, size_t length, char *marks, size_t &marked) const;
    // The patterns, sorted by their letters' bytes as the file lists them: each a length byte,
    // its letters (UTF-8), and a digit a nibble for each gap, low nibble first. Every 16th
    // pattern's offset is kept, and a search finds its block, then reads along it.
    std::string table;
    std::vector<uint32_t> blocks;
    size_t count = 0;
    std::unordered_map<std::string, std::string> exceptions; // each word's letters, to 1 after each letter it breaks after
    int longest = 0;                     // the most letters in a pattern
    // Where a word may break, as breaks gives it.
    void found(const int *word, int n, bool *breaks) const;
#ifdef DIPTYX_SIMULATOR
    // The simulator's check of a card file read in place: the same file parsed whole, in the
    // host's memory, each word's breaks the same from both.
    std::unique_ptr<Hyphenator> parsedCopy;
#endif
};

// Whether a code point is a letter, for finding the word to hyphenate; and its lowercase,
// for the Latin, Greek, and Cyrillic letters patterns are written in.
bool hyphenLetter(int c);
int hyphenLower(int c);
