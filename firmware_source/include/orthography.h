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

typedef struct FT_FaceRec_ *FT_Face;

// The orthographies of languages, from the Unicode CLDR's exemplar characters
// (tools/lang-tables.py writes src/langTables.h): a font that has a language's letters
// supports it, as fontconfig judges, and FontHandler chooses fonts for text by its language.
namespace Orthography {

// How many languages there are, each numbered from 0; at most 128.
int count();
// The language a BCP 47 tag names (its language, with the script or region where that
// chooses the orthography: zh-Hant, zh-TW, pa-Arab), or -1 for one not known.
int find(const char *tag);
const char *tag(int language);
// Its script, as ISO 15924 names it (Arab, Deva, Jpan, Hans, ...).
const char *script(int language);
// Whether text in a script (ISO 15924, as HarfBuzz names a run's) is the language's.
bool writtenIn(int language, uint32_t script);
// Whether a face's Unicode character map has every letter of the language (a precomposed
// letter, or its decomposition).
bool covers(FT_Face face, int language);
// Identifies the tables, so what was judged by others is judged again.
const char *tableId();

} // namespace Orthography
