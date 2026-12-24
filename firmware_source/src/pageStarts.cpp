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

// A book's pages' starts (Book::Starts), held, or kept in a file on the card (startsFile.h).
#include "startsFile.h"
#include "esp_log.h"
#include <string.h>
#include <sys/stat.h>

static const char *TAG = "starts";
static const char STARTS_DIR[] = "/sdcard/book_data/starts";
static const char MAGIC[8] = {'D', 'X', 'S', 'T', 'R', 'T', '1', '\n'};
static constexpr uint32_t BLOCK = Stash::BLOCK;
static constexpr uint32_t PER_BLOCK = 42;                 // starts in a block, and chapters in an index block
static constexpr uint32_t START_BYTES = 12, ENTRY_BYTES = 12, LINK_BYTES = 8;
static constexpr uint32_t HEADER_INDEX = 28;               // where the header's index blocks begin
static constexpr uint32_t INDEX_BLOCKS = (BLOCK - HEADER_INDEX) / 4;
// 2 MB: a book's starts are about 12 bytes a page, so this holds a book of 150,000 pages,
// or cleared chapters' blocks left unused.
static constexpr uint32_t MOST_BLOCKS = 4096;

static uint32_t fnv(const void *data, size_t n, uint32_t h = 2166136261u)
{
    const unsigned char *p = static_cast<const unsigned char *>(data);
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}
static uint32_t fnv(const std::string &s, uint32_t h = 2166136261u) { return fnv(s.data(), s.size(), h); }
static uint32_t fnvInt(long long v, uint32_t h) { return fnv(&v, sizeof v, h); }

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = v, p[1] = v >> 8, p[2] = v >> 16, p[3] = v >> 24;
}
static uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

uint32_t Book::StartsFile::keyFor(const Book &book, const RenderSettings &r)
{
    uint32_t h = fnv(book.path);
    for (long long v : {(long long)r.fontSize, (long long)r.fontBold, (long long)r.marginsHorizontal,
                        (long long)r.marginsVertical, (long long)r.lineHeight, (long long)r.paragraphSpacing,
                        (long long)r.paragraphIndent, (long long)r.statusHeight, (long long)r.layout,
                        (long long)r.fontUsage, (long long)r.hyphenation, (long long)r.chapterStart,
                        (long long)r.fontPoints})
        h = fnvInt(v, h);
    h = fnv(r.fontFamily, h);
    return fnv(book.fileFingerprint, h);
}

bool Book::StartsFile::open(const std::string &bookPath, uint32_t forKey)
{
    close();
    mkdir(STARTS_DIR, 0777);
    char name[sizeof STARTS_DIR + 16];
    snprintf(name, sizeof name, "%s/%08lx", STARTS_DIR, (unsigned long)fnv(bookPath));
    if (!file.open(name, true, true)) {
        ESP_LOGW(TAG, "%s: not opened", name);
        return false;
    }
    uint8_t h[HEADER_INDEX];
    bool whole = file.size() >= BLOCK && file.read(0, h, sizeof h) && memcmp(h, MAGIC, sizeof MAGIC) == 0;
    unflushed = false;
    // Whole: its key, and flushed whole when last changed.
    if (whole && get32(h + 8) == forKey && get32(h + 12) <= MOST_BLOCKS && get32(h + 24) == 0) {
        key = forKey;
        blocks = get32(h + 12);
        chapterCount = get32(h + 16);
        freeHead = get32(h + 20);
        if (freeHead >= blocks) freeHead = 0;
        return true;
    }
    if (whole && get32(h + 24) != 0) ESP_LOGI(TAG, "%s: left changing, made afresh", name);
    key = forKey;
    clear();
    return isOpen();
}

void Book::StartsFile::close()
{
    flush();
    file.close();
    seenChapter = -1;
}

void Book::StartsFile::flush()
{
    if (!file.isOpen()) return;
    file.flush();
    if (!unflushed) return;
    unflushed = false;
    writeHeader();
    file.flush();
}

void Book::StartsFile::changing()
{
    if (unflushed || !file.isOpen()) return;
    unflushed = true;
    writeHeader();
    file.flush();
}

bool Book::StartsFile::writeHeader()
{
    uint8_t h[HEADER_INDEX];
    memcpy(h, MAGIC, sizeof MAGIC);
    put32(h + 8, key);
    put32(h + 12, blocks);
    put32(h + 16, chapterCount);
    put32(h + 20, freeHead);
    put32(h + 24, unflushed ? 1 : 0);
    return file.write(0, h, sizeof h);
}

void Book::StartsFile::clear()
{
    if (!file.isOpen()) return;
    changing();
    blocks = 1;
    chapterCount = 0;
    freeHead = 0;
    seenChapter = -1;
    uint8_t zero[BLOCK] = {};
    file.write(0, zero, BLOCK);
    writeHeader();
}

uint32_t Book::StartsFile::newBlock()
{
    changing();
    uint32_t number;
    if (freeHead) {
        // One given back, its next word the rest of the free chain.
        uint8_t n[4];
        if (!file.read(freeHead * BLOCK, n, 4)) return 0;
        number = freeHead;
        freeHead = get32(n);
        if (freeHead >= blocks) freeHead = 0;
    } else {
        if (blocks >= MOST_BLOCKS) return 0;
        number = blocks++;
    }
    Stash::Pin pin(file, number, Stash::Pin::WRITE);
    if (!pin.ok()) return 0;
    memset(pin.bytes(), 0, BLOCK);
    pin.wrote(BLOCK);
    return writeHeader() ? number : 0;
}

void Book::StartsFile::freeChain(const Entry &e)
{
    if (!e.count || !e.first || !e.last) return;
    changing();
    // The chain's last block's next word points at the free chain, which then begins with it.
    uint8_t n[4];
    put32(n, freeHead);
    if (!file.write(e.last * BLOCK, n, 4)) return;
    freeHead = e.first;
    writeHeader();
}

bool Book::StartsFile::entry(int chapter, Entry &e)
{
    e = Entry();
    if (chapter < 0 || ((uint32_t)chapter >= chapterCount && chapter != SCRATCH)) return true;
    uint32_t b = chapter / PER_BLOCK;
    if (b >= INDEX_BLOCKS) return true;
    uint8_t n[4];
    if (!file.read(HEADER_INDEX + b * 4, n, 4)) return false;
    uint32_t index = get32(n);
    if (!index) return true;
    uint8_t raw[ENTRY_BYTES];
    if (!file.read(index * BLOCK + (chapter % PER_BLOCK) * ENTRY_BYTES, raw, sizeof raw)) return false;
    e.first = get32(raw);
    e.last = get32(raw + 4);
    e.count = get32(raw + 8);
    return true;
}

bool Book::StartsFile::setEntry(int chapter, const Entry &e)
{
    if (chapter < 0) return false;
    uint32_t b = chapter / PER_BLOCK;
    if (b >= INDEX_BLOCKS) return false;
    changing();
    uint8_t n[4];
    if (!file.read(HEADER_INDEX + b * 4, n, 4)) return false;
    uint32_t index = get32(n);
    if (!index) {
        index = newBlock();
        if (!index) return false;
        put32(n, index);
        if (!file.write(HEADER_INDEX + b * 4, n, 4)) return false;
    }
    uint8_t raw[ENTRY_BYTES];
    put32(raw, e.first);
    put32(raw + 4, e.last);
    put32(raw + 8, e.count);
    if (!file.write(index * BLOCK + (chapter % PER_BLOCK) * ENTRY_BYTES, raw, sizeof raw)) return false;
    if ((uint32_t)chapter >= chapterCount && chapter != SCRATCH) {
        chapterCount = chapter + 1;
        return writeHeader();
    }
    return true;
}

size_t Book::StartsFile::count(int chapter)
{
    Entry e;
    return isOpen() && entry(chapter, e) ? e.count : 0;
}

bool Book::StartsFile::at(int chapter, int page, PageStart &out)
{
    Entry e;
    if (!isOpen() || page < 0 || !entry(chapter, e) || (uint32_t)page >= e.count) return false;
    uint32_t want = page / PER_BLOCK, index = 0, block = e.first;
    if (seenChapter == chapter && seenIndex <= want) {
        index = seenIndex;
        block = seenBlock;
    }
    for (; index < want; index++) {
        uint8_t n[4];
        if (!file.read(block * BLOCK, n, 4)) return false;
        block = get32(n);
        if (!block) return false;
    }
    seenChapter = chapter;
    seenIndex = index;
    seenBlock = block;
    uint8_t r[START_BYTES];
    if (!file.read(block * BLOCK + LINK_BYTES + (page % PER_BLOCK) * START_BYTES, r, sizeof r)) return false;
    out = PageStart();
    out.element = (int32_t)get32(r);
    out.offset = (int32_t)get32(r + 4);
    uint8_t bits = r[8];
    out.forced = bits & 1;
    out.usable = bits & 2;
    out.firstLetter = bits & 4;
    out.leadingSpace = bits & 8;
    out.bidi = bits >> 4;
    int before = (int16_t)(r[9] | r[10] << 8);
    out.paragraph = before < 0 ? -1 : out.element - before;
    return true;
}

bool Book::StartsFile::append(int chapter, const PageStart &s)
{
    Entry e;
    if (!isOpen() || !entry(chapter, e)) return false;
    changing();
    uint32_t slot = e.count % PER_BLOCK;
    if (slot == 0) {
        uint32_t block = newBlock();
        if (!block) return false;
        if (e.count == 0) e.first = block;
        else {
            uint8_t n[4];
            put32(n, block);
            if (!file.write(e.last * BLOCK, n, 4)) return false;
        }
        e.last = block;
    }
    uint8_t r[START_BYTES] = {};
    put32(r, (uint32_t)s.element);
    put32(r + 4, (uint32_t)s.offset);
    r[8] = (uint8_t)((s.forced ? 1 : 0) | (s.usable ? 2 : 0) | (s.firstLetter ? 4 : 0) | (s.leadingSpace ? 8 : 0) | (s.bidi & 15) << 4);
    int before = s.paragraph < 0 ? -1 : s.element - s.paragraph;
    r[9] = (uint8_t)before;
    r[10] = (uint8_t)(before >> 8);
    if (!file.write(e.last * BLOCK + LINK_BYTES + slot * START_BYTES, r, sizeof r)) return false;
    uint8_t held[2] = {(uint8_t)(slot + 1), 0};
    if (!file.write(e.last * BLOCK + 4, held, 2)) return false;
    e.count++;
    return setEntry(chapter, e);
}

bool Book::StartsFile::move(int from, int to)
{
    Entry e, old;
    if (!isOpen() || !entry(from, e) || !entry(to, old)) return false;
    if (seenChapter == from || seenChapter == to) seenChapter = -1;
    if (!setEntry(to, e) || !setEntry(from, Entry())) return false;
    freeChain(old);
    return true;
}

void Book::StartsFile::clear(int chapter)
{
    Entry e;
    if (!isOpen() || !entry(chapter, e) || e.count == 0) return;
    if (seenChapter == chapter) seenChapter = -1;
    if (setEntry(chapter, Entry())) freeChain(e);
}

// Held, or in the file.

Book::Starts::Starts() = default;
Book::Starts::~Starts() = default;

// A copy holds what this holds, not its file.
Book::Starts::Starts(const Starts &other) : held(other.held) {}

Book::Starts &Book::Starts::operator=(const Starts &other)
{
    if (this != &other) held = other.held;
    return *this;
}

size_t Book::Starts::chapters() const { return file ? file->chapters() : held.size(); }

size_t Book::Starts::count(int chapter) const
{
    if (file) return file->count(chapter);
    return chapter >= 0 && (size_t)chapter < held.size() ? held[chapter].size() : 0;
}

Book::PageStart Book::Starts::at(int chapter, int page) const
{
    PageStart s;
    if (file) file->at(chapter, page, s);
    else if (chapter >= 0 && (size_t)chapter < held.size() && page >= 0 && (size_t)page < held[chapter].size())
        s = held[chapter][page];
    return s;
}

void Book::Starts::assign(int chapter, const PageStart *first, size_t n)
{
    if (chapter < 0) return;
    if (file) {
        file->clear(chapter);
        for (size_t i = 0; i < n; i++)
            if (!file->append(chapter, first[i])) break;
        return;
    }
    if (held.size() <= (size_t)chapter) held.resize(chapter + 1);
    held[chapter].assign(first, first + n);
}

void Book::Starts::append(int chapter, const PageStart &start)
{
    if (chapter < 0) return;
    if (file) {
        file->append(chapter, start);
        return;
    }
    if (held.size() <= (size_t)chapter) held.resize(chapter + 1);
    held[chapter].push_back(start);
}

void Book::Starts::clear(int chapter)
{
    if (file) file->clear(chapter);
    else if (chapter >= 0 && (size_t)chapter < held.size()) ViewArray<PageStart>().swap(held[chapter]);
}

void Book::Starts::clear()
{
    if (file) file->clear();
    ViewArray<ViewArray<PageStart>>().swap(held);
}

void Book::Starts::swap(Starts &other)
{
    held.swap(other.held);
    if (file) moveHeld();
    if (other.file) other.moveHeld();
}

// What is held (a record's) moves to the file, where the file has none for its chapter.
void Book::Starts::moveHeld()
{
    for (size_t c = 0; c < held.size(); c++)
        if (!held[c].empty() && file->count((int)c) == 0)
            for (const PageStart &s : held[c])
                if (!file->append((int)c, s)) break;
    ViewArray<ViewArray<PageStart>>().swap(held);
}

bool Book::Starts::attach(const Book &book, uint32_t key)
{
    if (!file) file.reset(new (std::nothrow) StartsFile());
    if (!file || !file->open(book.path, key)) {
        file.reset();
        return false;
    }
    moveHeld();
    return true;
}

void Book::Starts::detach()
{
    if (file) file->close();
    file.reset();
}

void Book::Starts::flush() const
{
    if (file) file->flush();
}

void Book::Starts::move(int from, int to)
{
    if (file) file->move(from, to);
}
