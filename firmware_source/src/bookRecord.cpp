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

#include "bookRecord.h"
#include "allocation.h"
#include "bookHandler.h"
#include "spacing.h"
#include "esp_log.h"

#include <algorithm>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *TAG = "record";

static const char MAGIC[9] = {'D', 'X', 'B', 'O', 'O', 'K', ' ', '1', '\n'};
static const uint32_t FLAG_PARTIAL = 1, FLAG_FAVORITE = 2, FLAG_BAD_PARSE = 4, FLAG_SORT_READ = 8, FLAG_SERIES_READ = 16;
enum Section { STRINGS, CHAPTERS, STARTS, RESUMES, TOC, MARKS, SECTIONS };
static const size_t FIELDS = 8, SETTINGS = 14;
static const size_t SECTIONS_AT = 12 + 4 + 4 * FIELDS + 4 * SETTINGS;
static const size_t HEADER_BYTES = SECTIONS_AT + 8 * SECTIONS;
static const size_t CHAPTER_BYTES = 20, START_BYTES = 12, MARK_BYTES = 12;
// The most a string may be: a path, a title, a fingerprint.
static const size_t STRING_MOST = 4096;

std::string BookRecord::path(const std::string &folder, const std::string &fileName)
{
    return folder + "/" + fileName + ".book";
}

std::string BookRecord::jsonPath(const std::string &folder, const std::string &fileName)
{
    return folder + "/" + fileName + ".json";
}

static bool endsWith(const std::string &s, const char *end)
{
    size_t n = strlen(end);
    return s.size() > n && s.compare(s.size() - n, n, end) == 0;
}

bool BookRecord::isRecord(const std::string &file, std::string *fileName)
{
    bool book = endsWith(file, ".book"), json = endsWith(file, ".json");
    if (fileName && (book || json)) *fileName = file.substr(0, file.size() - 5);
    return book || json;
}

// ---- Writing: each piece into the file as it is made ----

namespace {
struct Out {
    FILE *f;
    bool ok = true;
    long written = 0;
    void bytes(const void *p, size_t n)
    {
        if (ok && fwrite(p, 1, n, f) != n) ok = false;
        written += (long)n;
    }
    void u8(uint8_t v) { bytes(&v, 1); }
    void u16(uint16_t v)
    {
        uint8_t b[2] = {(uint8_t)v, (uint8_t)(v >> 8)};
        bytes(b, 2);
    }
    void u32(uint32_t v)
    {
        uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
        bytes(b, 4);
    }
    void u64(uint64_t v)
    {
        u32((uint32_t)v);
        u32((uint32_t)(v >> 32));
    }
    void i32(int v) { u32((uint32_t)v); }
    void string(const std::string &s)
    {
        size_t n = std::min(s.size(), STRING_MOST);
        u16((uint16_t)n);
        bytes(s.data(), n);
    }
};

struct In {
    FILE *f;
    bool ok = true;
    void bytes(void *p, size_t n)
    {
        if (ok && fread(p, 1, n, f) != n) ok = false;
        if (!ok) memset(p, 0, n);
    }
    uint8_t u8()
    {
        uint8_t v;
        bytes(&v, 1);
        return v;
    }
    uint16_t u16()
    {
        uint8_t b[2];
        bytes(b, 2);
        return (uint16_t)(b[0] | b[1] << 8);
    }
    uint32_t u32()
    {
        uint8_t b[4];
        bytes(b, 4);
        return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
    }
    uint64_t u64()
    {
        uint64_t low = u32();
        return low | (uint64_t)u32() << 32;
    }
    int i32() { return (int)u32(); }
    std::string string()
    {
        size_t n = u16();
        if (n > STRING_MOST) {
            ok = false;
            return std::string();
        }
        std::string s(n, '\0');
        if (n) bytes(&s[0], n);
        return s;
    }
    bool seek(long at) { return ok = ok && fseek(f, at, SEEK_SET) == 0; }
};
}

bool BookRecord::write(const Book &book, const std::string &path, bool summary)
{
    std::string temp = path + ".new";
    FILE *f = fopen(temp.c_str(), "wb");
    if (!f) {
        ESP_LOGE(TAG, "%s: not written", path.c_str());
        return false;
    }
    auto unwind = Memory::onUnwind([&] { if (f) fclose(f); });
    Out out{f};
    // The header, its sections' places written once they are known.
    out.bytes(MAGIC, sizeof MAGIC);
    out.bytes("\0\0\0", 3);
    out.u32((summary ? FLAG_PARTIAL : 0) | (book.favorite ? FLAG_FAVORITE : 0) | (book.badParse ? FLAG_BAD_PARSE : 0) |
            (book.sortTitleRead ? FLAG_SORT_READ : 0) | (book.seriesRead ? FLAG_SERIES_READ : 0));
    out.i32(book.totalPageCount);
    out.i32(book.chapterCount);
    out.i32(book.currentPage);
    out.i32(book.currentPageElementIndex);
    out.i32(book.currentPageChapterIndex);
    out.i32(book.wordCount);
    out.i32(book.metadataVersion);
    uint32_t series;
    memcpy(&series, &book.seriesIndex, sizeof series);
    out.u32(series);
    const Book::RenderSettings &r = book.renderSettings;
    for (int v : {r.fontSize, r.fontBold, r.marginsHorizontal, r.marginsVertical, r.fontPoints, r.lineHeight, r.paragraphSpacing,
                  r.paragraphIndent, r.statusHeight, r.layout, r.fontUsage, r.hyphenation, r.chapterStart, SPACING_UNITS})
        out.i32(v);
    uint32_t at[SECTIONS] = {}, length[SECTIONS] = {};
    for (int s = 0; s < SECTIONS; s++) out.u64(0);

    auto begin = [&](Section s) { at[s] = (uint32_t)out.written; };
    auto end = [&](Section s) { length[s] = (uint32_t)out.written - at[s]; };
    begin(STRINGS);
    for (const std::string *s : {&book.path, &book.fileName, &book.title, &book.author, &book.sortTitle, &book.sortAuthor,
                                 &book.series, &book.parseError, &book.parseFingerprint, &book.fileFingerprint, &r.fontFamily,
                                 &book.published})
        out.string(*s);
    end(STRINGS);
    if (!summary) {
        begin(CHAPTERS);
        uint32_t firstStart = 0, firstResume = 0;
        for (size_t c = 0; c < book.chapterPageCounts.size(); c++) {
            bool estimated = c < book.chapterEstimated.size() && book.chapterEstimated[c];
            int pages = book.chapterPageCounts[c];
            out.i32(estimated ? -pages : pages);
            out.u16((uint16_t)(int16_t)(c < book.chapterSides.size() ? book.chapterSides[c] : -1));
            out.u16((uint16_t)(int16_t)(c < book.chapterLastPages.size() ? book.chapterLastPages[c] : -1));
            // Kept in their own file, the starts are not written here too: a long book's are
            // hundreds of kilobytes.
            size_t starts = book.pageStarts.kept() ? 0 : book.pageStarts.count((int)c);
            size_t resumes = c < book.resumes.size() ? book.resumes[c].size() : 0;
            out.u32(firstStart);
            out.u16((uint16_t)starts);
            out.u16((uint16_t)firstResume);
            out.u16((uint16_t)resumes);
            out.u16(0);
            firstStart += (uint32_t)starts;
            firstResume += (uint32_t)resumes;
        }
        end(CHAPTERS);
        begin(STARTS);
        for (size_t c = 0; !book.pageStarts.kept() && c < book.chapterPageCounts.size() && c < book.pageStarts.chapters(); c++)
            for (size_t p = 0; p < book.pageStarts.count((int)c); p++) {
                const Book::PageStart s = book.pageStarts.at((int)c, (int)p);
                out.i32(s.element);
                out.i32(s.offset);
                out.u8((uint8_t)((s.forced ? 1 : 0) | (s.usable ? 2 : 0) | (s.firstLetter ? 4 : 0) | (s.leadingSpace ? 8 : 0) | (s.bidi & 15) << 4));
                out.u16((uint16_t)(int16_t)(s.paragraph < 0 ? -1 : s.element - s.paragraph));
                out.u8(0);
            }
        end(STARTS);
        begin(RESUMES);
        for (size_t c = 0; c < book.chapterPageCounts.size() && c < book.resumes.size(); c++)
            for (const Book::Resume &p : book.resumes[c]) {
                out.i32(p.page);
                out.u64((uint64_t)p.offset);
                out.u64((uint64_t)p.bodyOffset);
                out.string(p.reopen);
            }
        end(RESUMES);
        begin(TOC);
        for (int page : book.tocPages) out.i32(page);
        end(TOC);
        begin(MARKS);
        for (const Book::BookMark &m : book.bookMarks) {
            out.i32(m.pageIndex);
            out.i32(m.chapterIndex);
            out.i32(m.elementIndex);
        }
        end(MARKS);
    }
    if (out.ok && fseek(f, SECTIONS_AT, SEEK_SET) == 0) {
        for (int s = 0; s < SECTIONS; s++) {
            out.u32(at[s]);
            out.u32(length[s]);
        }
    } else out.ok = false;
    bool ok = Memory::released(f, fclose) == 0 && out.ok;
    if (ok) {
        unlink(path.c_str());
        ok = rename(temp.c_str(), path.c_str()) == 0;
    }
    if (!ok) {
        ESP_LOGE(TAG, "%s: not written", path.c_str());
        unlink(temp.c_str());
    }
    return ok;
}

Book *BookRecord::read(const std::string &path)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return nullptr;
    auto unwind = Memory::onUnwind([&] { if (f) fclose(f); });
    In in{f};
    char magic[sizeof MAGIC];
    in.bytes(magic, sizeof magic);
    if (!in.ok || memcmp(magic, MAGIC, sizeof MAGIC) != 0) {
        Memory::released(f, fclose);
        return nullptr;
    }
    in.seek(12);
    uint32_t flags = in.u32();
    int fields[FIELDS - 1];
    for (int &v : fields) v = in.i32();
    uint32_t seriesBits = in.u32();
    int settings[SETTINGS];
    for (int &v : settings) v = in.i32();
    uint32_t at[SECTIONS], length[SECTIONS];
    for (int s = 0; s < SECTIONS; s++) {
        at[s] = in.u32();
        length[s] = in.u32();
    }
    in.seek(at[STRINGS]);
    std::string strings[12];
    // The publication date came after the others, so a record written before has eleven.
    for (int i = 0; i < 12; i++) {
        long here = ftell(f);
        if (i == 11 && (here < 0 || (uint32_t)(here - at[STRINGS]) >= length[STRINGS])) break;
        strings[i] = in.string();
    }
    if (!in.ok) {
        ESP_LOGW(TAG, "%s: not a whole record", path.c_str());
        Memory::released(f, fclose);
        return nullptr;
    }
    Book *book = new Book(strings[0], strings[1], strings[2], strings[3], fields[0]);
    auto unwindBook = Memory::onUnwind([&] { delete book; });
    book->sortTitle = strings[4];
    book->sortAuthor = strings[5];
    book->series = strings[6];
    book->parseError = strings[7];
    book->parseFingerprint = strings[8];
    book->fileFingerprint = strings[9];
    book->published = strings[11];
    book->partial = flags & FLAG_PARTIAL;
    book->favorite = flags & FLAG_FAVORITE;
    book->badParse = flags & FLAG_BAD_PARSE;
    book->sortTitleRead = flags & FLAG_SORT_READ;
    book->seriesRead = flags & FLAG_SERIES_READ;
    book->chapterCount = fields[1];
    book->currentPage = fields[2];
    book->currentPageElementIndex = fields[3];
    book->currentPageChapterIndex = fields[4];
    book->wordCount = fields[5];
    book->metadataVersion = fields[6];
    memcpy(&book->seriesIndex, &seriesBits, sizeof seriesBits);
    Book::RenderSettings &r = book->renderSettings;
    r.fontSize = settings[0];
    r.fontBold = settings[1];
    r.fontPoints = settings[4];
    r.statusHeight = settings[8];
    r.layout = settings[9];
    r.fontUsage = settings[10];
    r.hyphenation = settings[11];
    r.chapterStart = settings[12];
    r.fontFamily = strings[10];
    // The spacing, in its units: a record of others' is laid out again.
    if (settings[13] == SPACING_UNITS) {
        r.marginsHorizontal = settings[2];
        r.marginsVertical = settings[3];
        r.lineHeight = settings[5];
        r.paragraphSpacing = settings[6];
        r.paragraphIndent = settings[7];
    }
    if (!book->partial) {
        size_t chapters = length[CHAPTERS] / CHAPTER_BYTES;
        // A chapter's counts of page starts and resume points, read again from its entry
        // where they are needed rather than kept for every chapter (12 KB for 1,000).
        auto counts = [&](size_t c, uint16_t &starts, uint16_t &resumes) {
            long here = ftell(f);
            uint8_t b[8];
            in.seek(at[CHAPTERS] + (long)(c * CHAPTER_BYTES) + 12);
            in.bytes(b, sizeof b);
            starts = (uint16_t)(b[0] | b[1] << 8);
            resumes = (uint16_t)(b[4] | b[5] << 8);
            in.seek(here);
        };
        in.seek(at[CHAPTERS]);
        bool anyEstimated = false;
        size_t lastWithStarts = 0, lastWithResumes = 0;
        for (size_t c = 0; c < chapters && in.ok; c++) {
            int pages = in.i32();
            book->chapterPageCounts.push_back(pages < 0 ? -pages : pages);
            book->chapterEstimated.push_back(pages < 0);
            anyEstimated |= pages < 0;
            book->chapterSides.push_back((int16_t)in.u16());
            book->chapterLastPages.push_back((int16_t)in.u16());
            in.u32();   // the first start's place
            if (in.u16()) lastWithStarts = c + 1;
            in.u16();   // the first resume point's
            if (in.u16()) lastWithResumes = c + 1;
            in.u16();
        }
        if (!anyEstimated) book->chapterEstimated.clear();
        // Sides and last pages only where some chapter has one, as before.
        auto unknown = [](const BookArray<int> &v) { return std::all_of(v.begin(), v.end(), [](int x) { return x < 0; }); };
        if (unknown(book->chapterSides)) book->chapterSides.clear();
        if (unknown(book->chapterLastPages)) book->chapterLastPages.clear();
        in.seek(at[STARTS]);
        for (size_t c = 0; c < lastWithStarts && in.ok; c++) {
            uint16_t count, resumes;
            counts(c, count, resumes);
            std::vector<Book::PageStart> starts;
            starts.reserve(count);
            for (int i = 0; i < count && in.ok; i++) {
                Book::PageStart s;
                s.element = in.i32();
                s.offset = in.i32();
                uint8_t bits = in.u8();
                s.forced = bits & 1;
                s.usable = bits & 2;
                s.firstLetter = bits & 4;
                s.leadingSpace = bits & 8;
                s.bidi = bits >> 4;
                int before = (int16_t)in.u16();
                s.paragraph = before < 0 ? -1 : s.element - before;
                in.u8();
                starts.push_back(s);
            }
            if (!starts.empty()) book->pageStarts.assign((int)c, starts.data(), starts.size());
        }
        in.seek(at[RESUMES]);
        book->resumes.resize(lastWithResumes);
        for (size_t c = 0; c < lastWithResumes && in.ok; c++) {
            uint16_t starts, count;
            counts(c, starts, count);
            for (int i = 0; i < count && in.ok; i++) {
                Book::Resume p;
                p.page = in.i32();
                p.offset = (long long)in.u64();
                p.bodyOffset = (long long)in.u64();
                p.reopen = in.string();
                book->resumes[c].push_back(std::move(p));
            }
        }
        in.seek(at[TOC]);
        for (size_t i = 0; i < length[TOC] / 4 && in.ok; i++) book->tocPages.push_back(in.i32());
        in.seek(at[MARKS]);
        for (size_t i = 0; i < length[MARKS] / MARK_BYTES && in.ok; i++) {
            Book::BookMark m;
            m.pageIndex = in.i32();
            m.chapterIndex = in.i32();
            m.elementIndex = in.i32();
            book->bookMarks.push_back(m);
        }
    }
    bool ok = in.ok;
    Memory::released(f, fclose);
    if (!ok) {
        ESP_LOGW(TAG, "%s: not a whole record", path.c_str());
        delete book;
        return nullptr;
    }
    return book;
}

Book *BookRecord::readIn(const std::string &folder, const std::string &fileName)
{
    std::string own = path(folder, fileName);
    if (Book *book = read(own)) return book;
    // A record of the firmware before, as JSON: read once, and written again as its own.
    std::string json = jsonPath(folder, fileName);
    FILE *f = fopen(json.c_str(), "r");
    if (!f) return nullptr;
    auto unwind = Memory::onUnwind([&] { if (f) fclose(f); });
    struct stat st;
    std::string text;
    if (stat(json.c_str(), &st) == 0 && st.st_size > 0 && st.st_size < 4 * 1024 * 1024) {
        text.resize(st.st_size);
        if (fread(&text[0], 1, text.size(), f) != text.size()) text.clear();
    }
    Memory::released(f, fclose);
    Book *book = text.empty() ? nullptr : Book::fromJSON(text);
    if (book && write(*book, own, book->partial)) unlink(json.c_str());
    return book;
}
