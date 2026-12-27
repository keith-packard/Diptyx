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
#include "textSetter.h"
#include "bidi.h"
#include "lineBreak.h"
#include "orthography.h"
#include "profile.h"
#include "renderer.h"
#include <hb.h>

// Unicode's Default_Ignorable_Code_Point (DerivedCoreProperties.txt), but for the soft hyphen,
// which is handled apart, and the Hangul fillers, which fonts draw as blanks of their own.
bool TextSetter::defaultIgnorable(int c)
{
    return c == 0x034F || c == 0x061C || (c >= 0x17B4 && c <= 0x17B5) || (c >= 0x180B && c <= 0x180F) ||
           (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) ||
           (c >= 0xFE00 && c <= 0xFE0F) || c == 0xFEFF || (c >= 0xFFF0 && c <= 0xFFF8) ||
           (c >= 0x1BCA0 && c <= 0x1BCA3) || (c >= 0x1D173 && c <= 0x1D17A) || (c >= 0xE0000 && c <= 0xE0FFF);
}

int TextSetter::measure(const TextCharacter &c) const
{
    ProfileSpan span(PROFILE_MEASURE);
    if (c.index == 0x00AD) return 0; // a soft hyphen
    if (c.index == 0x2003) return c.style.pixels; // an em space
    return renderer->fontHandler.textWidth(c.index == 0x00A0 ? ' ' : c.index, c.style);
}

int TextSetter::draw(int x, int baseline, const TextCharacter &c, bool mirrored, bool color) const
{
    // Each character's letter-spacing follows it.
    if (c.advance >= 0) return c.advance + c.spacing;
    if (c.shaped) return renderer->drawShapedGlyphs(x, baseline + c.rise, *c.shaped, c.style, color) + c.spacing;
    if (c.shapedPart) return 0;
    int index = mirrored ? (int)hb_unicode_mirroring(hb_unicode_funcs_get_default(), c.index) : c.index;
    return renderer->drawTextCharacter(x, baseline + c.rise, index, c.style, color) + c.spacing;
}

void TextSetter::chooseFace(TextCharacter &c, const TextContext &context) const
{
    int index = c.index;
    if (index == ' ' || index == 0x00A0 || index == 0x00AD || index == 0x2003 || index == '\n' || index == '\t' ||
        defaultIgnorable(index))
        return;
    FontHandler &fonts = renderer->fontHandler;
    if (fonts.uniFontEnabled || fonts.hasTextGlyph(index, c.style)) return;
    hb_script_t script = hb_unicode_script(hb_unicode_funcs_get_default(), index);
    if (FontHandler::shapedScript(script)) return;
    uint64_t key = (uint64_t)index | (uint64_t)((c.style.family + 8) & 0x3FF) << 21 |
                   (uint64_t)((context.namedFamily + 8) & 0x3FF) << 31 | (uint64_t)((context.orthography + 1) & 0xFF) << 41 |
                   (uint64_t)(context.fontClass & 7) << 49;
    if (const int *known = fonts.faceChoices.find(key)) {
        if (*known != c.style.family) c.style.family = *known;
        return;
    }
    int chosen = c.style.family;
    FontHandler::TextStyle candidate = c.style;
    auto has = [&](int family) {
        candidate.family = family;
        return fonts.hasTextGlyph(index, candidate);
    };
    if (context.namedFamily >= 0 && context.namedFamily != c.style.family && has(context.namedFamily))
        chosen = context.namedFamily;
    else {
        // Each search gives a family's index, or -1 when none has the character.
        int family = -1;
        if (context.orthography >= 0 && Orthography::writtenIn(context.orthography, hb_script_to_iso15924_tag(script))) {
            std::vector<int> one{index};
            family = fonts.langFamily(context.orthography, one, 0, 1, context.fontClass);
        }
        if (family >= 0) chosen = family;
        else if (has(FontHandler::ICON_FAMILY)) chosen = FontHandler::ICON_FAMILY;
        else if ((family = fonts.characterFamily(index, context.fontClass)) >= 0) chosen = family;
    }
    fonts.faceChoices.put(key, chosen);
    c.style.family = chosen;
}

void TextSetter::finish(TextCharacter &c) const
{
    // A soft hyphen is a place a word may break, not drawn unless a line ends there, when a
    // hyphen is set in its place. Other default ignorable characters (Unicode's
    // Default_Ignorable_Code_Point: joiners, zero-width spaces, directional marks, variation
    // selectors, a stray byte order mark) are never drawn, and take no room.
    if (c.index == 0x00AD || defaultIgnorable(c.index)) c.advance = 0;
    // Nothing to measure where the room is set: none for those, and a tab's is its advance,
    // set by what made it. Measuring them asked a font that has no glyph for them, so the
    // fallback font, opening Unifont from the card for nothing.
    if (c.advance == 0 || c.index == '\t') {
        c.width = 0;
        return;
    }
    c.width = measure(c);
}

bool TextSetter::clusterBoundary(int a, int b)
{
    if(!complexContext(a) || !complexContext(b) || a == 0x200D || b == 0x200D) return false;
    // Not before a mark, nor after a sign that stacks the next consonant under its own
    // (Khmer's coeng, Myanmar's virama, Tai Tham's sakot), nor after a vowel written before
    // its consonant (Thai's and Lao's sara e to ai maimalai).
    switch(hb_unicode_general_category(hb_unicode_funcs_get_default(), b))
    {
    case HB_UNICODE_GENERAL_CATEGORY_NON_SPACING_MARK: case HB_UNICODE_GENERAL_CATEGORY_SPACING_MARK:
    case HB_UNICODE_GENERAL_CATEGORY_ENCLOSING_MARK:
        return false;
    default:
        break;
    }
    if(a == 0x17D2 || a == 0x1039 || a == 0x1A60) return false;
    if((a >= 0x0E40 && a <= 0x0E44) || (a >= 0x0EC0 && a <= 0x0EC4)) return false;
    return true;
}

bool TextSetter::needsShaping(const std::vector<int> &text, int from, int to)
{
    if (!BOARD_SHAPING) return false;
    hb_unicode_funcs_t *unicode = hb_unicode_funcs_get_default();
    for (int k = from; k < to; k++)
        if (FontHandler::shapedScript(hb_unicode_script(unicode, text[k]))) return true;
    return false;
}

bool TextSetter::shapeWord(const std::vector<int> &text, int from, int to, const TextContext &context, TextCharacter &first,
                           std::vector<TextCharacter> &rest) const
{
    // Only a word with a character in a script that needs shaping is shaped, and only those
    // parts of it; on a board without shaping, none (BOARD_SHAPING).
    if (!BOARD_SHAPING) return false;
    hb_unicode_funcs_t *unicode = hb_unicode_funcs_get_default();
    int n = to - from;
    std::vector<hb_script_t> scripts(n);
    bool any = false;
    for (int k = 0; k < n; k++) {
        scripts[k] = hb_unicode_script(unicode, text[from + k]);
        any |= FontHandler::shapedScript(scripts[k]);
    }
    if (!any) return false;
    // Digits and punctuation (Common) and marks (Inherited) take the script before them, or
    // at the word's start the first after them.
    hb_script_t carried = HB_SCRIPT_COMMON;
    for (int k = 0; k < n && carried == HB_SCRIPT_COMMON; k++)
        if (scripts[k] != HB_SCRIPT_COMMON && scripts[k] != HB_SCRIPT_INHERITED) carried = scripts[k];
    for (int k = 0; k < n; k++) {
        if (scripts[k] == HB_SCRIPT_COMMON || scripts[k] == HB_SCRIPT_INHERITED) scripts[k] = carried;
        else carried = scripts[k];
    }

    // The word's bidirectional levels, in the line's paragraph direction, so each run is
    // shaped in its own direction: an Arabic word's digits run left to right, and a word of
    // Devanagari in a right-to-left paragraph is shaped left to right.
    std::vector<uint8_t> levels(n, 0), classes(n);
    bool bidi = context.alwaysResolve;
    for (int k = 0; k < n; k++) {
        classes[k] = Bidi::classOf(text[from + k]);
        bidi |= Bidi::needsResolving((Bidi::Class)classes[k]);
    }
    if (bidi) {
        std::vector<uint32_t> codes(text.begin() + from, text.begin() + to);
        Bidi::resolve(reinterpret_cast<const Bidi::Class *>(classes.data()), codes.data(), n, context.base, levels.data());
    }

    // Each run of one level and script that needs shaping is shaped in a face that has its
    // characters: the style's, else a card family's (FontHandler::scriptFamily).
    FontHandler &fonts = renderer->fontHandler;
    const char *language = context.language;
    int orthography = context.orthography;
    int fontClass = context.fontClass;
    auto character = [&](int k) -> TextCharacter & { return k == 0 ? first : rest[k - 1]; };
    bool shaped = false;
    for (int a = 0; a < n;) {
        int b = a + 1;
        while (b < n && levels[b] == levels[a] && scripts[b] == scripts[a]) b++;
        int runStart = a;
        a = b;
        if (!FontHandler::shapedScript(scripts[runStart])) continue;
        FontHandler::TextStyle textStyle = character(runStart).style;
        auto has = [&](int k, const FontHandler::TextStyle &candidate) {
            return text[from + k] == 0x00A0 || fonts.hasTextGlyph(text[from + k], candidate);
        };
        auto covers = [&](const FontHandler::TextStyle &candidate) {
            for (int k = runStart; k < b; k++)
                if (!has(k, candidate)) return false;
            return true;
        };
        // The style's face; else the book's own font for this text, which the reader's font
        // replaced ("Use my font for") but which may be the only one that has its script (a
        // Hindi book's FreeSerif); else, for text in its language's script, the family chosen
        // for the language (Noto Nastaliq Urdu for Urdu, Naskh for Arabic and Persian); else
        // a card family that has the script; else the card family of the script that has the
        // most of it, shaping what it has, the rest left to the fallback font.
        bool partial = false;
        if (!covers(textStyle)) {
            FontHandler::TextStyle named = textStyle;
            named.family = context.namedFamily;
            if (context.namedFamily >= 0 && context.namedFamily != textStyle.family && covers(named)) textStyle = named;
            else {
                int family = -1;
                if (Orthography::writtenIn(orthography, hb_script_to_iso15924_tag(scripts[runStart])))
                    family = fonts.langFamily(orthography, text, from + runStart, from + b, fontClass);
                if (family < 0) family = fonts.scriptFamily(text, from + runStart, from + b, fontClass);
                if (family < 0) {
                    family = fonts.partialFamily(text, from + runStart, from + b, fontClass);
                    partial = true;
                }
                if (family < 0) continue;
                textStyle.family = family;
            }
        }
        bool realBold, realItalic;
        int scale;
        OutlineFont &face = fonts.textFace(textStyle, realBold, realItalic, scale);
        if (scale != 1 || !face.isScalable()) continue;
        for (int s = runStart; s < b;) {
            int e = s + 1;
            if (partial) {
                if (!has(s, textStyle)) { s = e; continue; }
                while (e < b && has(e, textStyle)) e++;
            } else e = b;
            auto glyphs = std::make_shared<std::vector<OutlineFont::Shaped>>();
            if (!face.shape(text, from, to, from + s, from + e, scripts[s], levels[s] & 1, language, *glyphs)) {
                s = e;
                continue;
            }
            // The run's first character carries its glyphs and width; the others take no
            // room. A joiner beginning it (no room of its own, as an ignorable) still carries it.
            for (int k = s; k < e; k++) {
                TextCharacter &c = character(k);
                c.style = textStyle;
                c.width = 0;
                c.shapedPart = true;
            }
            TextCharacter &head = character(s);
            head.shapedPart = false;
            head.advance = -1;
            head.width = renderer->shapedWidth(*glyphs, textStyle);
            head.shaped = std::move(glyphs);
            shaped = true;
            s = e;
        }
    }
    return shaped;
}

