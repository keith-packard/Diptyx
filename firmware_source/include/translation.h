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

#include <string>
#include <vector>

// The GNU gettext conventions (the gettext manual, "Preparing Program Sources"), which
// xgettext extracts (tools/update-translations: -k_ -kN_ -kC_:1c,2 -kNC_:1c,2, and
// ngettext's own 1,2):
//   _("Library")            translated here, now;
//   N_("Library")           marked only: the text stays English where it is kept (a menu
//                           item's name, which settings, the console, and the tests go by)
//                           and is translated where it is drawn, with Translation::text;
//   C_("toggle", "Off")     translated in a context (pgettext), for English that reads
//                           two ways; NC_ marks one only;
//   Translation::ngettext("%s book", "%s books", n)   the form for a count.
// Text with values is a printf-style template ("Delete %s?"; %1$s and %2$s let a
// translation reorder them), filled by Translation::format, so msgfmt -c checks that each
// translation keeps its placeholders.
#define _(msgid) Translation::text(msgid)
#define N_(msgid) (msgid)
#define C_(msgctxt, msgid) Translation::text(msgctxt, msgid)
#define NC_(msgctxt, msgid) (msgid)

// The interface in other languages, from GNU gettext PO files on the card
// (/sdcard/locale/TAG.po, edited with Poedit, Lokalize, Weblate, or any text editor), each
// read as a whole while its language is chosen. Untranslated text, and every text in
// English, the interface's own language, is shown as written.
namespace Translation {

struct Language {
    std::string tag;   // BCP 47, from the file's name (fr.po, pt_BR.po as pt-BR)
    std::string name;  // its own name, from the header's X-Language-Name, else the tag
    std::string path;
};

// The languages the card has, English first (its path empty), found once at startup.
const std::vector<Language> &languages();
void scan();
// Use a language's translations, by its tag; "" or an unknown one is English. Returns false
// when its file could not be read.
bool use(const std::string &tag);
const std::string &current();
// Whether the interface is set right to left: as its translation says (its msgid
// "default:LTR" translated "default:RTL", GTK's convention), else as its language's script.
bool rightToLeft();

// The text in the language in use, or itself when it has no translation.
const std::string &text(const std::string &english);
const char *text(const char *english);
// The same in a context (msgctxt), for English that translates two ways.
const std::string &text(const char *context, const std::string &english);
const char *text(const char *context, const char *english);
// The form for a count, by the language's plural rule (the header's Plural-Forms).
const std::string &ngettext(const std::string &singular, const std::string &plural, long n);
// Fill a template's %s (or %1$s, %2$s, ..., which a translation may reorder) and %%.
std::string format(const std::string &pattern, const std::vector<std::string> &values);

// Read a PO file's translations (for tests on the host): msgid to msgstr, msgstr[] for
// plurals joined by '\0', a context as "CONTEXT\x04MSGID"; fuzzy entries are left out.
bool readPo(const std::string &path, std::vector<std::pair<std::string, std::string>> &entries,
            std::string &header);
// Evaluate a Plural-Forms expression (C's operators on n); -1 if it is malformed.
long evaluatePlural(const std::string &expression, long n);

} // namespace Translation
