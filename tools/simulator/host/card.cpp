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
// The simulator's card: a folder read as the firmware reads the card through FatFS, a
// folder's entries in one pass with their sizes and times. Links are followed, so a card
// can be made of links to books and fonts kept elsewhere.
#include "SDCard.h"
#include "paths.h"

#include <dirent.h>
#include <sys/stat.h>

extern "C" DIR *__real_opendir(const char *);
extern "C" int __real_stat(const char *, struct stat *);

bool SDCard::readDirectory(const std::string &path, uint32_t &cluster, std::vector<DirectoryEntry> &entries)
{
    std::string folder = Paths::map(path.c_str());
    struct stat st;
    if (__real_stat(folder.c_str(), &st) != 0) return false;
    cluster = (uint32_t)st.st_ino;
    DIR *dir = __real_opendir(folder.c_str());
    if (!dir) return false;
    entries.clear();
    while (struct dirent *entry = readdir(dir)) {
        std::string name = entry->d_name;
        if (name == "." || name == "..") continue;
        if (__real_stat((folder + "/" + name).c_str(), &st) != 0) continue;
        entries.push_back({name, S_ISDIR(st.st_mode), (uint64_t)st.st_size, st.st_mtime});
    }
    closedir(dir);
    return true;
}
