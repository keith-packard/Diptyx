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

#include "tokenBound.h"

namespace xml {

static bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
// A byte inside a UTF-8 character, after its first: a cut there would split the character.
static bool continuation(char c) { return (static_cast<unsigned char>(c) & 0xc0) == 0x80; }

// A start tag's attributes are cut before one would begin past this, so the next (a name,
// "=", and a value cut at TOKEN_MOST) keeps the tag within its bound with its "/>".
static constexpr size_t ATTRIBUTE_ROOM = TokenBound::TOKEN_MOST - 2 * TokenBound::NAME_MOST - 16;

void TokenBound::emit(char *out, size_t &w, long long source, char c)
{
    if (source - written != ahead) {
        ahead = source - written;
        if (placeCount == PLACES) base = places[placeNext].ahead;   // the earliest, folded
        else placeCount++;
        places[placeNext] = { written, ahead };
        placeNext = (placeNext + 1) % PLACES;
        placesNoted++;
    }
    out[w++] = c;
    written++;
}

long long TokenBound::sourceOffset(long long filtered) const
{
    for (int k = 1; k <= placeCount; k++) {
        const Place &p = places[(placeNext - k + PLACES) % PLACES];
        if (p.at <= filtered) return filtered + p.ahead;
    }
    return filtered + base;
}

char TokenBound::referenceChar(char c)
{
    if (c == '&') {
        reference = 1;
        return c;
    }
    if (!reference) return c;
    if (c == ';' || space(c) || c == '<' || c == '"' || c == '\'') {
        reference = 0;   // ended, or not a reference after all, which Expat says
        return c;
    }
    if (++reference > NAME_MOST + 1) {
        reference = 0;
        return ';';
    }
    return c;
}

size_t TokenBound::filter(char *out, const char *in, size_t n, size_t &used)
{
    size_t w = 0;
    placesNoted = 0;
    for (size_t i = 0; i < n; i++) {
        if (placesNoted >= PLACES / 2) {
            used = i;
            return w;
        }
        char c = in[i];
        long long source = consumed++;
        // Control characters XML forbids (a form feed between chapters of a scanned book) are
        // spaces, as HTML has form feed: a book should not end at one. In UTF-8 and the
        // single-byte encodings they are single bytes.
        if (static_cast<unsigned char>(c) < 0x20 && c != '\t' && c != '\n' && c != '\r') c = ' ';
        switch (state) {
        case TEXT:
            if (subset) {
                // A DOCTYPE's internal subset: declarations, comments, and processing
                // instructions, until "]" and then ">".
                if (c == ']') closing = true;
                else if (c == '>' && closing) subset = closing = false;
                else if (!space(c)) closing = false;
            } else {
                c = referenceChar(c);
            }
            if (c == '<') {
                // Held back until the next byte says what it begins: a tag left out goes with it.
                state = OPEN;
                length = 1;
                reference = 0;
                less = source;
                break;
            }
            emit(out, w, source, c);
            break;

        case OPEN:
            length++;
            cutting = rest = slash = question = name = named = wantValue = skipping = ending = lastSlash = false;
            quote = 0;
            attributes = 0;
            if (c == '!' || c == '?') {
                state = c == '!' ? BANG : PI;
                emit(out, w, less, '<');
                emit(out, w, source, c);
                break;
            }
            state = TAG;
            if (c == '/') {
                // An end tag: of an element left out, it goes too.
                ending = true;
                if (deeper) {
                    skipping = true;
                    break;
                }
                emit(out, w, less, '<');
                emit(out, w, source, c);
                break;
            }
            if (depth >= DEPTH_MOST) {
                // A start tag past the depth: left out, its content joining the element it is in.
                skipping = true;
                lastSlash = c == '/';
                break;
            }
            emit(out, w, less, '<');
            if (c == '>') state = TEXT;   // "<>", which Expat will refuse
            else if (!space(c)) {
                name = named = true;
                nameLength = 1;
            }
            emit(out, w, source, c);
            break;

        case BANG:
            length++;
            if (c == '-') state = BANG_DASH;
            else if (c == '[') {
                state = CDATA;
                dashes = 0;
            } else state = DECLARATION;
            emit(out, w, source, c);
            break;

        case BANG_DASH:
            length++;
            if (c == '-') {
                state = COMMENT;
                dashes = 0;
            } else state = DECLARATION;
            emit(out, w, source, c);
            break;

        case COMMENT: {
            if (c == '>' && dashes >= 2) {
                // Its end; cut short, the dashes left out are written again before it.
                if (cutting) {
                    emit(out, w, source, '-');
                    emit(out, w, source, '-');
                }
                emit(out, w, source, c);
                state = TEXT;
                cutting = false;
                dashes = 0;
                break;
            }
            bool afterDash = dashes > 0;
            dashes = c == '-' ? (dashes < 2 ? dashes + 1 : 2) : 0;
            if (cutting) break;
            length++;
            // Cut between whole characters, and not just after a dash, which the end's "--"
            // would make a "--" within the comment (a dash here is left out with the rest).
            if (length >= TOKEN_MOST && !afterDash && !continuation(c)) {
                cutting = true;
                break;
            }
            emit(out, w, source, c);
            break;
        }

        case PI:
            if (c == '>' && question) {
                if (cutting) emit(out, w, source, '?');
                emit(out, w, source, c);
                state = TEXT;
                cutting = question = false;
                break;
            }
            question = c == '?';
            if (cutting) break;
            length++;
            if (length >= TOKEN_MOST && !question && !continuation(c)) {
                cutting = true;
                break;
            }
            emit(out, w, source, c);
            break;

        case DECLARATION:
            if (quote) {
                if (c == quote) {
                    quote = 0;
                    emit(out, w, source, c);   // closing what was cut too
                } else if (!cutting) {
                    length++;
                    if (length >= TOKEN_MOST && !continuation(c)) cutting = true;
                    else emit(out, w, source, c);
                }
                break;
            }
            if (c == '"' || c == '\'') {
                quote = c;
                if (!cutting) {
                    length++;
                    emit(out, w, source, c);
                }
                break;
            }
            if (c == '>') {
                emit(out, w, source, c);
                state = TEXT;
                cutting = false;
                break;
            }
            if (c == '[' && !cutting) {
                // A DOCTYPE's internal subset begins: its declarations are tokens of their own.
                emit(out, w, source, c);
                state = TEXT;
                subset = true;
                closing = false;
                break;
            }
            if (cutting) break;
            length++;
            if (length >= TOKEN_MOST && !continuation(c)) {
                cutting = true;
                break;
            }
            emit(out, w, source, c);
            break;

        case CDATA:
            if (c == '>' && dashes >= 2) state = TEXT;
            dashes = c == ']' ? (dashes < 2 ? dashes + 1 : 2) : 0;
            emit(out, w, source, c);
            break;

        case TAG:
            if (skipping) {
                // A tag left out whole, to its ">": a start tag past the depth (whose element
                // then counts as open within the deepest kept, unless it is empty), or the end
                // tag of one.
                if (quote) {
                    if (c == quote) quote = 0;
                } else if (c == '"' || c == '\'') {
                    quote = c;
                    lastSlash = false;
                } else if (c == '>') {
                    if (ending) deeper--;
                    else if (!lastSlash) deeper++;
                    skipping = false;
                    state = TEXT;
                } else {
                    lastSlash = c == '/';
                }
                break;
            }
            if (rest) {
                // Past the tag's bound at an attribute: the rest is left out, to its ">",
                // keeping a "/" just before it (an empty element's).
                if (quote) {
                    if (c == quote) quote = 0;
                } else if (c == '"' || c == '\'') {
                    quote = c;
                    slash = false;
                } else if (c == '/') {
                    slash = true;
                } else if (c == '>') {
                    if (slash) emit(out, w, source, '/');
                    emit(out, w, source, c);
                    state = TEXT;
                    if (!slash) depth++;
                    rest = slash = false;
                } else {
                    slash = false;
                }
                break;
            }
            if (c == '>') {
                emit(out, w, source, c);
                state = TEXT;
                if (ending) {
                    if (depth) depth--;
                } else if (!lastSlash) {
                    depth++;
                }
                break;
            }
            lastSlash = c == '/';
            if (c == '"' || c == '\'') {
                length++;
                quote = c;
                name = wantValue = false;
                reference = 0;
                state = VALUE;
                emit(out, w, source, c);
                break;
            }
            if (c == '=') {
                length++;
                name = false;
                wantValue = true;
                emit(out, w, source, c);
                break;
            }
            if (space(c) || c == '/') {
                name = false;
                // Between attributes, the rest goes once the tag has its fill.
                if (!wantValue && named && (length >= ATTRIBUTE_ROOM || attributes >= ATTRIBUTES_MOST)) {
                    rest = true;
                    slash = c == '/';
                    break;
                }
                length++;
                emit(out, w, source, c);
                break;
            }
            // A name's character: the element's, or, after it, an attribute's.
            if (!name) {
                name = true;
                nameLength = 0;
                if (named) attributes++;
                named = true;
            }
            if (++nameLength > NAME_MOST) break;   // the same in its start and end tags
            length++;
            emit(out, w, source, c);
            break;

        case VALUE:
            if (c == quote) {
                quote = 0;
                state = TAG;
                emit(out, w, source, c);
                length++;
                if (cutting) {
                    // Cut here, the tag ends with this attribute.
                    cutting = false;
                    rest = true;
                    slash = false;
                }
                break;
            }
            if (cutting) break;
            {
                // Not within a reference, nor at the ";" that ends one; at the "&" that begins
                // one, the reference is left out with the rest.
                bool inReference = reference != 0;
                c = referenceChar(c);
                length++;
                if (length < TOKEN_MOST - 8 || inReference || continuation(c)) {
                    emit(out, w, source, c);
                    break;
                }
            }
            cutting = true;
            reference = 0;
            break;
        }
    }
    used = n;
    return w;
}

}   // namespace xml
