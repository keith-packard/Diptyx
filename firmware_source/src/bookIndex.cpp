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

#include "bookIndex.h"
#include "allocation.h"
#include "board.h"
#include "esp_log.h"
#include <string.h>
#include <sys/stat.h>

static const char *TAG = "bookIndex";
static const char FOLDER[] = "/sdcard/book_data/index";
static const char MAGIC[8] = {'D', 'X', 'I', 'D', 'X', ' ', '1', '\n'};

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static uint32_t get32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

uint32_t BookIndex::hashOf(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

BookIndex::~BookIndex()
{
    close();
}

void BookIndex::close()
{
    if (file) Memory::released(file, fclose);
    file = nullptr;
    for (Block &b : blocks) b.at = -1;
    for (Href &h : hrefs) h.index = -1;
}

void BookIndex::begin(const std::string &bookPath, int spineCount, bool inMemory)
{
    close();
    std::vector<std::string>().swap(paths);
    std::vector<uint8_t>().swap(sides);
    std::deque<TocRecord>().swap(records);
    spines = tocs = added = 0;
    lastFound = 0;
    onCard = !BOARD_PSRAM && !inMemory && spineCount > 0;
    if (!onCard) {
        paths.reserve(spineCount);
        sides.reserve(spineCount);
        return;
    }
    mkdir("/sdcard/book_data", 0777);
    mkdir(FOLDER, 0777);
    char name[sizeof FOLDER + 16];
    snprintf(name, sizeof name, "%s/%08lx.idx", FOLDER, (unsigned long)hashOf(bookPath.c_str()));
    file = fopen(name, "w+b");
    if (!file) {
        ESP_LOGW(TAG, "%s: not made; the book's index is kept in memory", name);
        onCard = false;
        return;
    }
    // The header, and the entries zeroed, each written as its path is.
    spines = spineCount;
    uint8_t zero[64] = {};
    bool ok = fwrite(MAGIC, 1, sizeof MAGIC, file) == sizeof MAGIC && fwrite(zero, 1, HEADER - sizeof MAGIC, file) == HEADER - sizeof MAGIC;
    for (uint32_t left = (uint32_t)spineCount * ENTRY; ok && left;) {
        uint32_t n = left < sizeof zero ? left : sizeof zero;
        ok = fwrite(zero, 1, n, file) == n;
        left -= n;
    }
    end = HEADER + (uint32_t)spineCount * ENTRY;
    if (!ok) {
        ESP_LOGW(TAG, "%s: not written; the book's index is kept in memory", name);
        close();
        onCard = false;
        spines = 0;
    }
}

void BookIndex::addSpine(const char *href, uint8_t side)
{
    if (!onCard) {
        paths.emplace_back(href);
        sides.push_back(side);
        spines = (int)paths.size();
        return;
    }
    if (!file || added >= spines) return;
    size_t length = strlen(href) + 1;
    uint8_t e[ENTRY] = {};
    put32(e, end);
    put32(e + 4, hashOf(href));
    e[8] = side;
    bool ok = fseek(file, end, SEEK_SET) == 0 && fwrite(href, 1, length, file) == length &&
              fseek(file, HEADER + (long)added * ENTRY, SEEK_SET) == 0 && fwrite(e, 1, ENTRY, file) == ENTRY;
    if (!ok) ESP_LOGW(TAG, "spine item %d not written", added);
    end += length;
    added++;
    tocAt = end;
}

void BookIndex::addToc(const TocRecord &record)
{
    if (!onCard) {
        records.push_back(record);
        tocs = (int)records.size();
        return;
    }
    if (!file) return;
    uint8_t r[RECORD];
    r[0] = (uint8_t)record.chapter;
    r[1] = (uint8_t)((uint16_t)record.chapter >> 8);
    r[2] = record.depth;
    r[3] = record.anchored;
    put32(r + 4, record.anchorHash);
    uint32_t at = tocAt + (uint32_t)tocs * RECORD;
    if (fseek(file, at, SEEK_SET) != 0 || fwrite(r, 1, RECORD, file) != RECORD) return;
    // What it wrote over, in a block read before, is read again.
    for (Block &b : blocks)
        if (b.at >= 0 && at < b.at + BLOCK && at + RECORD > b.at) b.at = -1;
    tocs++;
}

void BookIndex::clearToc()
{
    if (!onCard) std::deque<TocRecord>().swap(records);
    tocs = 0;
}

void BookIndex::finish()
{
    if (!onCard || !file) return;
    spines = added;
    uint8_t h[HEADER - sizeof MAGIC] = {};
    put32(h, (uint32_t)spines);
    put32(h + 4, (uint32_t)tocs);
    put32(h + 8, tocAt);
    if (fseek(file, sizeof MAGIC, SEEK_SET) != 0 || fwrite(h, 1, sizeof h, file) != sizeof h || fflush(file) != 0)
        ESP_LOGW(TAG, "its counts not written");
}

// length bytes of the file from at, through the two blocks.
bool BookIndex::read(uint32_t at, void *out, size_t length)
{
    uint8_t *to = static_cast<uint8_t *>(out);
    while (length) {
        int64_t blockAt = at / BLOCK * (int64_t)BLOCK;
        Block *b = nullptr;
        for (Block &c : blocks)
            if (c.at == blockAt) b = &c;
        if (!b) {
            b = blocks[0].used <= blocks[1].used ? &blocks[0] : &blocks[1];
            b->at = -1;
            if (!file || fseek(file, (long)blockAt, SEEK_SET) != 0) return false;
            size_t got = fread(b->bytes, 1, BLOCK, file);
            if (got < BLOCK) memset(b->bytes + got, 0, BLOCK - got);
            if (got == 0) return false;
            b->at = blockAt;
        }
        b->used = ++uses;
        size_t offset = at - (size_t)blockAt, n = BLOCK - offset < length ? BLOCK - offset : length;
        memcpy(to, b->bytes + offset, n);
        to += n;
        at += n;
        length -= n;
    }
    return true;
}

bool BookIndex::entry(int i, uint32_t &pathAt, uint32_t &hash, uint8_t &side)
{
    uint8_t e[ENTRY];
    if (i < 0 || i >= spines || !read(HEADER + (uint32_t)i * ENTRY, e, ENTRY)) return false;
    pathAt = get32(e);
    hash = get32(e + 4);
    side = e[8];
    return true;
}

std::string BookIndex::href(int i)
{
    if (i < 0 || i >= spines) return std::string();
    if (!onCard) return paths[i];
    for (Href &h : hrefs)
        if (h.index == i) {
            h.used = ++uses;
            return h.path;
        }
    uint32_t at, hash;
    uint8_t side;
    std::string path;
    if (entry(i, at, hash, side)) {
        // Read a piece at a time to its null.
        char piece[64];
        while (read(at, piece, sizeof piece)) {
            const char *stop = static_cast<const char *>(memchr(piece, 0, sizeof piece));
            path.append(piece, stop ? stop - piece : sizeof piece);
            if (stop || path.size() > 4096) break;
            at += sizeof piece;
        }
    }
    Href *oldest = &hrefs[0];
    for (Href &h : hrefs)
        if (h.used < oldest->used) oldest = &h;
    oldest->index = i;
    oldest->used = ++uses;
    oldest->path = path;
    return path;
}

int BookIndex::side(int i)
{
    if (i < 0 || i >= spines) return 0;
    if (!onCard) return sides[i];
    uint32_t at, hash;
    uint8_t s = 0;
    return entry(i, at, hash, s) ? s : 0;
}

int BookIndex::indexOf(const std::string &path)
{
    if (spines <= 0) return -1;
    uint32_t want = onCard ? hashOf(path.c_str()) : 0;
    for (int k = 0; k < spines; k++) {
        int i = (lastFound + k) % spines;
        if (onCard) {
            uint32_t at, hash;
            uint8_t s;
            if (!entry(i, at, hash, s) || hash != want || href(i) != path) continue;
        } else if (paths[i] != path) continue;
        lastFound = i;
        return i;
    }
    return -1;
}

BookIndex::TocRecord BookIndex::toc(int i)
{
    TocRecord record = {-1, 0, 0, 0};
    if (i < 0 || i >= tocs) return record;
    if (!onCard) return records[i];
    uint8_t r[RECORD];
    if (!read(tocAt + (uint32_t)i * RECORD, r, RECORD)) return record;
    record.chapter = (int16_t)(r[0] | r[1] << 8);
    record.depth = r[2];
    record.anchored = r[3];
    record.anchorHash = get32(r + 4);
    return record;
}
