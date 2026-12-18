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
#include "translation.h"
#include "orthography.h"
#include "device.h"

#include <algorithm>
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <unordered_map>
#include "esp_log.h"

namespace Translation {

[[maybe_unused]] static const char *TAG = "translation";
static const char *LOCALE_DIR = "/sdcard/locale";

static std::vector<Language> found;
static std::unordered_map<std::string, std::string> catalog;
static std::string inUse, pluralRule = "n != 1";
static int pluralForms = 2;

// --- Reading PO files ---------------------------------------------------------------------

// A quoted PO string's contents, its C escapes undone; appended to out. False if malformed.
static bool unquote(const char *p, std::string &out)
{
    while (isspace((unsigned char)*p)) p++;
    if (*p++ != '"') return false;
    for (; *p && *p != '"'; p++) {
        if (*p != '\\') { out += *p; continue; }
        switch (*++p) {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case 'a': out += '\a'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'v': out += '\v'; break;
        case '\\': case '"': case '\'': case '?': out += *p; break;
        case 'x': {
            int v = 0, digits = 0;
            while (isxdigit((unsigned char)p[1]) && digits < 2) { p++; v = v * 16 + (isdigit((unsigned char)*p) ? *p - '0' : (tolower(*p) - 'a' + 10)); digits++; }
            out += (char)v;
            break;
        }
        default:
            if (*p >= '0' && *p <= '7') {
                int v = 0, digits = 0;
                while (*p >= '0' && *p <= '7' && digits < 3) { v = v * 8 + (*p - '0'); p++; digits++; }
                p--;
                out += (char)v;
                break;
            }
            return false;
        }
    }
    return *p == '"';
}

// The text of a line, without its line end.
static bool readLine(FILE *f, std::string &line)
{
    line.clear();
    char buffer[256];
    while (fgets(buffer, sizeof buffer, f)) {
        line += buffer;
        if (!line.empty() && line.back() == '\n') break;
    }
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    return !line.empty() || !feof(f);
}

bool readPo(const std::string &path, std::vector<std::pair<std::string, std::string>> &entries, std::string &header)
{
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return false;
    entries.clear();
    header.clear();
    // The entry being read: its parts, the one a continuation line adds to, and its flags.
    std::string context, id, idPlural, line;
    std::vector<std::string> strs;
    std::string *target = nullptr;
    bool hasContext = false, hasId = false, fuzzy = false, ok = true;
    auto finish = [&]() {
        if (hasId && !strs.empty()) {
            std::string value;
            for (size_t i = 0; i < strs.size(); i++) { if (i) value += '\0'; value += strs[i]; }
            bool translated = std::any_of(strs.begin(), strs.end(), [](const std::string &s) { return !s.empty(); });
            if (id.empty() && !hasContext) header = strs[0];
            else if (translated && !fuzzy) entries.push_back({hasContext ? context + '\x04' + id : id, value});
        }
        context.clear(); id.clear(); idPlural.clear(); strs.clear();
        target = nullptr;
        hasContext = hasId = fuzzy = false;
    };
    while (ok && readLine(f, line)) {
        const char *p = line.c_str();
        while (isspace((unsigned char)*p)) p++;
        if (!*p) continue;
        // An entry is complete once it has a msgstr; a comment, msgctxt, or msgid after that
        // begins the next.
        bool complete = hasId && !strs.empty();
        if (*p == '#') {
            // Flags come before the entry they mark; obsolete entries (#~) are left out.
            if (complete) finish();
            if (p[1] == ',' && strstr(p, "fuzzy")) fuzzy = true;
            continue;
        }
        if (*p == '"') {
            ok = target && unquote(p, *target);
            continue;
        }
        if (!strncmp(p, "msgctxt", 7) && isspace((unsigned char)p[7])) {
            if (complete) finish();
            hasContext = true;
            target = &context;
            ok = unquote(p + 7, context);
        } else if (!strncmp(p, "msgid_plural", 12)) {
            target = &idPlural;
            ok = unquote(p + 12, idPlural);
        } else if (!strncmp(p, "msgid", 5) && isspace((unsigned char)p[5])) {
            if (complete) finish();
            hasId = true;
            target = &id;
            ok = unquote(p + 5, id);
        } else if (!strncmp(p, "msgstr[", 7)) {
            size_t n = strtoul(p + 7, nullptr, 10);
            const char *close = strchr(p, ']');
            if (!close || n > 16) { ok = false; break; }
            if (strs.size() <= n) strs.resize(n + 1);
            target = &strs[n];
            ok = unquote(close + 1, *target);
        } else if (!strncmp(p, "msgstr", 6) && isspace((unsigned char)p[6])) {
            strs.assign(1, "");
            target = &strs[0];
            ok = unquote(p + 6, strs[0]);
        } else ok = false;
    }
    finish();
    fclose(f);
    if (!ok) ESP_LOGW(TAG, "%s: malformed line: %s", path.c_str(), line.c_str());
    return ok;
}

// A header field's value ("Plural-Forms: nplurals=2; plural=(n != 1);").
static std::string headerField(const std::string &header, const char *name)
{
    size_t at = 0, len = strlen(name);
    while (at < header.size()) {
        size_t end = header.find('\n', at);
        if (end == std::string::npos) end = header.size();
        if (header.compare(at, len, name) == 0 && at + len < header.size() && header[at + len] == ':') {
            size_t start = at + len + 1;
            while (start < end && header[start] == ' ') start++;
            return header.substr(start, end - start);
        }
        at = end + 1;
    }
    return "";
}

// --- Plural rules ---------------------------------------------------------------------------

// A recursive descent evaluator of the C expressions Plural-Forms holds: n, numbers,
// parentheses, ! - * / % + - < <= > >= == != && || ?:, by C's precedence.
struct PluralParser {
    const char *p;
    long n;
    bool bad = false;
    void skip() { while (isspace((unsigned char)*p)) p++; }
    bool take(const char *op)
    {
        skip();
        size_t len = strlen(op);
        if (strncmp(p, op, len)) return false;
        // "<" is not the start of "<=", nor "!" of "!=", nor "&" or "|" half of a pair.
        if (len == 1 && (p[1] == '=' && strchr("<>!=", *op))) return false;
        p += len;
        return true;
    }
    long primary()
    {
        skip();
        if (take("(")) {
            long v = conditional();
            if (!take(")")) bad = true;
            return v;
        }
        if (take("!")) return !primary();
        if (take("-")) return -primary();
        if (*p == 'n') { p++; return n; }
        if (isdigit((unsigned char)*p)) return strtol(p, (char **)&p, 10);
        bad = true;
        return 0;
    }
    long multiplicative()
    {
        long v = primary();
        for (;;) {
            if (take("*")) v *= primary();
            else if (take("/")) { long d = primary(); if (!d) { bad = true; return 0; } v /= d; }
            else if (take("%")) { long d = primary(); if (!d) { bad = true; return 0; } v %= d; }
            else return v;
        }
    }
    long additive()
    {
        long v = multiplicative();
        for (;;) {
            if (take("+")) v += multiplicative();
            else if (take("-")) v -= multiplicative();
            else return v;
        }
    }
    long relational()
    {
        long v = additive();
        for (;;) {
            if (take("<=")) v = v <= additive();
            else if (take(">=")) v = v >= additive();
            else if (take("<")) v = v < additive();
            else if (take(">")) v = v > additive();
            else return v;
        }
    }
    long equality()
    {
        long v = relational();
        for (;;) {
            if (take("==")) v = v == relational();
            else if (take("!=")) v = v != relational();
            else return v;
        }
    }
    long logicalAnd()
    {
        long v = equality();
        while (take("&&")) { long w = equality(); v = v && w; }
        return v;
    }
    long logicalOr()
    {
        long v = logicalAnd();
        while (take("||")) { long w = logicalAnd(); v = v || w; }
        return v;
    }
    long conditional()
    {
        long v = logicalOr();
        if (!take("?")) return v;
        long a = conditional();
        if (!take(":")) { bad = true; return 0; }
        long b = conditional();
        return v ? a : b;
    }
};

long evaluatePlural(const std::string &expression, long n)
{
    PluralParser parser{expression.c_str(), n};
    long v = parser.conditional();
    parser.skip();
    if (*parser.p == ';') parser.p++;
    parser.skip();
    return parser.bad || *parser.p ? -1 : v;
}

// --- The languages --------------------------------------------------------------------------

void scan()
{
    found.clear();
    found.push_back({"en", "English", ""});
    // The folder read through the card layer, as the fonts and books folders are, so the
    // simulator can list the installed collections' translations with the card's own.
    std::vector<std::string> names;
    uint32_t cluster = 0;
    std::vector<SDCard::DirectoryEntry> entries;
    SDCard *card = Device::getInstance().sd;
    if (card && card->readDirectory(LOCALE_DIR, cluster, entries)) {
        for (const auto &entry : entries)
            if (!entry.directory) names.push_back(entry.name);
    } else if (DIR *dir = opendir(LOCALE_DIR)) {
        while (struct dirent *entry = readdir(dir)) names.push_back(entry->d_name);
        closedir(dir);
    }
    std::vector<Language> more;
    for (const std::string &name : names) {
        if (name.size() < 4 || name[0] == '.' || strcasecmp(name.c_str() + name.size() - 3, ".po")) continue;
        Language language;
        language.tag = name.substr(0, name.size() - 3);
        std::replace(language.tag.begin(), language.tag.end(), '_', '-');
        language.path = std::string(LOCALE_DIR) + "/" + name;
        // Only the header is wanted: it is the file's first entry.
        language.name = language.tag;
        if (FILE *f = fopen(language.path.c_str(), "r")) {
            std::string line, header;
            bool inHeader = false;
            while (readLine(f, line)) {
                if (!line.compare(0, 9, "msgstr \"\"")) { inHeader = true; continue; }
                if (inHeader && !line.empty() && line[0] == '"') { unquote(line.c_str(), header); continue; }
                if (inHeader) break;
            }
            fclose(f);
            std::string own = headerField(header, "X-Language-Name");
            if (!own.empty()) language.name = own;
        }
        more.push_back(language);
    }
    std::sort(more.begin(), more.end(), [](const Language &a, const Language &b) { return a.tag < b.tag; });
    found.insert(found.end(), more.begin(), more.end());
    ESP_LOGI(TAG, "%d languages on the card", (int)more.size());
}

const std::vector<Language> &languages()
{
    if (found.empty()) found.push_back({"en", "English", ""});
    return found;
}

bool use(const std::string &wanted)
{
    // A copy, as the tag may be current()'s, which is cleared below.
    const std::string tag = wanted;
    catalog.clear();
    pluralRule = "n != 1";
    pluralForms = 2;
    inUse.clear();
    if (tag.empty() || tag == "en") return true;
    for (const Language &language : languages()) {
        if (strcasecmp(language.tag.c_str(), tag.c_str()) || language.path.empty()) continue;
        std::vector<std::pair<std::string, std::string>> entries;
        std::string header;
        bool read = readPo(language.path, entries, header);
        catalog.reserve(entries.size());
        for (auto &entry : entries) catalog.emplace(std::move(entry.first), std::move(entry.second));
        std::string forms = headerField(header, "Plural-Forms");
        size_t np = forms.find("nplurals="), pl = forms.find("plural=", np == std::string::npos ? 0 : np + 9);
        if (np != std::string::npos && pl != std::string::npos) {
            pluralForms = atoi(forms.c_str() + np + 9);
            pluralRule = forms.substr(pl + 7);
            if (evaluatePlural(pluralRule, 1) < 0) {
                ESP_LOGW(TAG, "%s: Plural-Forms not understood: %s", language.path.c_str(), forms.c_str());
                pluralRule = "n != 1";
                pluralForms = 2;
            }
        }
        inUse = language.tag;
        ESP_LOGI(TAG, "%s: %d translations", language.tag.c_str(), (int)catalog.size());
        return read;
    }
    return false;
}

const std::string &current()
{
    static const std::string english = "en";
    return inUse.empty() ? english : inUse;
}

// TRANSLATORS: the direction of the interface. Translate this as "default:RTL" for a
// language written right to left; otherwise leave it as it is. (GTK's convention.)
static const char *const DIRECTION = N_("default:LTR");

bool rightToLeft()
{
    // As the translation says, where it says.
    auto said = catalog.find(DIRECTION);
    if (said != catalog.end()) return said->second == "default:RTL";
    // Else as the script its language is written in: the tag's script subtag (pa-Arab), else
    // the one CLDR gives the language (Orthography), else none known: left to right.
    std::string tag = current(), script;
    for (size_t at = tag.find('-'); at != std::string::npos; at = tag.find('-', at + 1)) {
        size_t next = tag.find('-', at + 1);
        std::string subtag = tag.substr(at + 1, next == std::string::npos ? std::string::npos : next - at - 1);
        if (subtag.size() == 4) script = subtag;
    }
    if (script.empty()) script = Orthography::script(Orthography::find(tag.c_str()));
    // The scripts written right to left that are in use today (Unicode's Scripts.txt, by
    // their Bidi_Class R or AL letters).
    for (const char *rtl : {"Arab", "Hebr", "Syrc", "Thaa", "Nkoo", "Adlm", "Rohg", "Samr", "Mand", "Mend", "Yezi"})
        if (strcasecmp(script.c_str(), rtl) == 0) return true;
    return false;
}

// --- Looking up -----------------------------------------------------------------------------

const std::string &text(const std::string &english)
{
    if (catalog.empty() || english.empty()) return english;
    auto found = catalog.find(english);
    return found == catalog.end() ? english : found->second;
}

const char *text(const char *english)
{
    if (catalog.empty() || !english || !*english) return english;
    auto found = catalog.find(english);
    return found == catalog.end() ? english : found->second.c_str();
}

const std::string &text(const char *context, const std::string &english)
{
    if (catalog.empty() || english.empty()) return english;
    auto found = catalog.find(std::string(context) + '\x04' + english);
    return found == catalog.end() ? english : found->second;
}

const char *text(const char *context, const char *english)
{
    if (catalog.empty() || !english || !*english) return english;
    auto found = catalog.find(std::string(context) + '\x04' + english);
    return found == catalog.end() ? english : found->second.c_str();
}

const std::string &ngettext(const std::string &singular, const std::string &pluralText, long n)
{
    if (!catalog.empty()) {
        auto found = catalog.find(singular);
        if (found != catalog.end()) {
            long form = evaluatePlural(pluralRule, n);
            // The form'th of the strings joined by '\0'; kept in a small ring, as callers
            // hold the result only while they use it.
            static std::string forms[4];
            static int next = 0;
            const std::string &all = found->second;
            size_t start = 0;
            for (long i = 0; i < form && start != std::string::npos; i++) {
                start = all.find('\0', start);
                if (start != std::string::npos) start++;
            }
            if (form >= 0 && form < pluralForms && start != std::string::npos) {
                std::string &out = forms[next];
                next = (next + 1) % 4;
                out = all.substr(start, all.find('\0', start) - start);
                if (!out.empty()) return out;
            }
        }
    }
    return n == 1 ? singular : pluralText;
}

std::string format(const std::string &pattern, const std::vector<std::string> &values)
{
    std::string out;
    size_t next = 0;
    for (size_t i = 0; i < pattern.size(); i++) {
        if (pattern[i] != '%' || i + 1 == pattern.size()) { out += pattern[i]; continue; }
        if (pattern[i + 1] == '%') { out += '%'; i++; continue; }
        size_t j = i + 1, which = next;
        // %N$s names its value.
        if (isdigit((unsigned char)pattern[j])) {
            size_t k = j, number = 0;
            while (k < pattern.size() && isdigit((unsigned char)pattern[k])) number = number * 10 + (pattern[k++] - '0');
            if (k < pattern.size() && pattern[k] == '$' && number > 0) { which = number - 1; j = k + 1; }
        }
        if (j < pattern.size() && (pattern[j] == 's' || pattern[j] == 'd')) {
            if (which < values.size()) out += values[which];
            if (which == next) next++;
            i = j;
            continue;
        }
        out += pattern[i];
    }
    return out;
}

} // namespace Translation
