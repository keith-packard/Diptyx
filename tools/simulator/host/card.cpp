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
#include "systemFonts.h"
#include "cardModel.h"
#include "clock.h"
#include "sim.h"

#include <dirent.h>
#include <set>
#include <sys/stat.h>

extern "C" DIR *__real_opendir(const char *);

bool SDCard::readDirectory(const std::string &path, uint32_t &cluster, std::vector<DirectoryEntry> &entries)
{
    bool fonts = path == "/sdcard/fonts";
    entries.clear();
    cluster = 0;
    std::set<std::string> seen;
    bool any = false;
    struct stat st;
    // The card's own folder, then the installed collections' (Paths::sharedFolder), each name
    // the first one's.
    auto list = [&](const std::string &folder) {
        if (folder.empty() || hostStat(folder.c_str(), &st) != 0) return;
        // The C library's own 32 KB buffer for a folder is the host's; FatFS reads a folder
        // through a buffer the device already holds.
        DIR *dir;
        {
            Sim::HostMemory host;
            dir = __real_opendir(folder.c_str());
        }
        if (!dir) return;
        if (!any) cluster = (uint32_t)st.st_ino;
        any = true;
        while (struct dirent *entry = readdir(dir)) {
            std::string name = entry->d_name;
            if (name == "." || name == ".." || seen.count(name)) continue;
            if (hostStat((folder + "/" + name).c_str(), &st) != 0) continue;
            seen.insert(name);
            entries.push_back({name, S_ISDIR(st.st_mode), (uint64_t)st.st_size, st.st_mtime});
        }
        closedir(dir);
    };
    {
        Clock::Uncounted host;   // the card's cost is the model's, below
        list(Paths::mapWrite(path.c_str()));
        list(Paths::sharedFolder(path.c_str()));
    }
    // The device lists the folder once through FatFS, an entry at a time.
    CardModel::folder(entries.size());
    // The fonts folder is there whether the card has one or not, with the computer's fonts,
    // those of names it lacks.
    if (!any && !fonts) return false;
    if (fonts)
        for (const auto &[name, file] : SystemFonts::all())
            if (!seen.count(name) && hostStat(file.c_str(), &st) == 0)
                entries.push_back({name, false, (uint64_t)st.st_size, st.st_mtime});
    return true;
}

// As above, keeping only the window (SDCard::keepInWindow), which keeps a name once, as the
// card's own folder comes first; so no set of the names seen is needed.
bool SDCard::readDirectory(const std::string &path, uint32_t &cluster, const std::string &after, size_t most,
                           std::vector<DirectoryEntry> &entries)
{
    bool fonts = path == "/sdcard/fonts";
    entries.clear();
    entries.reserve(most + 1);
    cluster = 0;
    bool any = false;
    size_t read = 0;
    struct stat st;
    auto take = [&](std::string &&name, bool directory, uint64_t size, time_t modified) {
        read++;
        if (!after.empty() && !(after < name)) return;
        keepInWindow(entries, most, {std::move(name), directory, size, modified});
    };
    auto list = [&](const std::string &folder) {
        if (folder.empty() || hostStat(folder.c_str(), &st) != 0) return;
        DIR *dir;
        {
            Sim::HostMemory host;
            dir = __real_opendir(folder.c_str());
        }
        if (!dir) return;
        if (!any) cluster = (uint32_t)st.st_ino;
        any = true;
        while (struct dirent *entry = readdir(dir)) {
            std::string name = entry->d_name;
            if (name == "." || name == "..") continue;
            if (hostStat((folder + "/" + name).c_str(), &st) != 0) continue;
            take(std::move(name), S_ISDIR(st.st_mode), (uint64_t)st.st_size, st.st_mtime);
        }
        closedir(dir);
    };
    {
        Clock::Uncounted host;
        list(Paths::mapWrite(path.c_str()));
        list(Paths::sharedFolder(path.c_str()));
    }
    CardModel::folder(read);
    if (!any && !fonts) return false;
    if (fonts)
        for (const auto &[name, file] : SystemFonts::all())
            if (hostStat(file.c_str(), &st) == 0) take(std::string(name), false, (uint64_t)st.st_size, st.st_mtime);
    return true;
}
