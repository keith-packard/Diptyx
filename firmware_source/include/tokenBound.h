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

#include <stddef.h>
#include <stdint.h>

namespace xml {

// Expat holds each token whole while it reads it (a start tag with its attributes, a comment,
// a processing instruction, a declaration, an entity reference), in a buffer that doubles to
// fit, and copies a start tag's attributes into tables sized by their count; a book's markup
// would decide how much memory reading it takes (a 100 KB attribute: 131 KB of buffer and a
// 100 KB copy). TokenBound passes a document's bytes on to Expat with every token held within
// fixed bounds, so its buffer never needs more than the pieces it is fed plus one token.
//
// Real books come nowhere near the bounds: over 960 EPUBs, the longest start tag is 2,027
// bytes (SVG path data, 1,662), the most attributes on an element 11, the longest comment
// 2,964 bytes. Past them, what cannot be drawn goes: a start tag keeps its attributes up to
// TOKEN_MOST bytes (a value cut there at a character, outside a reference) and at most
// ATTRIBUTES_MOST of them; a comment's text, and a processing instruction's or declaration's,
// is cut at TOKEN_MOST; an element's or attribute's name at NAME_MOST bytes (the same in its
// start and end tags); an entity reference whose name runs past NAME_MOST is ended there, so
// it is passed through as written, where Expat would have taken the rest of the chapter for
// its name. Elements nest at most DEPTH_MOST deep (real books, 26): one deeper is left out,
// start and end tags, its content joining the element it is in, so Expat's stack of open
// elements and every array kept a level (our open elements and their styles) stay within
// bounds too. Text and CDATA pass unchanged: Expat passes them on as they come.
//
// A document's bytes are filtered a piece at a time, and may shrink; positions in what Expat
// reads are mapped back to the document's (sourceOffset), so a place recorded from Expat (an
// element's start, for reading it again) is the document's own.
class TokenBound {
public:
    static constexpr size_t TOKEN_MOST = 2048;
    static constexpr unsigned ATTRIBUTES_MOST = 32;
    static constexpr size_t NAME_MOST = 64;
    static constexpr unsigned DEPTH_MOST = 64;
    // The most filter may write past what it reads in a call, where it writes what it held
    // back or closes a token it cut short ("-->" for ">", the dashes left out perhaps in an
    // earlier call): a tag's "<", and two bytes a cut token, a few of which can end in a call.
    static constexpr size_t SLACK = 16;

    // Filters up to n bytes from in to out, which has room for n + SLACK, and returns how many
    // it wrote; used is set to how many it read, n unless it stopped early, as it does once a
    // call has noted PLACES / 2 places where its output and the document part, so Expat is
    // given what it has (and its places asked for) before the earliest could be forgotten.
    // Pieces are passed in order, the rest of one again after an early stop.
    size_t filter(char *out, const char *in, size_t n, size_t &used);

    // The document's offset of the byte at offset filtered in what filter has written.
    long long sourceOffset(long long filtered) const;

    // A reading that begins at an element's start tag (read again, ReadAgain) begins at that
    // element's depth, so what is left out is what the document's reading left out.
    void setDepth(unsigned elements) { depth = elements; }

private:
    enum State : uint8_t {
        TEXT,
        OPEN,        // after "<"
        BANG,        // after "<!"
        BANG_DASH,   // after "<!-"
        COMMENT,
        PI,
        DECLARATION,
        CDATA,
        TAG,         // a start or end tag, outside a value
        VALUE,       // in an attribute's quoted value
    };
    State state = TEXT;
    bool subset = false;      // in a DOCTYPE's internal subset, where markup returns to it
    bool closing = false;     // a "]" seen in the subset, which a ">" then ends
    bool cutting = false;     // past the token's bound: what follows is left out
    bool rest = false;        // in a start tag cut at an attribute: the rest left out to its ">"
    bool slash = false;       // a "/" left out, just before what may be "/>"
    bool question = false;    // a "?" just before what may be "?>"
    bool name = false;        // in a name in a tag (the element's, or an attribute's)
    bool named = false;       // the tag's element named, so a name after it is an attribute's
    bool wantValue = false;   // after an attribute's "=", before its value
    char quote = 0;           // the open quote, in a value or a declaration
    uint8_t dashes = 0;       // "-" in a row (a comment's end), or "]" (CDATA's)
    uint8_t reference = 0;    // in an entity reference: 1 plus its name's characters so far
    unsigned attributes = 0;  // a start tag's attributes so far
    size_t length = 0;        // the token's bytes so far
    size_t nameLength = 0;    // the name's
    long long less = 0;       // where the "<" held back (in OPEN) is in the document
    bool skipping = false;    // leaving out a whole tag (one past DEPTH_MOST, or its end tag)
    bool ending = false;      // the tag is an end tag
    bool lastSlash = false;   // the tag's last character outside a value was "/" (empty element)
    unsigned depth = 0;       // open elements kept
    unsigned deeper = 0;      // open elements left out, within the deepest kept
    int placesNoted = 0;      // in this call to filter

    // The map of positions: where filter's output and the document part, each from a place
    // in the output on (at) by the document's bytes it is ahead (ahead). Places are recorded
    // only where a token is cut, which needs it TOKEN_MOST bytes long, so the few kept cover
    // every place Expat still holds; earlier ones fold into base.
    struct Place {
        long long at, ahead;
    };
    static constexpr int PLACES = 16;
    Place places[PLACES] = {};
    int placeCount = 0, placeNext = 0;
    long long base = 0;       // the document's bytes ahead before the earliest place kept
    long long consumed = 0, written = 0;
    long long ahead = 0;      // as last recorded

    // Writes c, the document's byte at source (or one written in place of what was left
    // out), noting a place where the two part.
    void emit(char *out, size_t &w, long long source, char c);
    // An entity reference's name followed in text or a value: c, or ";" to end one too long.
    char referenceChar(char c);
};

}   // namespace xml
