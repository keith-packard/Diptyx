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

#include "pictureSizes.h"
#include "allocation.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <ctype.h>
#include <string.h>
#include <sys/stat.h>

static const char *TAG = "pictureSizes";
static const char FOLDER[] = "/sdcard/book_data/index";
static const char MAGIC[8] = {'D', 'X', 'P', 'I', 'C', ' ', '1', '\n'};

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static uint32_t get32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

PictureSizes &PictureSizes::shared()
{
    static PictureSizes table;
    return table;
}

bool PictureSizes::isPicture(const std::string &path)
{
    size_t dot = path.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string ext = path.substr(dot + 1);
    for (char &c : ext) c = (char)tolower((unsigned char)c);
    return ext == "jpg" || ext == "jpeg" || ext == "png";
}

uint32_t PictureSizes::hashOf(const std::string &s)
{
    uint32_t h = 2166136261u;
    for (char c : s) h = (h ^ (uint8_t)c) * 16777619u;
    return h;
}

// A path as both the manifest and a chapter may write it: its dot segments resolved and its
// percent escapes decoded, as the zip's names are matched either way (ZipFile).
std::string PictureSizes::key(const std::string &path)
{
    std::string decoded;
    for (size_t i = 0; i < path.size(); i++) {
        if (path[i] == '%' && i + 2 < path.size() && isxdigit((unsigned char)path[i + 1]) && isxdigit((unsigned char)path[i + 2])) {
            decoded += (char)strtol(path.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else decoded += path[i];
    }
    std::string out;
    size_t from = 0;
    while (from <= decoded.size()) {
        size_t slash = decoded.find('/', from);
        if (slash == std::string::npos) slash = decoded.size();
        std::string part = decoded.substr(from, slash - from);
        if (part == "..") {
            size_t last = out.find_last_of('/');
            out.erase(last == std::string::npos ? 0 : last);
        } else if (!part.empty() && part != ".") {
            if (!out.empty()) out += '/';
            out += part;
        }
        from = slash + 1;
    }
    return out;
}

std::string PictureSizes::fileName(const std::string &bookPath)
{
    char name[sizeof FOLDER + 16];
    snprintf(name, sizeof name, "%s/%08lx.pic", FOLDER, (unsigned long)hashOf(bookPath));
    return name;
}

void PictureSizes::close(bool discard)
{
    if (file) Memory::released(file, fclose);
    file = nullptr;
    if (discard && !book.empty()) remove(fileName(book).c_str());
    for (Block &b : blocks) b.at = -1;
    ready = building = false;
    count = slots = slotsAt = end = 0;
}

void PictureSizes::endMode()
{
    close(false);
    std::string().swap(book);
}

bool PictureSizes::open(const std::string &bookPath)
{
    struct stat st;
    if (stat(bookPath.c_str(), &st) != 0) {
        close(false);
        book.clear();
        return false;
    }
    // Already open for this book, as when a second reader opens it to count its pages.
    if (ready && book == bookPath) return true;
    close(false);
    book = bookPath;
    std::string name = fileName(bookPath);
    file = fopen(name.c_str(), "r+b");
    if (file) {
        uint8_t h[HEADER] = {};
        std::string kept;
        if (fread(h, 1, HEADER, file) == HEADER && memcmp(h, MAGIC, sizeof MAGIC) == 0 &&
            get32(h + 8) == (uint32_t)st.st_size && get32(h + 12) == (uint32_t)st.st_mtime &&
            pathAt(HEADER, kept) && kept == bookPath) {
            count = get32(h + 16);
            slots = get32(h + 20);
            slotsAt = get32(h + 24);
            ready = slots > 0 && (slots & (slots - 1)) == 0;
            if (ready) return true;
        }
        ESP_LOGI(TAG, "%s: measured again (its table %s)", bookPath.c_str(),
                 memcmp(h, MAGIC, sizeof MAGIC) != 0 ? "incomplete" : "of another file of the book");
        close(false);
        book = bookPath;
    }
    // Begun again: the header, its counts written once the pictures are measured, and the
    // book's path.
    mkdir("/sdcard/book_data", 0777);
    mkdir(FOLDER, 0777);
    file = fopen(name.c_str(), "w+b");
    if (!file) {
        ESP_LOGW(TAG, "%s: not made; pictures' headers are read as they are laid out", name.c_str());
        return false;
    }
    uint8_t h[HEADER] = {};
    memcpy(h, MAGIC, sizeof MAGIC);
    put32(h + 8, (uint32_t)st.st_size);
    put32(h + 12, (uint32_t)st.st_mtime);
    // The magic is written last, once the table is whole, so a table cut short is not read.
    h[0] = 0;
    if (fwrite(h, 1, HEADER, file) != HEADER || fwrite(bookPath.c_str(), 1, bookPath.size() + 1, file) != bookPath.size() + 1) {
        close(true);
        return false;
    }
    end = HEADER + (uint32_t)bookPath.size() + 1;
    building = true;
    return false;
}

void PictureSizes::add(const std::string &path)
{
    if (!building || !isPicture(path)) return;
    std::string k = key(path);
    if (fseek(file, end, SEEK_SET) != 0 || fwrite(k.c_str(), 1, k.size() + 1, file) != k.size() + 1) {
        ESP_LOGW(TAG, "%s not written", k.c_str());
        close(true);
        return;
    }
    end += (uint32_t)k.size() + 1;
    count++;
}

void PictureSizes::measure(const std::function<bool(const std::string &, int &, int &)> &readSize)
{
    if (!building) return;
    int64_t from = esp_timer_get_time();
    // Twice as many slots as pictures, at least one, so every probe ends at an empty slot.
    slots = 1;
    while (slots < 2 * count) slots <<= 1;
    slotsAt = end;
    uint8_t zero[SLOT * 8] = {};
    bool ok = fseek(file, slotsAt, SEEK_SET) == 0;
    for (uint32_t left = slots * SLOT; ok && left;) {
        uint32_t n = left < sizeof zero ? left : sizeof zero;
        ok = fwrite(zero, 1, n, file) == n;
        left -= n;
    }
    ok = ok && fflush(file) == 0;
    std::string path;
    uint32_t at = HEADER, measured = 0, unread = 0;
    // Past the book's path, each picture's in turn.
    ok = ok && pathAt(at, path);
    at += (uint32_t)path.size() + 1;
    while (ok && at < slotsAt) {
        if (!pathAt(at, path)) {
            ok = false;
            break;
        }
        int width = 0, height = 0;
        if (!readSize(path, width, height)) {
            ESP_LOGW(TAG, "%s: out of memory measuring %s; pictures' headers are read as they are laid out", book.c_str(), path.c_str());
            close(true);
            return;
        }
        if (width <= 0 || height <= 0 || width > 0xffff || height > 0xffff) {
            width = height = 0;
            unread++;
        }
        uint32_t hash = hashOf(path);
        uint8_t slot[SLOT];
        // Probed from its hash to the first empty slot, unless the manifest named it twice.
        for (uint32_t i = hash & (slots - 1);; i = (i + 1) & (slots - 1)) {
            uint32_t slotAt = slotsAt + i * SLOT;
            if (!read(slotAt, slot, SLOT)) {
                ok = false;
                break;
            }
            uint32_t there = get32(slot);
            std::string other;
            if (there && get32(slot + 4) == hash && pathAt(there, other) && other == path) break;
            if (there) continue;
            put32(slot, at);
            put32(slot + 4, hash);
            slot[8] = (uint8_t)width;
            slot[9] = (uint8_t)(width >> 8);
            slot[10] = (uint8_t)height;
            slot[11] = (uint8_t)(height >> 8);
            ok = write(slotAt, slot, SLOT);
            break;
        }
        measured++;
        at += (uint32_t)path.size() + 1;
    }
    uint8_t h[HEADER - sizeof MAGIC];
    put32(h + 8, count);
    put32(h + 12, slots);
    put32(h + 16, slotsAt);
    // The size and time, written at the opening, kept.
    // Closed once written, and opened again to be read: FatFS records a file's length in its
    // folder only as it is synced or closed, so one left open was empty after a restart.
    ok = ok && read(sizeof MAGIC, h, 8) && write(sizeof MAGIC, h, sizeof h) && write(0, MAGIC, sizeof MAGIC);
    if (ok) {
        ok = fclose(file) == 0;
        file = ok ? fopen(fileName(book).c_str(), "rb") : nullptr;
        ok = file != nullptr;
    }
    if (!ok) {
        ESP_LOGW(TAG, "%s: its pictures' table not written; their headers are read as they are laid out", book.c_str());
        close(true);
        return;
    }
    building = false;
    ready = true;
    ESP_LOGI(TAG, "%u pictures measured (%u without a size), in %lld ms", (unsigned)measured, (unsigned)unread,
             (long long)((esp_timer_get_time() - from) / 1000));
}

PictureSizes::Found PictureSizes::find(const std::string &bookPath, const std::string &path, int &width, int &height)
{
    if (!ready || bookPath != book) return NO_TABLE;
    std::string k = key(path), other;
    uint32_t hash = hashOf(k);
    uint8_t slot[SLOT];
    for (uint32_t n = 0, i = hash & (slots - 1); n < slots; n++, i = (i + 1) & (slots - 1)) {
        if (!read(slotsAt + i * SLOT, slot, SLOT)) return NO_TABLE;
        uint32_t there = get32(slot);
        if (!there) return MISSING;
        if (get32(slot + 4) != hash || !pathAt(there, other) || other != k) continue;
        width = slot[8] | slot[9] << 8;
        height = slot[10] | slot[11] << 8;
        return FOUND;
    }
    return MISSING;
}

// length bytes of the file from at, through the two blocks.
bool PictureSizes::read(uint32_t at, void *out, size_t length)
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
            if (got == 0) return false;
            if (got < BLOCK) memset(b->bytes + got, 0, BLOCK - got);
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

// Written to the file, and to the blocks holding any of it.
bool PictureSizes::write(uint32_t at, const void *data, size_t length)
{
    if (!file || fseek(file, (long)at, SEEK_SET) != 0 || fwrite(data, 1, length, file) != length) return false;
    const uint8_t *from = static_cast<const uint8_t *>(data);
    for (Block &b : blocks) {
        if (b.at < 0) continue;
        int64_t lo = at > b.at ? at : b.at, hi = at + (int64_t)length < b.at + BLOCK ? at + (int64_t)length : b.at + BLOCK;
        if (lo < hi) memcpy(b.bytes + (lo - b.at), from + (lo - at), (size_t)(hi - lo));
    }
    return true;
}

// The path ending in a null at at, a piece at a time.
bool PictureSizes::pathAt(uint32_t at, std::string &path)
{
    path.clear();
    char piece[64];
    while (read(at, piece, sizeof piece)) {
        const char *stop = static_cast<const char *>(memchr(piece, 0, sizeof piece));
        path.append(piece, stop ? stop - piece : sizeof piece);
        if (stop) return true;
        if (path.size() > 4096) return false;
        at += sizeof piece;
    }
    return false;
}
