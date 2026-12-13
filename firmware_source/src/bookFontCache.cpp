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

#include "cardFs.h"
#include "bookFontCache.h"
#include "outlineFont.h"
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>
#include <algorithm>
#include <map>
#include <vector>
#include "esp_log.h"
#include "esp_vfs_fat.h"

static const char *TAG = "FONT_CACHE";
static const char CACHE_DIR[] = "/sdcard/book_data/fonts";
static const char INDEX_PATH[] = "/sdcard/book_data/fonts/cache.idx";
static const char INDEX_TEMP[] = "/sdcard/book_data/fonts/cache.idx.tmp";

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
    FILE *file = fopen(INDEX_TEMP, "w");
    if (!file) {
        ESP_LOGE(TAG, "Could not write %s", INDEX_TEMP);
        return;
    }
    bool ok = true;
    for (const auto &[key, entry] : entries)
        ok &= fprintf(file, "%s %d %lu %lu\n", key.c_str(), entry.fontClass, (unsigned long)entry.size,
                      (unsigned long)entry.used) > 0;
    ok &= fclose(file) == 0;
    unlink(INDEX_PATH);
    if (!ok || rename(INDEX_TEMP, INDEX_PATH) != 0) ESP_LOGE(TAG, "Could not write %s", INDEX_PATH);
}

// Read the index once. Fonts on the card that the index does not list, such as one whose
// writing was cut off, are removed, as are entries whose files are missing or the wrong size.
static void load()
{
    if (loaded) return;
    loaded = true;
    mkdir("/sdcard/book_data", 0777);
    mkdir(CACHE_DIR, 0777);
    FILE *file = fopen(INDEX_PATH, "r");
    if (file) {
        char key[64];
        int fontClass;
        unsigned long size, used;
        while (fscanf(file, "%63s %d %lu %lu", key, &fontClass, &size, &used) == 4) {
            entries[key] = {fontClass, size, (uint32_t)used};
            useCount = std::max(useCount, (uint32_t)used);
        }
        fclose(file);
    }
    std::vector<std::string> stray;
    if (DIR *dir = opendir(CACHE_DIR)) {
        while (struct dirent *e = readdir(dir)) {
            std::string name = e->d_name;
            if (endsWith(name, ".tmp")) stray.push_back(name);
            else if (endsWith(name, ".fnt") && !entries.count(name.substr(0, name.size() - 4))) stray.push_back(name);
        }
        closedir(dir);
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

std::string BookFontCache::find(const std::string &key, int &fontClass)
{
    load();
    auto it = entries.find(key);
    if (it == entries.end()) return "";
    std::string path = fontPath(key);
    struct stat st;
    if (stat(path.c_str(), &st) != 0) {
        // The font was removed, perhaps while the card was on a computer.
        entries.erase(it);
        save();
        return "";
    }
    it->second.used = ++useCount;
    save();
    fontClass = it->second.fontClass;
    return path;
}

std::string BookFontCache::add(const std::string &key, size_t size, const std::function<bool(FILE *)> &write,
                               int &fontClass)
{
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
    save();
    ESP_LOGI(TAG, "Cached %s (%s, %u bytes)", key.c_str(), family.c_str(), (unsigned)size);
    return path;
}

bool BookFontCache::holds(const std::string &path)
{
    return path.rfind(CACHE_DIR, 0) == 0;
}

void BookFontCache::closeFiles()
{
    OutlineFont::closeStreamFiles();
}
