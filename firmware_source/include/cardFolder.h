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

// Caches kept as files in one folder of the card (the picture cache, the style sheets
// compiled for the card), each held within a budget of bytes.
#pragma once

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <sys/stat.h>
#include <time.h>

// Remove the oldest written of the folder's files until those left come within budget: a pass
// over the folder for each, holding nothing but the oldest found, as it runs only past the
// budget.
inline void trimCardFolder(const char *folder, uint64_t budget)
{
    for (;;) {
        DIR *dir = opendir(folder);
        if (!dir) return;
        uint64_t total = 0;
        std::string oldest;
        time_t oldestTime = 0;
        while (struct dirent *e = readdir(dir)) {
            if (e->d_name[0] == '.') continue;
            std::string path = std::string(folder) + "/" + e->d_name;
            struct stat st;
            if (stat(path.c_str(), &st) != 0) continue;
            total += st.st_size;
            if (oldest.empty() || st.st_mtime < oldestTime) {
                oldest = path;
                oldestTime = st.st_mtime;
            }
        }
        closedir(dir);
        if (total <= budget || oldest.empty()) return;
        remove(oldest.c_str());
    }
}
