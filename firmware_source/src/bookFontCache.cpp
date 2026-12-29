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

#include "cacheStats.h"
#include "cardFs.h"
#include "allocation.h"
#include "bookFontCache.h"
#include "outlineFont.h"
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>
#include <algorithm>
#include <map>
#include <set>
#include <vector>
#include "esp_log.h"
#include "esp_vfs_fat.h"

static const char *TAG = "FONT_CACHE";
static const char CACHE_DIR[] = "/sdcard/book_data/fonts";
static const char INDEX_PATH[] = "/sdcard/book_data/fonts/cache.idx";
static const char INDEX_TEMP[] = "/sdcard/book_data/fonts/cache.idx.tmp";
// Present, the cache is emptied as it is first read (forgetAtStart).
static const char FORGET_PATH[] = "/sdcard/book_data/fonts/forget";

// Each cached font's class, size, and when it was last used, as a count that grows with
// each use. The card's file times cannot serve, as the clock is not set.
struct Entry {
    int fontClass;
    size_t size;
    uint32_t used;
};
static std::map<std::string, Entry> entries;
static uint32_t useCount = 0;
static bool loaded = false;
// Uses counted since the index was last written, which closeFiles writes: a book's opening
// finds each of its fonts, and writing the index at each (a new file, renamed over the
// old) took about half a second on the card, 9 s for a book of 19 fonts. Should the
// device stop first, only the order fonts would be removed in is lost.
static bool unsaved = false;
// The fonts whose files were found since the files were last closed; a font is looked for
// only the first time.
static std::set<std::string> present;

static std::string fontPath(const std::string &key)
{
    return std::string(CACHE_DIR) + "/" + key + ".fnt";
}

static bool endsWith(const std::string &s, const char *suffix)
{
    size_t n = strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

// The index has a line for each cached font: its key, class, size, and use count. It is
// written to a temporary file and renamed into place.
static void save()
{
    unsaved = false;
    FILE *file = fopen(INDEX_TEMP, "w");
    auto unwind_file = Memory::onUnwind([&] { if (file) fclose(file); });
    if (!file) {
        ESP_LOGE(TAG, "Could not write %s", INDEX_TEMP);
        return;
    }
    bool ok = true;
    for (const auto &[key, entry] : entries)
        ok &= fprintf(file, "%s %d %lu %lu\n", key.c_str(), entry.fontClass, (unsigned long)entry.size,
                      (unsigned long)entry.used) > 0;
    ok &= Memory::released(file, fclose) == 0;
    unlink(INDEX_PATH);
    if (!ok || rename(INDEX_TEMP, INDEX_PATH) != 0) ESP_LOGE(TAG, "Could not write %s", INDEX_PATH);
}

// Read the index once. Fonts on the card that the index does not list, such as one whose
// writing was cut off, are removed, as are entries whose files are missing or the wrong size.
// The cache's files checked against the index, once a start; the index is read again after
// a mode lets it go (endMode).
static bool checked = false;
static void readIndex()
{
    FILE *file = fopen(INDEX_PATH, "r");
    auto unwind_file = Memory::onUnwind([&] { if (file) fclose(file); });
    if (!file) return;
    char key[64];
    int fontClass;
    unsigned long size, used;
    while (fscanf(file, "%63s %d %lu %lu", key, &fontClass, &size, &used) == 4) {
        entries[key] = {fontClass, size, (uint32_t)used};
        useCount = std::max(useCount, (uint32_t)used);
    }
    Memory::released(file, fclose);
}

static void load()
{
    if (loaded) return;
    loaded = true;
    if (checked) {
        readIndex();
        return;
    }
    checked = true;
    mkdir("/sdcard/book_data", 0777);
    mkdir(CACHE_DIR, 0777);
    struct stat forget;
    if (stat(FORGET_PATH, &forget) == 0) {
        // Every font then has no entry, and is removed below as a stray.
        unlink(INDEX_PATH);
        unlink(FORGET_PATH);
        ESP_LOGI(TAG, "Emptying the cache, as asked");
    }
    readIndex();
    std::vector<std::string> stray;
    if (DIR *dir = opendir(CACHE_DIR)) {
        auto unwind_dir = Memory::onUnwind([&] { if (dir) closedir(dir); });
        while (struct dirent *e = readdir(dir)) {
            std::string name = e->d_name;
            if (endsWith(name, ".tmp")) stray.push_back(name);
            else if (endsWith(name, ".fnt") && !entries.count(name.substr(0, name.size() - 4))) stray.push_back(name);
        }
        Memory::released(dir, closedir);
    }
    for (const auto &name : stray) unlink((std::string(CACHE_DIR) + "/" + name).c_str());
    bool changed = !stray.empty();
    for (auto it = entries.begin(); it != entries.end();) {
        struct stat st;
        if (stat(fontPath(it->first).c_str(), &st) != 0 || (size_t)st.st_size != it->second.size) {
            it = entries.erase(it);
            changed = true;
        }
        else ++it;
    }
    if (changed) save();
    ESP_LOGI(TAG, "%u fonts cached", (unsigned)entries.size());
}

// Books' fonts, written out whole on the card, and found there again.
static CacheStats::Counter cardFontStats("book fonts on the card");

// Without PSRAM the index is not held in memory at all: an entry for every font the card
// has cached, however many books' that is, it took 2 KB of the book's pool for a book of 15
// fonts on the X3's simulator, in a pool whose every refusal ends a spread's layout. It is
// the same file, read through for the one font looked for, and rewritten a line at a time
// when a font is added or removed. Fonts are then removed oldest added first, as no use is
// counted between: counting would write the file at every font a book opens.

// Each entry of the index, until f says to stop.
template <class F> static void eachEntry(F f)
{
    FILE *file = fopen(INDEX_PATH, "r");
    auto unwind_file = Memory::onUnwind([&] { if (file) fclose(file); });
    if (!file) return;
    char key[64];
    int fontClass;
    unsigned long size, used;
    while (fscanf(file, "%63s %d %lu %lu", key, &fontClass, &size, &used) == 4)
        if (!f(key, fontClass, size, used)) break;
    Memory::released(file, fclose);
}

// The index written again without the entry for a key, and whether that could be done.
static bool withoutEntry(const char *without)
{
    FILE *out = fopen(INDEX_TEMP, "w");
    auto unwind_out = Memory::onUnwind([&] { if (out) fclose(out); });
    if (!out) return false;
    bool ok = true;
    eachEntry([&](const char *key, int fontClass, unsigned long size, unsigned long used) {
        if (strcmp(key, without) != 0) ok &= fprintf(out, "%s %d %lu %lu\n", key, fontClass, size, used) > 0;
        return true;
    });
    ok &= Memory::released(out, fclose) == 0;
    unlink(INDEX_PATH);
    return ok && rename(INDEX_TEMP, INDEX_PATH) == 0;
}

// The folder made and, if forgetAtStart asked, emptied: once, as load does.
static void prepareOnCard()
{
    if (checked) return;
    checked = true;
    mkdir("/sdcard/book_data", 0777);
    mkdir(CACHE_DIR, 0777);
    struct stat forget;
    bool emptying = stat(FORGET_PATH, &forget) == 0;
    if (emptying) {
        unlink(INDEX_PATH);
        unlink(FORGET_PATH);
        ESP_LOGI(TAG, "Emptying the cache, as asked");
    }
    // Files a cut-off write left, and when emptying every font: each removed as it is
    // listed, the listing begun again after, as removing changes the folder under it.
    for (bool removed = true; removed;) {
        removed = false;
        DIR *dir = opendir(CACHE_DIR);
        auto unwind_dir = Memory::onUnwind([&] { if (dir) closedir(dir); });
        if (!dir) break;
        char name[96] = "";
        while (struct dirent *e = readdir(dir)) {
            size_t length = strlen(e->d_name);
            bool temp = length > 4 && strcmp(e->d_name + length - 4, ".tmp") == 0;
            bool font = length > 4 && strcmp(e->d_name + length - 4, ".fnt") == 0;
            if ((temp || (emptying && font)) && length < sizeof name) {
                memcpy(name, e->d_name, length + 1);
                break;
            }
        }
        Memory::released(dir, closedir);
        if (name[0]) {
            char path[sizeof CACHE_DIR + sizeof name + 1];
            snprintf(path, sizeof path, "%s/%s", CACHE_DIR, name);
            removed = unlink(path) == 0;
        }
    }
}

static std::string findOnCard(const std::string &key, int &fontClass)
{
    prepareOnCard();
    bool found = false;
    unsigned long kept = 0;
    eachEntry([&](const char *entry, int entryClass, unsigned long size, unsigned long) {
        if (key != entry) return true;
        found = true;
        fontClass = entryClass;
        kept = size;
        return false;
    });
    if (!found) {
        cardFontStats.miss();
        return "";
    }
    std::string path = fontPath(key);
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || (unsigned long)st.st_size != kept) {
        withoutEntry(key.c_str());
        cardFontStats.miss();
        return "";
    }
    cardFontStats.hit();
    return path;
}

static std::string addOnCard(const std::string &key, size_t size, const std::function<bool(FILE *)> &write, int &fontClass)
{
    prepareOnCard();
    uint64_t total = 0, available = 0;
    if (esp_vfs_fat_info(CardFs::UNDER, &total, &available) != ESP_OK) return "";
    // The cache may hold a tenth of the card, and may not fill the card past nine tenths.
    for (;;) {
        uint64_t used = 0;
        unsigned long newest = 0, oldest = ~0ul;
        char oldestKey[64] = "";
        unsigned long oldestSize = 0;
        eachEntry([&](const char *entry, int, unsigned long entrySize, unsigned long entryUsed) {
            if (key == entry) return true;   // replaced, below
            used += entrySize;
            newest = std::max(newest, entryUsed);
            if (entryUsed < oldest) {
                oldest = entryUsed;
                oldestSize = entrySize;
                snprintf(oldestKey, sizeof oldestKey, "%s", entry);
            }
            return true;
        });
        uint64_t tenth = total / 10;
        uint64_t room = used + available > tenth ? used + available - tenth : 0;
        if (used + size <= std::min(tenth, room)) {
            useCount = std::max(useCount, (uint32_t)newest);
            break;
        }
        if (!oldestKey[0]) {
            ESP_LOGW(TAG, "A font of %u bytes does not fit in the cache", (unsigned)size);
            return "";
        }
        ESP_LOGI(TAG, "Removing %s to make room", oldestKey);
        unlink(fontPath(oldestKey).c_str());
        if (!withoutEntry(oldestKey)) return "";
        available += oldestSize;
    }

    std::string temp = std::string(CACHE_DIR) + "/" + key + ".tmp";
    FILE *file = fopen(temp.c_str(), "wb");
    bool ok = file != nullptr;
    if (file) {
        ok = write(file);
        ok &= fclose(file) == 0;
    }
    std::string family, style;
    bool bold, italic, setsText;
    std::vector<int> strikes;
    if (ok) ok = OutlineFont::describe(temp, family, style, bold, italic, setsText, strikes, fontClass);
    std::string path = fontPath(key);
    if (ok) {
        unlink(path.c_str());
        ok = rename(temp.c_str(), path.c_str()) == 0;
    }
    // Its entry last, any it had before taken out: a font with no entry is found again
    // by none, and written over when next added.
    if (ok) ok = withoutEntry(key.c_str()) || access(INDEX_PATH, F_OK) != 0;
    if (ok) {
        FILE *index = fopen(INDEX_PATH, "a");
        ok = index != nullptr;
        if (index) {
            ok = fprintf(index, "%s %d %lu %lu\n", key.c_str(), fontClass, (unsigned long)size, (unsigned long)++useCount) > 0;
            ok &= fclose(index) == 0;
        }
    }
    if (!ok) {
        ESP_LOGW(TAG, "Could not cache a font of %u bytes", (unsigned)size);
        unlink(temp.c_str());
        return "";
    }
    ESP_LOGI(TAG, "Cached %s (%s, %u bytes)", key.c_str(), family.c_str(), (unsigned)size);
    return path;
}

std::string BookFontCache::find(const std::string &key, int &fontClass)
{
    if (!BOARD_PSRAM) return findOnCard(key, fontClass);
    load();
    auto it = entries.find(key);
    if (it == entries.end()) {
        cardFontStats.miss();
        return "";
    }
    std::string path = fontPath(key);
    struct stat st;
    if (!present.count(key)) {
        if (stat(path.c_str(), &st) != 0) {
            // The font was removed, perhaps while the card was on a computer.
            entries.erase(it);
            save();
            cardFontStats.miss();
            return "";
        }
        present.insert(key);
    }
    cardFontStats.hit();
    it->second.used = ++useCount;
    unsaved = true;
    fontClass = it->second.fontClass;
    return path;
}

std::string BookFontCache::add(const std::string &key, size_t size, const std::function<bool(FILE *)> &write,
                               int &fontClass)
{
    if (!BOARD_PSRAM) return addOnCard(key, size, write, fontClass);
    load();
    uint64_t total = 0, available = 0;
    if (esp_vfs_fat_info(CardFs::UNDER, &total, &available) != ESP_OK) return "";
    uint64_t used = 0;
    for (const auto &[k, entry] : entries) used += entry.size;
    // The cache may hold a tenth of the card, and may not fill the card past nine tenths.
    auto limit = [&]() {
        uint64_t tenth = total / 10;
        uint64_t room = used + available > tenth ? used + available - tenth : 0;
        return std::min(tenth, room);
    };
    bool evicted = false;
    while (used + size > limit() && !entries.empty()) {
        auto oldest = std::min_element(entries.begin(), entries.end(),
                                       [](const auto &a, const auto &b) { return a.second.used < b.second.used; });
        ESP_LOGI(TAG, "Removing %s to make room", oldest->first.c_str());
        unlink(fontPath(oldest->first).c_str());
        used -= oldest->second.size;
        available += oldest->second.size;
        entries.erase(oldest);
        evicted = true;
    }
    if (used + size > limit()) {
        ESP_LOGW(TAG, "A font of %u bytes does not fit in the cache", (unsigned)size);
        if (evicted) save();
        return "";
    }

    std::string temp = std::string(CACHE_DIR) + "/" + key + ".tmp";
    FILE *file = fopen(temp.c_str(), "wb");
    bool ok = file != nullptr;
    if (file) {
        ok = write(file);
        ok &= fclose(file) == 0;
    }
    std::string family, style;
    bool bold, italic, setsText;
    std::vector<int> strikes;
    if (ok) ok = OutlineFont::describe(temp, family, style, bold, italic, setsText, strikes, fontClass);
    std::string path = fontPath(key);
    if (ok) {
        unlink(path.c_str());
        ok = rename(temp.c_str(), path.c_str()) == 0;
    }
    if (!ok) {
        ESP_LOGW(TAG, "Could not cache a font of %u bytes", (unsigned)size);
        unlink(temp.c_str());
        if (evicted) save();
        return "";
    }
    entries[key] = {fontClass, size, ++useCount};
    present.insert(key);
    save();
    ESP_LOGI(TAG, "Cached %s (%s, %u bytes)", key.c_str(), family.c_str(), (unsigned)size);
    return path;
}

void BookFontCache::emptyIfAsked()
{
    struct stat st;
    if (stat(FORGET_PATH, &st) != 0) return;
    if (BOARD_PSRAM) load();
    else prepareOnCard();
}

void BookFontCache::forgetAtStart()
{
    mkdir("/sdcard/book_data", 0777);
    mkdir(CACHE_DIR, 0777);
    if (FILE *file = fopen(FORGET_PATH, "w")) fclose(file);
}

bool BookFontCache::holds(const std::string &path)
{
    return path.rfind(CACHE_DIR, 0) == 0;
}

void BookFontCache::closeFiles()
{
    OutlineFont::closeStreamFiles();
    present.clear();   // the card may go to a computer
    if (unsaved) save();
}

void BookFontCache::endMode()
{
    closeFiles();
    entries.clear();
    loaded = false;
}
