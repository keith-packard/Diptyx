/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

// A book's own folder on the card (bookFolder.h).
#include "bookFolder.h"
#include "allocation.h"
#include "esp_log.h"
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

namespace BookFolder {

static const char *TAG = "bookFolder";
static const char ROOT[] = "/sdcard/book_data/compiled";
// What the folder's book.id begins with: another (DXCMP, the compiled chapters') is emptied.
static const char ID[] = "DXBOOK 1";

static uint32_t fnv(const std::string &s, uint32_t h = 2166136261u)
{
    for (unsigned char c : s) h = (h ^ c) * 16777619u;
    return h;
}

std::string folder(const std::string &bookPath)
{
    char name[sizeof ROOT + 16];
    snprintf(name, sizeof name, "%s/%08lx", ROOT, (unsigned long)fnv(bookPath));
    return name;
}

std::string pictureFile(const std::string &bookPath, const std::string &imagePath, bool alpha)
{
    char name[24];
    snprintf(name, sizeof name, "/%08lx.%s", (unsigned long)fnv(imagePath), alpha ? "alp" : "pic");
    return folder(bookPath) + name;
}

// The book whose folder prepare() last checked.
static std::string checked;

void endMode() { std::string().swap(checked); }

bool prepare(const std::string &bookPath)
{
    if (checked == bookPath) return true;
    struct stat st;
    if (stat(bookPath.c_str(), &st) != 0) return false;
    std::string dir = folder(bookPath);
    char id[64];
    snprintf(id, sizeof id, "%s %lu %lu\n", ID, (unsigned long)st.st_size, (unsigned long)st.st_mtime);
    std::string want = std::string(id) + bookPath + "\n";
    std::string idPath = dir + "/book.id";
    bool same = false;
    if (FILE *f = fopen(idPath.c_str(), "rb")) {
        char buffer[600];
        size_t n = fread(buffer, 1, sizeof buffer, f);
        Memory::released(f, fclose);
        same = n == want.size() && memcmp(buffer, want.data(), n) == 0;
    }
    if (!same) {
        ESP_LOGI(TAG, "%s: its folder made anew (%s)", bookPath.c_str(), id);
        mkdir("/sdcard/book_data", 0777);
        mkdir(ROOT, 0777);
        mkdir(dir.c_str(), 0777);
        // Each file removed with the folder read afresh, as removing while it is read can
        // find the same entries again; a file that will not go ends it.
        for (bool removed = true; removed;) {
            removed = false;
            DIR *d = opendir(dir.c_str());
            if (!d) break;
            std::string name;
            while (struct dirent *e = readdir(d))
                if (e->d_name[0] != '.') {
                    name = dir + "/" + e->d_name;
                    break;
                }
            closedir(d);
            if (!name.empty()) removed = remove(name.c_str()) == 0;
        }
        FILE *f = fopen(idPath.c_str(), "wb");
        if (!f) return false;
        bool ok = fwrite(want.data(), 1, want.size(), f) == want.size();
        Memory::released(f, fclose);
        if (!ok) return false;
    }
    // Kept until the mode ends (endMode), so in the mode's pool: made in the region of whoever
    // asked, a chapter's arena, its 32 bytes kept the arena's page from the pools once the
    // arena had ended (What If? on the X3 model, whose next chapter's arena then ran short).
    Memory::Region::Use region(Memory::modePool());
    checked = bookPath;
    return true;
}

}   // namespace BookFolder
