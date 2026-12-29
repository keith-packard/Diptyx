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

// Line breaking for East Asian text, after UAX #14 (Unicode line breaking) and CSS Text 3:
// ideographs, kana, and their punctuation may break between any two characters, except
// that closing punctuation may not begin a line nor opening punctuation end one (kinsoku);
// and a source line break between two such wide characters is not a space.
#pragma once

// Characters set without spaces between words, which a line may break between: CJK
// ideographs, kana, bopomofo, CJK punctuation, and fullwidth forms. Hangul is not, as Korean
// is set with spaces.
inline bool eastAsianWide(int c)
{
    return (c >= 0x2E80 && c <= 0x2FDF) ||   // CJK radicals, Kangxi radicals
           (c >= 0x3000 && c <= 0x303F) ||   // CJK symbols and punctuation
           (c >= 0x3040 && c <= 0x30FF) ||   // hiragana, katakana
           (c >= 0x3100 && c <= 0x312F) ||   // bopomofo
           (c >= 0x31A0 && c <= 0x31FF) ||   // bopomofo extended, CJK strokes, katakana extensions
           (c >= 0x3200 && c <= 0x33FF) ||   // enclosed CJK, CJK compatibility
           (c >= 0x3400 && c <= 0x4DBF) ||   // CJK extension A
           (c >= 0x4E00 && c <= 0x9FFF) ||   // CJK unified ideographs
           (c >= 0xF900 && c <= 0xFAFF) ||   // CJK compatibility ideographs
           (c >= 0xFE30 && c <= 0xFE4F) ||   // CJK compatibility forms
           (c >= 0xFF00 && c <= 0xFF60) ||   // fullwidth forms
           (c >= 0xFFE0 && c <= 0xFFE6) ||
           (c >= 0x20000 && c <= 0x3FFFF);   // CJK extensions B and on
}

// Punctuation and small kana that may not begin a line (UAX #14's CL, CP, EX, IS, NS, and
// the conditional CJ class, taken strictly as Japanese and Chinese typesetting do).
inline bool noLineStart(int c)
{
    switch (c) {
    case 0x3001: case 0x3002: case 0x3009: case 0x300B: case 0x300D: case 0x300F: case 0x3011:
    case 0x3015: case 0x3017: case 0x3019: case 0x301B: case 0x301E: case 0x301F:
    case 0x3005: case 0x303B: case 0x309B: case 0x309C: case 0x309D: case 0x309E: case 0x30A0:
    case 0x30FB: case 0x30FC: case 0x30FD: case 0x30FE:
    case 0x3041: case 0x3043: case 0x3045: case 0x3047: case 0x3049: case 0x3063: case 0x3083:
    case 0x3085: case 0x3087: case 0x308E: case 0x3095: case 0x3096:
    case 0x30A1: case 0x30A3: case 0x30A5: case 0x30A7: case 0x30A9: case 0x30C3: case 0x30E3:
    case 0x30E5: case 0x30E7: case 0x30EE: case 0x30F5: case 0x30F6:
    case 0xFF01: case 0xFF09: case 0xFF0C: case 0xFF0E: case 0xFF1A: case 0xFF1B: case 0xFF1F:
    case 0xFF3D: case 0xFF5D: case 0xFF60: case 0xFE30: case 0xFE50: case 0xFE51: case 0xFE52:
    case 0x2019: case 0x201D: case 0x2026: case 0x2025: case 0x00B7:
    case ',': case '.': case ';': case ':': case '!': case '?': case ')': case ']': case '}':
        return true;
    }
    return c >= 0x31F0 && c <= 0x31FF; // small katakana extensions
}

// Punctuation that may not end a line (UAX #14's OP).
inline bool noLineEnd(int c)
{
    switch (c) {
    case 0x3008: case 0x300A: case 0x300C: case 0x300E: case 0x3010: case 0x3014: case 0x3016:
    case 0x3018: case 0x301A: case 0x301D: case 0xFF08: case 0xFF3B: case 0xFF5B: case 0xFF5F:
    case 0x2018: case 0x201C: case '(': case '[': case '{':
        return true;
    }
    return false;
}

// Whether a line may break between a and b, two characters with no space between them:
// after a zero width space (UAX #14's ZW), which Thai, Lao, Khmer, and Burmese text may
// carry between its words, and beside an East Asian wide character, unless kinsoku forbids
// it. An inline picture, set as U+FFFC, breaks as an ideograph does (CSS Text: an atomic
// inline).
inline bool breakBetween(int a, int b)
{
    if (a == ' ' || b == ' ' || a == '\n' || b == '\n' || a == 0x00A0 || b == 0x00A0) return false;
    if (a == 0x200B) return true;
    // After the typographic spaces, en quad to hair space but the figure space (UAX #14's BA),
    // unless what follows may not begin a line (a French thin space before its "!" or ";"):
    // table cells set an em space apart broke only where a line ran out, inside a number.
    if (a >= 0x2000 && a <= 0x200A && a != 0x2007) return !noLineStart(b);
    return (eastAsianWide(a) || eastAsianWide(b) || a == 0xFFFC || b == 0xFFFC) && !noLineStart(b) && !noLineEnd(a);
}
// Scripts written without spaces between words, whose words only a dictionary finds (UAX
// #14's class SA): Thai, Lao, Burmese, Khmer, Tai Tham, New Tai Lue, and Tai Viet. Without
// one, a phrase too long for a line breaks between its clusters, where it reaches the margin.
inline bool complexContext(int c)
{
    return (c >= 0x0E00 && c <= 0x0EFF) ||   // Thai, Lao
           (c >= 0x1000 && c <= 0x109F) ||   // Myanmar
           (c >= 0x1780 && c <= 0x17FF) ||   // Khmer
           (c >= 0x1950 && c <= 0x19FF) ||   // Tai Le, New Tai Lue, Khmer symbols
           (c >= 0x1A20 && c <= 0x1AAF) ||   // Tai Tham
           (c >= 0xA9E0 && c <= 0xA9FF) ||   // Myanmar extended B
           (c >= 0xAA60 && c <= 0xAADF);     // Myanmar extended A, Tai Viet
}

// CJK punctuation a full line may hang into the margin, as Japanese typesetting does
// (burasage): the ideographic comma and full stop, and their fullwidth forms.
inline bool hangingEastAsian(int c)
{
    return c == 0x3001 || c == 0x3002 || c == 0xFF0C || c == 0xFF0E;
}
