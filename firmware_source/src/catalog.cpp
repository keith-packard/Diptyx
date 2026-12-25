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

// The library's catalog on the card (catalog.h).
#include "catalog.h"
#include <algorithm>
#include <functional>
#include <numeric>
#include <string.h>
#include <unordered_map>

namespace Catalog {

// 4: the orders by date and by series, titles without their leading articles, and each
// book's detail.
static const char MAGIC[16] = {'D', 'I', 'P', 'T', 'Y', 'X', '-', 'C', 'A', 'T', 'A', 'L', 'O', 'G', ' ', '4'};
static const uint32_t HEADER = 160, ENTRY = 40, GROUP = 12;
// Where the header holds each field.
enum : uint32_t {
    H_FIRST = 16, H_LAST = 20, H_BOOKS = 24, H_FINGERPRINT = 32, H_BOOKS_AT = 40, H_STRINGS_AT = 44,
    H_STRINGS_SIZE = 48, H_ORDERS = 52,   // per order: positions, keys, groups, group count
};
static_assert(H_ORDERS + 16 * ORDERS <= HEADER, "the header holds every order's places");
// Where an entry holds each field: the strings' offsets, then progress and flags, then the
// files' sizes and times.
enum : uint32_t { E_TITLE = 0, E_AUTHOR = 4, E_PATH = 8, E_RECORD = 12, E_STATE = 16, E_FILE = 20, E_DETAIL = 36 };

static void put32(std::vector<uint8_t> &b, uint32_t at, uint32_t v)
{
    for (int i = 0; i < 4; i++) b[at + i] = (uint8_t)(v >> (8 * i));
}
static uint32_t get32(const uint8_t *b)
{
    return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
}

// The part of a key that names its group: up to its first NUL, or none without one.
static std::string groupPart(const std::string &key)
{
    size_t nul = key.find('\0');
    return nul == std::string::npos ? std::string() : key.substr(0, nul);
}

std::string pathKey(const std::string &path)
{
    std::string key = path;
    for (char &c : key)
        if (c == '/') c = 1;
    return key;
}

size_t stringBytes(const Book &book)
{
    size_t bytes = book.title.size() + book.author.size() + book.path.size() + book.record.size() + book.detail.size() + 5;
    for (int o = 0; o < ORDERS; o++) {
        // The path order's key is made from the path, as writeRun makes it.
        bytes += 4 + (o == PATH ? book.path.size() : book.key[o].size());
        bytes += book.groupName[o].size() + 1;
    }
    return bytes;
}

bool writeRun(const std::string &path, uint32_t firstBatch, uint32_t lastBatch, uint64_t fingerprint,
              std::vector<Book> &books)
{
    const uint32_t n = (uint32_t)books.size();
    for (Book &b : books) b.key[PATH] = pathKey(b.path);
    // The strings' block made once at its largest, as growing it by doubling asked for a block
    // larger than a page (10.5 KB for 16 books), which the X3 could not give.
    size_t stringsAtMost = 0;
    for (const Book &b : books) stringsAtMost += stringBytes(b);
    // Numbered in the author order, so a screen of it reads entries and strings that lie
    // together; the other orders are the same books in their own orders.
    auto byKey = [&](Order order) {
        std::vector<uint32_t> at(n);
        std::iota(at.begin(), at.end(), 0);
        std::stable_sort(at.begin(), at.end(), [&](uint32_t a, uint32_t b) {
            int c = books[a].key[order].compare(books[b].key[order]);
            return c != 0 ? c < 0 : books[a].path < books[b].path;
        });
        return at;
    };
    {
        std::vector<uint32_t> at = byKey(AUTHOR);
        std::vector<Book> sorted;
        sorted.reserve(n);
        for (uint32_t i : at) sorted.push_back(std::move(books[i]));
        books = std::move(sorted);
    }
    std::vector<uint32_t> positions[ORDERS];
    for (int o = 0; o < ORDERS; o++) positions[o] = byKey((Order)o);

    // The strings, each once, in the author order.
    std::vector<uint8_t> strings;
    strings.reserve(stringsAtMost);
    std::unordered_map<std::string, uint32_t> placed;
    auto place = [&](const std::string &s) {
        auto it = placed.find(s);
        if (it != placed.end()) return it->second;
        uint32_t at = (uint32_t)strings.size();
        strings.insert(strings.end(), s.begin(), s.end());
        strings.push_back(0);
        placed.emplace(s, at);
        return at;
    };
    std::vector<uint8_t> entries(n * ENTRY);
    for (uint32_t i = 0; i < n; i++) {
        const Book &b = books[i];
        uint32_t e = i * ENTRY;
        put32(entries, e + E_TITLE, place(b.title));
        put32(entries, e + E_AUTHOR, place(b.author));
        put32(entries, e + E_PATH, place(b.path));
        put32(entries, e + E_RECORD, place(b.record));
        put32(entries, e + E_DETAIL, place(b.detail));
        put32(entries, e + E_STATE, b.progress | (uint32_t)b.flags << 16);
        put32(entries, e + E_FILE, b.fileSize);
        put32(entries, e + E_FILE + 4, b.fileTime);
        put32(entries, e + E_FILE + 8, b.recordSize);
        put32(entries, e + E_FILE + 12, b.recordTime);
    }
    // Each order's positions, keys, and groups. A key holding a NUL is kept whole, so its
    // length is stored before it.
    std::vector<uint8_t> orders[ORDERS];
    uint32_t groupCounts[ORDERS] = {};
    std::vector<uint32_t> keyAt(n);
    for (int o = 0; o < ORDERS; o++) {
        for (uint32_t i = 0; i < n; i++) {
            const std::string &k = books[i].key[o];
            uint32_t at = (uint32_t)strings.size();
            uint8_t length[4] = {(uint8_t)k.size(), (uint8_t)(k.size() >> 8), (uint8_t)(k.size() >> 16), (uint8_t)(k.size() >> 24)};
            strings.insert(strings.end(), length, length + 4);
            strings.insert(strings.end(), k.begin(), k.end());
            keyAt[i] = at;
        }
        std::vector<uint8_t> &out = orders[o];
        out.resize(n * 8);
        for (uint32_t p = 0; p < n; p++) {
            put32(out, p * 8, positions[o][p]);
            put32(out, p * 8 + 4, keyAt[positions[o][p]]);
        }
        for (uint32_t p = 0; p < n;) {
            std::string g = groupPart(books[positions[o][p]].key[o]);
            uint32_t q = p + 1;
            while (q < n && groupPart(books[positions[o][q]].key[o]) == g) q++;
            if (!g.empty()) {
                size_t at = out.size();
                out.resize(at + GROUP);
                put32(out, at, p);
                put32(out, at + 4, q - p);
                put32(out, at + 8, place(books[positions[o][p]].groupName[o]));
                groupCounts[o]++;
            }
            p = q;
        }
    }

    // Laid out: the header, the entries, the strings, and the orders.
    std::vector<uint8_t> header(HEADER, 0);
    memcpy(header.data(), MAGIC, sizeof MAGIC);
    put32(header, H_FIRST, firstBatch);
    put32(header, H_LAST, lastBatch);
    put32(header, H_BOOKS, n);
    put32(header, H_FINGERPRINT, (uint32_t)fingerprint);
    put32(header, H_FINGERPRINT + 4, (uint32_t)(fingerprint >> 32));
    uint32_t at = HEADER;
    put32(header, H_BOOKS_AT, at);
    at += (uint32_t)entries.size();
    put32(header, H_STRINGS_AT, at);
    put32(header, H_STRINGS_SIZE, (uint32_t)strings.size());
    at += (uint32_t)strings.size();
    for (int o = 0; o < ORDERS; o++) {
        uint32_t h = H_ORDERS + 16 * o;
        put32(header, h, at);
        put32(header, h + 4, at + n * 8);
        put32(header, h + 8, groupCounts[o]);
        at += (uint32_t)orders[o].size();
    }

    std::string fresh = path + ".new";
    FILE *f = fopen(fresh.c_str(), "wb");
    if (!f) return false;
    bool ok = fwrite(header.data(), 1, header.size(), f) == header.size() &&
              fwrite(entries.data(), 1, entries.size(), f) == entries.size() &&
              fwrite(strings.data(), 1, strings.size(), f) == strings.size();
    for (int o = 0; o < ORDERS && ok; o++) ok = fwrite(orders[o].data(), 1, orders[o].size(), f) == orders[o].size();
    // Closing it writes it out (FatFs's f_close syncs the file), as the records' saves rely on.
    ok = fclose(f) == 0 && ok;
    if (!ok) {
        remove(fresh.c_str());
        return false;
    }
    // FAT renames onto no existing file: the old run goes first. A crash between leaves the
    // new one under its .new name, which the catalog takes on opening.
    remove(path.c_str());
    return rename(fresh.c_str(), path.c_str()) == 0;
}

Run::~Run()
{
    close();
}

void Run::close()
{
    store.close();
}

bool Run::open(const std::string &name)
{
    close();
    path = name;
    // Writable, for the books' states written in place (setState).
    if (!store.open(path, true)) return false;
    uint8_t h[HEADER];
    if (!store.read(0, h, HEADER) || memcmp(h, MAGIC, sizeof MAGIC) != 0) {
        close();
        return false;
    }
    first = get32(h + H_FIRST);
    last = get32(h + H_LAST);
    books = get32(h + H_BOOKS);
    firmware = get32(h + H_FINGERPRINT) | (uint64_t)get32(h + H_FINGERPRINT + 4) << 32;
    booksAt = get32(h + H_BOOKS_AT);
    stringsAt = get32(h + H_STRINGS_AT);
    stringsSize = get32(h + H_STRINGS_SIZE);
    for (int o = 0; o < ORDERS; o++) {
        const uint8_t *p = h + H_ORDERS + 16 * o;
        positionsAt[o] = get32(p);
        groupsAt[o] = get32(p + 4);
        groupCount[o] = get32(p + 8);
    }
    // Whole: every section within the file, as a run cut short in its writing is not.
    uint64_t end = std::max<uint64_t>((uint64_t)booksAt + (uint64_t)books * ENTRY, (uint64_t)stringsAt + stringsSize);
    for (int o = 0; o < ORDERS; o++)
        end = std::max({end, (uint64_t)positionsAt[o] + (uint64_t)books * 8, (uint64_t)groupsAt[o] + (uint64_t)groupCount[o] * GROUP});
    if (store.size() < end) {
        close();
        return false;
    }
    return true;
}

bool Run::read(uint32_t at, void *buffer, size_t length)
{
    return store.isOpen() && store.read(at, buffer, (uint32_t)length);
}

uint32_t Run::word(uint32_t at)
{
    uint8_t b[4];
    return read(at, b, 4) ? get32(b) : 0;
}

std::string Run::string(uint32_t offset)
{
    std::string s;
    if (!store.isOpen() || offset >= stringsSize) return s;
    char piece[64];
    for (uint32_t at = stringsAt + offset, end = store.size(); at < end;) {
        uint32_t n = std::min<uint32_t>(sizeof piece, end - at);
        if (!store.read(at, piece, n)) break;
        const char *nul = (const char *)memchr(piece, 0, n);
        s.append(piece, nul ? nul - piece : n);
        if (nul) break;
        at += n;
    }
    return s;
}

uint32_t Run::bookAt(Order order, uint32_t position)
{
    return position < books ? word(positionsAt[order] + position * 8) : UINT32_MAX;
}

std::string Run::keyAt(Order order, uint32_t position)
{
    if (position >= books) return std::string();
    uint32_t at = word(positionsAt[order] + position * 8 + 4);
    uint32_t length = word(stringsAt + at);
    std::string k(length, '\0');
    if (length && !read(stringsAt + at + 4, &k[0], length)) return std::string();
    return k;
}

bool Run::book(uint32_t number, Book &b)
{
    uint8_t e[ENTRY];
    if (number >= books || !read(booksAt + number * ENTRY, e, ENTRY)) return false;
    b = Book();
    b.title = string(get32(e + E_TITLE));
    b.author = string(get32(e + E_AUTHOR));
    b.path = string(get32(e + E_PATH));
    b.record = string(get32(e + E_RECORD));
    b.detail = string(get32(e + E_DETAIL));
    uint32_t state = get32(e + E_STATE);
    b.progress = (uint16_t)state;
    b.flags = (uint16_t)(state >> 16);
    b.fileSize = get32(e + E_FILE);
    b.fileTime = get32(e + E_FILE + 4);
    b.recordSize = get32(e + E_FILE + 8);
    b.recordTime = get32(e + E_FILE + 12);
    return true;
}

bool Run::listing(uint32_t number, Book &b)
{
    uint8_t e[ENTRY];
    if (number >= books || !read(booksAt + number * ENTRY, e, ENTRY)) return false;
    b = Book();
    b.title = string(get32(e + E_TITLE));
    b.path = string(get32(e + E_PATH));
    b.detail = string(get32(e + E_DETAIL));
    uint32_t state = get32(e + E_STATE);
    b.progress = (uint16_t)state;
    b.flags = (uint16_t)(state >> 16);
    return true;
}

bool Run::state(uint32_t number, Book &b)
{
    uint8_t e[ENTRY];
    if (number >= books || !read(booksAt + number * ENTRY, e, ENTRY)) return false;
    uint32_t state = get32(e + E_STATE);
    b.progress = (uint16_t)state;
    b.flags = (uint16_t)(state >> 16);
    b.fileSize = get32(e + E_FILE);
    b.fileTime = get32(e + E_FILE + 4);
    b.recordSize = get32(e + E_FILE + 8);
    b.recordTime = get32(e + E_FILE + 12);
    return true;
}

bool Run::screen(Order order, uint32_t from, uint32_t count, std::vector<Book> &out)
{
    out.clear();
    if (from >= books) return true;
    count = std::min(count, books - from);
    std::vector<uint8_t> raw(count * 8);
    if (!read(positionsAt[order] + from * 8, raw.data(), raw.size())) return false;
    std::vector<uint32_t> numbers(count);
    for (uint32_t i = 0; i < count; i++) numbers[i] = get32(&raw[i * 8]);
    // The entries: one read if their numbers run on, else one each.
    std::vector<uint8_t> entries(count * ENTRY);
    bool runOn = true;
    for (uint32_t i = 1; i < count && runOn; i++) runOn = numbers[i] == numbers[0] + i;
    if (runOn) {
        if (numbers[0] + count > books || !read(booksAt + numbers[0] * ENTRY, entries.data(), entries.size())) return false;
    } else
        for (uint32_t i = 0; i < count; i++)
            if (numbers[i] >= books || !read(booksAt + numbers[i] * ENTRY, &entries[i * ENTRY], ENTRY)) return false;
    // The strings, from one window from the lowest to past the highest; a string not ended
    // within it is read on its own.
    static const uint32_t PAST = 512, MOST = 8192;
    uint32_t low = UINT32_MAX, high = 0;
    for (uint32_t i = 0; i < count; i++)
        for (uint32_t field : {E_TITLE, E_AUTHOR, E_PATH, E_RECORD, E_DETAIL}) {
            uint32_t at = get32(&entries[i * ENTRY + field]);
            low = std::min(low, at);
            high = std::max(high, at);
        }
    std::vector<uint8_t> window;
    if (low < stringsSize) {
        uint32_t end = std::min({stringsSize, high + PAST, low + MOST});
        window.resize(end - low);
        if (!read(stringsAt + low, window.data(), window.size())) window.clear();
    }
    auto text = [&](uint32_t at) {
        if (at >= low && at < low + window.size()) {
            const uint8_t *s = &window[at - low], *end = window.data() + window.size();
            const uint8_t *nul = (const uint8_t *)memchr(s, 0, end - s);
            if (nul) return std::string((const char *)s, nul - s);
        }
        return string(at);
    };
    out.resize(count);
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = &entries[i * ENTRY];
        Book &b = out[i];
        b.title = text(get32(e + E_TITLE));
        b.author = text(get32(e + E_AUTHOR));
        b.path = text(get32(e + E_PATH));
        b.record = text(get32(e + E_RECORD));
        b.detail = text(get32(e + E_DETAIL));
        uint32_t state = get32(e + E_STATE);
        b.progress = (uint16_t)state;
        b.flags = (uint16_t)(state >> 16);
        b.fileSize = get32(e + E_FILE);
        b.fileTime = get32(e + E_FILE + 4);
        b.recordSize = get32(e + E_FILE + 8);
        b.recordTime = get32(e + E_FILE + 12);
    }
    return true;
}

uint32_t Run::lowerBound(Order order, const std::string &key)
{
    uint32_t low = 0, high = books;
    while (low < high) {
        uint32_t mid = low + (high - low) / 2;
        if (keyAt(order, mid) < key) low = mid + 1;
        else high = mid;
    }
    return low;
}

bool Run::group(Order order, uint32_t index, Group &g)
{
    uint8_t b[GROUP];
    if (index >= groupCount[order] || !read(groupsAt[order] + index * GROUP, b, GROUP)) return false;
    g.first = get32(b);
    g.count = get32(b + 4);
    g.name = string(get32(b + 8));
    return true;
}

// Within one entry's word, through its block (a sector, written whole), so a power loss leaves
// the old state or the new; flushed to FatFs, not synced: the book's record, the source of
// truth, holds the state too.
bool Run::setState(uint32_t number, uint16_t progress, uint16_t flags)
{
    if (number >= books) return false;
    uint8_t b[4] = {(uint8_t)progress, (uint8_t)(progress >> 8), (uint8_t)flags, (uint8_t)(flags >> 8)};
    return store.write(booksAt + number * ENTRY + E_STATE, b, 4) && store.flush();
}

namespace {

// A merge's new book numbers, by each run's first slot (its base) and the book's number in
// it, UINT32_MAX for a book left out: in memory up to MAP_BUDGET, else in a file, a sector's
// worth in memory at a time. The file is the device's own, never read elsewhere, so its
// words are as the processor keeps them.
class NumberMap {
public:
    ~NumberMap()
    {
        if (file) {
            fclose(file);
            remove(path.c_str());
        }
    }
    bool open(const std::string &where, uint32_t slots)
    {
        total = slots;
        if ((size_t)total * 4 <= MAP_BUDGET) {
            memory.assign(total, UINT32_MAX);
            return true;
        }
        path = where;
        file = fopen(path.c_str(), "wb+");
        if (!file) return false;
        std::fill(std::begin(piece), std::end(piece), UINT32_MAX);
        for (uint32_t done = 0; done < total; done += PIECE) {
            size_t n = std::min(PIECE, total - done);
            if (fwrite(piece, 4, n, file) != n) return false;
        }
        return true;
    }
    bool set(uint32_t slot, uint32_t value)
    {
        if (!file) return memory[slot] = value, true;
        if (!load(slot / PIECE)) return false;
        piece[slot % PIECE] = value;
        dirty = true;
        return true;
    }
    bool get(uint32_t slot, uint32_t &value)
    {
        if (!file) return value = memory[slot], true;
        if (!load(slot / PIECE)) return false;
        value = piece[slot % PIECE];
        return true;
    }

private:
    static constexpr size_t MAP_BUDGET = 4096;
    static constexpr uint32_t PIECE = 128;   // a sector of words
    bool flush()
    {
        if (!dirty) return true;
        uint32_t first = loaded * PIECE, n = std::min(PIECE, total - first);
        dirty = false;
        return fseek(file, first * 4, SEEK_SET) == 0 && fwrite(piece, 4, n, file) == n;
    }
    bool load(uint32_t index)
    {
        if (index == loaded) return true;
        if (!flush()) return false;
        uint32_t first = index * PIECE, n = std::min(PIECE, total - first);
        if (fseek(file, first * 4, SEEK_SET) != 0 || fread(piece, 4, n, file) != n) return false;
        loaded = index;
        return true;
    }
    std::vector<uint32_t> memory;
    FILE *file = nullptr;
    std::string path;
    uint32_t total = 0, loaded = UINT32_MAX;
    uint32_t piece[PIECE];
    bool dirty = false;
};

} // namespace

bool mergeRuns(const std::string &path, const std::vector<Run *> &runs, uint32_t firstBatch, uint32_t lastBatch,
               uint64_t fingerprint)
{
    const size_t k = runs.size();
    // Each run's first slot in the map, and the books kept.
    std::vector<uint32_t> base(k);
    uint32_t slots = 0, n = 0;
    Book b;
    for (size_t r = 0; r < k; r++) {
        base[r] = slots;
        slots += runs[r]->count();
        for (uint32_t i = 0; i < runs[r]->count(); i++) {
            if (!runs[r]->state(i, b)) return false;
            if (!(b.flags & REMOVED)) n++;
        }
    }
    const std::string fresh = path + ".new";
    auto orderFile = [&](char kind, int o) { return path + "." + kind + (char)('0' + o); };
    struct Cleanup {
        std::function<void()> run;
        ~Cleanup() { run(); }
    } cleanup{[&] {
        for (int o = 0; o < ORDERS; o++) {
            remove(orderFile('p', o).c_str());
            remove(orderFile('g', o).c_str());
        }
    }};
    NumberMap map;
    if (!map.open(path + ".map", slots)) return false;

    // The run written: the header and the entries left for last, the strings written as they
    // come after the entries' place, and each order's positions and groups written to files
    // of their own, copied in after the strings.
    FILE *out = fopen(fresh.c_str(), "wb");
    if (!out) return false;
    bool ok = true;
    const uint32_t stringsAt = HEADER + n * ENTRY;
    uint32_t stringsSize = 0;
    bool atStringsEnd = false;
    {
        uint8_t zero[512] = {};
        for (uint32_t left = stringsAt; left && ok;) {
            uint32_t piece = std::min<uint32_t>(left, sizeof zero);
            ok = fwrite(zero, 1, piece, out) == piece;
            left -= piece;
        }
        atStringsEnd = true;
    }
    auto putBytes = [&](const void *data, size_t length) {
        if (!atStringsEnd) ok = ok && fseek(out, stringsAt + stringsSize, SEEK_SET) == 0;
        atStringsEnd = true;
        ok = ok && fwrite(data, 1, length, out) == length;
        stringsSize += (uint32_t)length;
    };
    auto putString = [&](const std::string &s) {
        uint32_t at = stringsSize;
        putBytes(s.c_str(), s.size() + 1);
        return at;
    };
    auto putKey = [&](const std::string &key) {
        uint32_t at = stringsSize;
        uint8_t length[4];
        for (int i = 0; i < 4; i++) length[i] = (uint8_t)(key.size() >> (8 * i));
        putBytes(length, 4);
        putBytes(key.data(), key.size());
        return at;
    };
    // Entries, a few at a time, at their place before the strings.
    static const uint32_t PENDING = 16;
    std::vector<uint8_t> pending(PENDING * ENTRY);
    uint32_t pendingFirst = 0, pendingCount = 0;
    auto flushEntries = [&] {
        if (!pendingCount) return;
        ok = ok && fseek(out, HEADER + pendingFirst * ENTRY, SEEK_SET) == 0 &&
             fwrite(pending.data(), 1, pendingCount * ENTRY, out) == pendingCount * ENTRY;
        atStringsEnd = false;
        pendingFirst += pendingCount;
        pendingCount = 0;
    };

    uint32_t groupCounts[ORDERS] = {};
    // Each order, the runs merged by its keys: a cursor in each, and the group of the
    // run's it is within, whose name names the merged group it begins.
    struct Cursor {
        Run *run;
        size_t r;
        uint32_t position = 0;
        std::string key;
        uint32_t groupIndex = 0;
        Group group;
        bool hasGroup = false;
        bool inGroup() const { return hasGroup && position >= group.first && position < group.first + group.count; }
    };
    for (int o = 0; o < ORDERS && ok; o++) {
        Order order = (Order)o;
        auto groupAt = [&](Cursor &c) {
            while (!(c.hasGroup && c.position < c.group.first + c.group.count)) {
                if (c.hasGroup) c.groupIndex++;
                c.hasGroup = c.groupIndex < c.run->groups(order) && c.run->group(order, c.groupIndex, c.group);
                if (!c.hasGroup) return;
            }
        };
        std::vector<Cursor> cursors;
        for (size_t r = 0; r < k; r++)
            if (runs[r]->count()) {
                Cursor c;
                c.run = runs[r];
                c.r = r;
                c.key = runs[r]->keyAt(order, 0);
                groupAt(c);
                cursors.push_back(std::move(c));
            }
        FILE *positions = fopen(orderFile('p', o).c_str(), "wb");
        FILE *groups = fopen(orderFile('g', o).c_str(), "wb");
        ok = ok && positions && groups;
        uint32_t position = 0, groupFirst = 0, groupName = 0, authorAt = UINT32_MAX;
        std::string groupKey, author;
        bool grouping = false;
        auto closeGroup = [&] {
            if (!grouping) return;
            uint8_t g[GROUP];
            for (int i = 0; i < 4; i++) {
                g[i] = (uint8_t)(groupFirst >> (8 * i));
                g[4 + i] = (uint8_t)((position - groupFirst) >> (8 * i));
                g[8 + i] = (uint8_t)(groupName >> (8 * i));
            }
            ok = ok && fwrite(g, 1, GROUP, groups) == GROUP;
            groupCounts[o]++;
            grouping = false;
        };
        while (!cursors.empty() && ok) {
            // The least key, the earliest run's among equal ones.
            auto least = std::min_element(cursors.begin(), cursors.end(),
                                          [](const Cursor &a, const Cursor &c) { return a.key < c.key; });
            Cursor &c = *least;
            uint32_t number = c.run->bookAt(order, c.position), mapped = UINT32_MAX;
            if (order == AUTHOR) {
                // Numbered in this order, as writeRun numbers them.
                ok = c.run->book(number, b);
                if (ok && !(b.flags & REMOVED)) mapped = pendingFirst + pendingCount;
                ok = ok && map.set(base[c.r] + number, mapped);
                if (ok && mapped != UINT32_MAX) {
                    uint8_t *e = &pending[pendingCount * ENTRY];
                    auto set = [&](uint32_t field, uint32_t v) {
                        for (int i = 0; i < 4; i++) e[field + i] = (uint8_t)(v >> (8 * i));
                    };
                    set(E_TITLE, putString(b.title));
                    if (authorAt == UINT32_MAX || b.author != author) {
                        author = b.author;
                        authorAt = putString(author);
                    }
                    set(E_AUTHOR, authorAt);
                    set(E_PATH, putString(b.path));
                    set(E_RECORD, putString(b.record));
                    set(E_DETAIL, putString(b.detail));
                    set(E_STATE, b.progress | (uint32_t)b.flags << 16);
                    set(E_FILE, b.fileSize);
                    set(E_FILE + 4, b.fileTime);
                    set(E_FILE + 8, b.recordSize);
                    set(E_FILE + 12, b.recordTime);
                    if (++pendingCount == PENDING) flushEntries();
                }
            } else
                ok = ok && map.get(base[c.r] + number, mapped);
            if (ok && mapped != UINT32_MAX) {
                std::string part = groupPart(c.key);
                if (!grouping || part != groupKey) {
                    closeGroup();
                    if (!part.empty()) {
                        groupKey = part;
                        groupFirst = position;
                        groupName = putString(c.inGroup() ? c.group.name : std::string());
                        grouping = true;
                    }
                }
                uint8_t p[8];
                uint32_t keyOffset = putKey(c.key);
                for (int i = 0; i < 4; i++) {
                    p[i] = (uint8_t)(mapped >> (8 * i));
                    p[4 + i] = (uint8_t)(keyOffset >> (8 * i));
                }
                ok = ok && fwrite(p, 1, 8, positions) == 8;
                position++;
            }
            if (++c.position < c.run->count()) {
                c.key = c.run->keyAt(order, c.position);
                groupAt(c);
            } else
                cursors.erase(least);
        }
        closeGroup();
        if (order == AUTHOR) flushEntries();
        ok = ok && position == n;
        if (positions) ok = fclose(positions) == 0 && ok;
        if (groups) ok = fclose(groups) == 0 && ok;
    }

    // The orders copied in after the strings, then the header.
    std::vector<uint8_t> header(HEADER, 0);
    memcpy(header.data(), MAGIC, sizeof MAGIC);
    put32(header, H_FIRST, firstBatch);
    put32(header, H_LAST, lastBatch);
    put32(header, H_BOOKS, n);
    put32(header, H_FINGERPRINT, (uint32_t)fingerprint);
    put32(header, H_FINGERPRINT + 4, (uint32_t)(fingerprint >> 32));
    put32(header, H_BOOKS_AT, HEADER);
    put32(header, H_STRINGS_AT, stringsAt);
    put32(header, H_STRINGS_SIZE, stringsSize);
    uint32_t at = stringsAt + stringsSize;
    ok = ok && fseek(out, at, SEEK_SET) == 0;
    auto append = [&](const std::string &from, uint32_t length) {
        FILE *in = ok ? fopen(from.c_str(), "rb") : nullptr;
        ok = ok && in;
        uint8_t piece[512];
        for (uint32_t left = length; left && ok;) {
            size_t step = std::min<size_t>(left, sizeof piece);
            ok = fread(piece, 1, step, in) == step && fwrite(piece, 1, step, out) == step;
            left -= (uint32_t)step;
        }
        if (in) fclose(in);
        remove(from.c_str());
    };
    for (int o = 0; o < ORDERS; o++) {
        uint32_t h = H_ORDERS + 16 * o;
        put32(header, h, at);
        append(orderFile('p', o), n * 8);
        at += n * 8;
        put32(header, h + 4, at);
        put32(header, h + 8, groupCounts[o]);
        append(orderFile('g', o), groupCounts[o] * GROUP);
        at += groupCounts[o] * GROUP;
    }
    ok = ok && fseek(out, 0, SEEK_SET) == 0 && fwrite(header.data(), 1, HEADER, out) == HEADER;
    ok = fclose(out) == 0 && ok;
    if (!ok) {
        remove(fresh.c_str());
        return false;
    }
    remove(path.c_str());
    return rename(fresh.c_str(), path.c_str()) == 0;
}

}
