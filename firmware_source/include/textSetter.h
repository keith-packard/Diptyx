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
#include <string>
#include <vector>
#include "fontHandler.h"

class Renderer;

// Setting text, shared by books and the interface: each character in a face that has it,
// words in scripts that need it shaped (HarfBuzz), measured, and drawn in a line's visual
// order. What differs between them is only the style a text starts from (a book's font and
// size, or the menus'); ContentParser lays books' characters out in lines and pages, and
// Renderer's interface text in a line or a few.
class ZipFile;
struct BoxSource;   // htmlParser.h's

// A picture set in a line (an inline <img>): its file and the size it is drawn at.
struct InlinePicture {
    std::string path, base;
    ZipFile *zip = nullptr;
    int width = 0, height = 0;
    // vertical-align against the line box, placed once the line is complete: 0 none (the
    // character's rise places it), 1 top, 2 bottom.
    int lineAlign = 0;
    // An inline block's pixels, drawn ahead into a page's framebuffer at (sourceX, sourceY),
    // in place of a picture's file; null for a picture, or when nothing it is on is drawn.
    std::shared_ptr<std::vector<unsigned char>> pixels{};
    int sourceX = 0, sourceY = 0;
    // Or, without PSRAM, where to read the inline block again from its chapter, to lay it
    // out where its line is drawn (HtmlParser::drawOwedBoxes): no page-sized buffer held.
    std::shared_ptr<const BoxSource> box{};
};

// A line holds one of these for each of its characters, so its lengths are short (pixels on
// a page, all well within 16 bits) and its fields ordered to pack: 44 bytes, from 60.
struct TextCharacter {
    int index;
    // Its place in its bidirectional paragraph's text (ContentParser::paragraphText), or -1
    // for one the layout adds (a hyphen, a list marker, a tab).
    int bidiIndex = -1;
    // A shaped word's glyphs, in visual order, on its first character, whose width is the
    // word's (TextSetter::shapeWord); its other characters are shapedPart, taking no room.
    std::shared_ptr<const std::vector<OutlineFont::Shaped>> shaped;
    // An inline picture, set as U+FFFC (the object replacement character), its advance the
    // picture's width and its rise how far its foot is above the baseline.
    std::shared_ptr<const InlinePicture> picture;
    FontHandler::TextStyle style;
    int16_t rise = 0;         // its baseline's height above the line's
    int16_t advance = -1;     // for a tab, the space it leaves; otherwise -1, for the glyph's
    int16_t width = -1;       // the glyph's advance, measured when the character is made
    int16_t lineHeight = -1;  // its CSS line-height in pixels, or -1 for its font's own
    int16_t spacing = 0;      // CSS letter-spacing, in pixels after it
    bool shapedPart = false;
};

// What a text's faces are chosen by, besides its style.
struct TextContext {
    int namedFamily = -1;              // a book's own family for the text, tried after the style's
    const char *language = nullptr;    // its BCP 47 tag, for HarfBuzz
    int orthography = -1;              // its language among Orthography's
    int fontClass = OutlineFont::SERIF;
    // The paragraph's direction for shaping a word's runs: base is 0 (left to right), 1 (right
    // to left), or -1 (from the word's first strong letter); always resolves even a word with
    // no right-to-left characters, as an auto or right-to-left paragraph must.
    int base = 0;
    bool alwaysResolve = false;
};

class TextSetter {
public:
    explicit TextSetter(Renderer *renderer) : renderer(renderer) {}
    // Choose the face of a character made in a style (its code point and TextStyle set), when
    // the style's face lacks it: the book's own family, the family chosen for the text's
    // language, the interface's icons, then the first family of its block that has it
    // (FontHandler::characterFamily); else Unifont draws it. Characters of scripts that are
    // shaped are left to shapeWord, which chooses a word's faces whole.
    void chooseFace(TextCharacter &c, const TextContext &context) const;
    // Finish a character made in a style (its code point and TextStyle set): default
    // ignorable characters take no room, and the rest are measured.
    void finish(TextCharacter &c) const;
    int measure(const TextCharacter &c) const;
    int width(const TextCharacter &c) const {
        if (c.shapedPart) return 0;
        return (c.advance >= 0 ? c.advance : c.width >= 0 ? c.width : measure(c)) + c.spacing;
    }
    // Shape the parts of the word text[from, to), whose first character is first and the rest
    // rest, in scripts that need it (Arabic, the Indic scripts, and every other script not set
    // a character at a time): each run of one script and bidirectional level is shaped in its
    // direction, in the style's face or a card family's that has its characters; its first
    // character carries its glyphs and width, and the others take no room. False, leaving
    // them as they were, when nothing in the word was shaped.
    bool shapeWord(const std::vector<int> &text, int from, int to, const TextContext &context, TextCharacter &first,
                   std::vector<TextCharacter> &rest) const;
    // Whether text from from up to to has a character in a script that needs shaping, as
    // shapeWord asks first: a word without one is not shaped.
    static bool needsShaping(const std::vector<int> &text, int from, int to);
    // Draw a character with its baseline at baseline, mirrored (rule L4) when it is at an odd
    // bidirectional level; returns how far the pen moves.
    int draw(int x, int baseline, const TextCharacter &c, bool mirrored, bool color = true) const;
    // Unicode's Default_Ignorable_Code_Point, but for the soft hyphen and the Hangul fillers.
    static bool defaultIgnorable(int c);
    // Whether a line may break between a and b, a last resort in a phrase of a script written
    // without spaces (complexContext): between two of its clusters.
    static bool clusterBoundary(int a, int b);

private:
    Renderer *renderer;
};
