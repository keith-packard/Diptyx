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
#include <numeric>
#include <string.h>
#include <unordered_map>

namespace Catalog {

static const char MAGIC[16] = {'D', 'I', 'P', 'T', 'Y', 'X', '-', 'C', 'A', 'T', 'A', 'L', 'O', 'G', ' ', '1'};
static const uint32_t HEADER = 128, ENTRY = 40, GROUP = 12;
// Where the header holds each field.
enum : uint32_t {
    H_FIRST = 16, H_LAST = 20, H_BOOKS = 24, H_FINGERPRINT = 32, H_BOOKS_AT = 40, H_STRINGS_AT = 44,
    H_STRINGS_SIZE = 48, H_ORDERS = 52,   // per order: positions, keys, groups, group count
};
// Where an entry holds each field: the strings' offsets, then progress and flags, then the
// files' sizes and times.
enum : uint32_t { E_TITLE = 0, E_AUTHOR = 4, E_PATH = 8, E_RECORD = 12, E_STATE = 16, E_FILE = 20 };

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

bool writeRun(const std::string &path, uint32_t firstBatch, uint32_t lastBatch, uint64_t fingerprint,
              std::vector<Book> &books)
{
    const uint32_t n = (uint32_t)books.size();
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
            put32(out, p * 4, positions[o][p]);
            put32(out, n * 4 + p * 4, keyAt[positions[o][p]]);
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
        put32(header, h + 4, at + n * 4);
        put32(header, h + 8, at + n * 8);
        put32(header, h + 12, groupCounts[o]);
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
    if (file) fclose(file);
    file = nullptr;
}

bool Run::open(const std::string &name)
{
    close();
    path = name;
    file = fopen(path.c_str(), "rb");
    if (!file) return false;
    uint8_t h[HEADER];
    if (fread(h, 1, HEADER, file) != HEADER || memcmp(h, MAGIC, sizeof MAGIC) != 0) {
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
        keysAt[o] = get32(p + 4);
        groupsAt[o] = get32(p + 8);
        groupCount[o] = get32(p + 12);
    }
    return true;
}

bool Run::read(uint32_t at, void *buffer, size_t length)
{
    return file && fseek(file, at, SEEK_SET) == 0 && fread(buffer, 1, length, file) == length;
}

uint32_t Run::word(uint32_t at)
{
    uint8_t b[4];
    return read(at, b, 4) ? get32(b) : 0;
}

std::string Run::string(uint32_t offset)
{
    std::string s;
    if (!file || offset >= stringsSize || fseek(file, stringsAt + offset, SEEK_SET) != 0) return s;
    char piece[64];
    for (size_t n; (n = fread(piece, 1, sizeof piece, file)) > 0;) {
        const char *nul = (const char *)memchr(piece, 0, n);
        s.append(piece, nul ? nul - piece : n);
        if (nul) break;
    }
    return s;
}

uint32_t Run::bookAt(Order order, uint32_t position)
{
    return position < books ? word(positionsAt[order] + position * 4) : UINT32_MAX;
}

std::string Run::keyAt(Order order, uint32_t position)
{
    if (position >= books) return std::string();
    uint32_t at = word(keysAt[order] + position * 4);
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
    std::vector<uint8_t> raw(count * 4);
    if (!read(positionsAt[order] + from * 4, raw.data(), raw.size())) return false;
    std::vector<uint32_t> numbers(count);
    for (uint32_t i = 0; i < count; i++) numbers[i] = get32(&raw[i * 4]);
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
        for (uint32_t field : {E_TITLE, E_AUTHOR, E_PATH, E_RECORD}) {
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

// Within one entry's word, so a power loss leaves the old state or the new.
bool Run::setState(uint32_t number, uint16_t progress, uint16_t flags)
{
    if (number >= books) return false;
    FILE *w = fopen(path.c_str(), "r+b");
    if (!w) return false;
    uint8_t b[4] = {(uint8_t)progress, (uint8_t)(progress >> 8), (uint8_t)flags, (uint8_t)(flags >> 8)};
    bool ok = fseek(w, booksAt + number * ENTRY + E_STATE, SEEK_SET) == 0 && fwrite(b, 1, 4, w) == 4;
    ok = fclose(w) == 0 && ok;
    return ok;
}

}
