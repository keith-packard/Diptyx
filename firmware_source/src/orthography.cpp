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
#include "orthography.h"
#include "langTables.h"

#include <ctype.h>
#include <string.h>
#include <string>
#include <ft2build.h>
#include FT_FREETYPE_H

namespace Orthography {

static const int LANGUAGES = sizeof langOrthographies / sizeof langOrthographies[0];

int count()
{
    return LANGUAGES;
}

const char *tag(int language)
{
    return language >= 0 && language < LANGUAGES ? langOrthographies[language].tag : "";
}

const char *script(int language)
{
    return language >= 0 && language < LANGUAGES ? langOrthographies[language].script : "";
}

const char *tableId()
{
    return LANG_TABLE_ID;
}

static int exactly(const std::string &tag)
{
    for (int i = 0; i < LANGUAGES; i++)
        if (strcasecmp(langOrthographies[i].tag, tag.c_str()) == 0) return i;
    return -1;
}

int find(const char *bcp47)
{
    if (!bcp47 || !*bcp47) return -1;
    std::string text = bcp47;
    for (char &c : text) c = c == '_' ? '-' : (char)tolower((unsigned char)c);
    std::string language = text.substr(0, text.find('-')), script, region;
    // The subtags after the language: a script (four letters), a region (two letters or
    // three digits), and others, which do not choose an orthography here.
    for (size_t at = text.find('-'); at != std::string::npos;) {
        size_t next = text.find('-', at + 1);
        std::string subtag = text.substr(at + 1, next == std::string::npos ? std::string::npos : next - at - 1);
        if (subtag.size() == 4 && script.empty()) script = subtag;
        else if ((subtag.size() == 2 || subtag.size() == 3) && region.empty()) region = subtag;
        at = next;
    }
    // Tags retired or merged, and the orthographies a script or region chooses.
    if (language == "iw") language = "he";
    if (language == "ji") language = "yi";
    if (language == "nb" || language == "nn") language = "no";
    if (language == "zh" && (script == "hant" || (script.empty() && (region == "tw" || region == "hk" || region == "mo"))))
        return exactly("zh-Hant");
    if (language == "pa" && script == "arab") return exactly("pa-Arab");
    int found = exactly(language);
    // A script the language's orthography here is not in (Serbian in Latin letters) is not it.
    if (found >= 0 && !script.empty() && strncasecmp(langOrthographies[found].script, script.c_str(), 4) != 0 &&
        !(language == "zh" && script == "hans") && !(language == "ja" && (script == "jpan" || script == "hira" || script == "kana")))
        return -1;
    return found;
}

bool writtenIn(int language, uint32_t iso15924)
{
    if (language < 0 || language >= LANGUAGES) return false;
    char run[5] = {(char)(iso15924 >> 24), (char)(iso15924 >> 16), (char)(iso15924 >> 8), (char)iso15924, 0};
    const char *own = langOrthographies[language].script;
    if (strcmp(own, run) == 0) return true;
    // The scripts a writing system mixes: Japanese's kana and kanji, Korean's Hangul and Han.
    if (strcmp(own, "Jpan") == 0) return !strcmp(run, "Hira") || !strcmp(run, "Kana") || !strcmp(run, "Hani");
    if (strcmp(own, "Kore") == 0) return !strcmp(run, "Hang") || !strcmp(run, "Hani");
    if (strcmp(own, "Hans") == 0 || strcmp(own, "Hant") == 0) return !strcmp(run, "Hani");
    return false;
}

bool covers(FT_Face face, int language)
{
    if (!face || language < 0 || language >= LANGUAGES) return false;
    const LangOrthography &o = langOrthographies[language];
    const uint32_t *item = langLetters + o.first, *end = item + o.count;
    while (item < end) {
        uint32_t word = *item++;
        if (word & LANG_DECOMPOSED) {
            int parts = (word >> 24) & 0x7f;
            bool composed = FT_Get_Char_Index(face, word & 0xffffff) != 0, decomposed = true;
            for (int i = 0; i < parts && item < end; i++, item++) decomposed &= FT_Get_Char_Index(face, *item) != 0;
            if (!composed && !decomposed) return false;
        } else if (FT_Get_Char_Index(face, word) == 0) return false;
    }
    return true;
}

} // namespace Orthography
