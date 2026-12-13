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
#include <stdint.h>
#include <string>
#include <vector>

// A note: paragraphs of text, each in its own style, and each character with its own
// formatting, which overrides the paragraph's. Each note is an EPUB of one chapter in
// /sdcard/notes, so the library lists it and the reader shows it like a book, and other
// readers and computers open it too. A paragraph is a <p>, a heading <h1> to <h3>, and the
// title <p class="title">, with a style attribute giving its font, size, weight, line
// height, indent, and alignment; characters set in another font or size are in a <span>
// whose style says so, and bold and italic ones in <b> and <i>. The OPF marks it as a
// Diptyx note, as only those are edited; other books would lose what the editor does not
// keep.

// A paragraph's style: its kind, as a word processor's paragraph styles name them, and the
// font, size, weight, spacing, indent, and alignment its characters take unless they say
// otherwise.
struct NoteStyle {
    enum Kind : uint8_t { NORMAL, TITLE, HEADING1, HEADING2, HEADING3 };
    enum Align : uint8_t { LEFT, CENTER, RIGHT, JUSTIFY };
    Kind kind = NORMAL;
    std::string family;   // a font family's CSS name; empty for the reader's font
    int size = 100;       // the font size, in hundredths of the book font's, as CSS em are
    bool bold = false;
    int spacing = 120;    // the line height, in hundredths of the font size
    int indent = 0;       // the first line's indent, in hundredths of an em
    Align align = LEFT;
    bool operator==(const NoteStyle &) const = default;
    // A paragraph style's settings, as choosing it sets them, keeping the font.
    static NoteStyle of(Kind kind, const std::string &family = "");
    static const char *name(Kind kind);
};

// A character's formatting, in one word: bold and italic, its size in percent of its
// paragraph's, as CSS em are, and its font as an index into its note's fonts, where 0 in
// either takes the paragraph's.
namespace CharFormat {
    static const uint32_t BOLD = 1, ITALIC = 2;
    inline int size(uint32_t f) { return f >> 8 & 0xFFF; }
    inline int font(uint32_t f) { return f >> 20; }
    inline uint32_t withSize(uint32_t f, int size) { return (f & ~0xFFF00u) | (uint32_t)(size & 0xFFF) << 8; }
    inline uint32_t withFont(uint32_t f, int font) { return (f & 0xFFFFFu) | (uint32_t)(font & 0xFFF) << 20; }
}

struct NoteParagraph {
    std::vector<int> text;        // code points
    std::vector<uint32_t> marks;  // each code point's CharFormat
    NoteStyle style;
};

struct Note {
    static constexpr const char *FOLDER = "/sdcard/notes";

    std::string path;
    std::string identifier;  // the EPUB's unique identifier, kept across saves
    std::string created;     // when the note was made, as ISO 8601
    std::string author;      // whose it is: the device's name when it was made, kept across saves
    std::string language = "en";
    std::vector<NoteParagraph> paragraphs;
    std::vector<std::string> fonts;  // the fonts characters name, from CharFormat::font 1

    // The CharFormat index of a font's name, added if it is new.
    int fontIndex(const std::string &family);

    // A new, empty note, with a file name from the time it was made.
    static Note fresh(const NoteStyle &style);
    // The notes on the card, most recently changed first.
    static std::vector<std::string> list();
    // Whether an EPUB is a note the Diptyx made, and so may be edited, with its title.
    static bool isNote(const std::string &path, std::string *title = nullptr);

    bool load(const std::string &path);
    // Write the note, to a temporary file renamed over the old one, so a failed save
    // leaves the note as it was.
    bool save() const;
    // The note's title: its first line of text, or "Untitled note".
    std::string title() const;
};

// CSS for a paragraph style, and a paragraph style from CSS (the declarations a note writes;
// others are ignored).
std::string noteStyleCss(const NoteStyle &style);
NoteStyle noteStyleFromCss(const std::string &css, const NoteStyle &base);
