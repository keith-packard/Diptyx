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
// The computer's fonts, which the simulator's card has as well as its own: listed in its
// fonts folder and opened from where they are, so a font installed on the computer is in
// the simulator at its next start, and only new or changed ones are read then (the
// firmware's font index keys each by its size and time). On Linux they are those fontconfig
// knows; on Windows those in the system's and the user's fonts folders; on macOS those in
// the system's, the computer's, and the user's Library/Fonts. A font of the same name on the
// card comes first.
#include "systemFonts.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <map>
#include <sys/stat.h>
#ifdef __linux__
#include <fontconfig/fontconfig.h>
#include <vector>
#endif

namespace SystemFonts {
static std::map<std::string, std::string> byName;

// Formats the firmware reads (FontHandler::indexFonts).
static bool readable(const std::string &name)
{
    size_t dot = name.rfind('.');
    if (dot == std::string::npos) return false;
    std::string ext = name.substr(dot);
    for (char &c : ext) c = (char)tolower((unsigned char)c);
    for (const char *known : {".ttf", ".otf", ".otb", ".pfb", ".pfa", ".ttc", ".otc"})
        if (ext == known) return true;
    return false;
}

static void add(const std::string &path)
{
    size_t slash = path.find_last_of("/\\");
    std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    if (readable(name)) byName.emplace(name, path);
}

#ifndef __linux__
static void addFolder(const std::string &folder, int depth = 0)
{
    DIR *dir = opendir(folder.c_str());
    if (!dir) return;
    while (struct dirent *entry = readdir(dir)) {
        std::string name = entry->d_name;
        if (name == "." || name == "..") continue;
        std::string path = folder + "/" + name;
        struct stat st;
        if (stat(path.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < 4) addFolder(path, depth + 1);
        } else add(path);
    }
    closedir(dir);
}
#endif

void scan()
{
    byName.clear();
#if defined(__linux__)
    // Every font file fontconfig knows, from its cache, which it brings up to date for fonts
    // added since.
    std::vector<std::string> paths;
    FcPattern *pattern = FcPatternCreate();
    FcObjectSet *objects = FcObjectSetBuild(FC_FILE, nullptr);
    FcFontSet *fonts = pattern && objects ? FcFontList(nullptr, pattern, objects) : nullptr;
    for (int i = 0; fonts && i < fonts->nfont; i++) {
        FcChar8 *file = nullptr;
        if (FcPatternGetString(fonts->fonts[i], FC_FILE, 0, &file) == FcResultMatch && file && *file)
            paths.push_back(reinterpret_cast<const char *>(file));
    }
    if (fonts) FcFontSetDestroy(fonts);
    if (objects) FcObjectSetDestroy(objects);
    if (pattern) FcPatternDestroy(pattern);
    // Used once, at the start: its configuration and caches are let go of now.
    FcFini();
    // The first of a name, in a fixed order, so the same font is taken each start.
    std::sort(paths.begin(), paths.end());
    for (const auto &path : paths) add(path);
#elif defined(_WIN32)
    const char *windows = getenv("WINDIR"), *local = getenv("LOCALAPPDATA");
    addFolder(std::string(windows ? windows : "C:\\Windows") + "\\Fonts");
    if (local) addFolder(std::string(local) + "\\Microsoft\\Windows\\Fonts");
#elif defined(__APPLE__)
    const char *home = getenv("HOME");
    addFolder("/System/Library/Fonts");
    addFolder("/Library/Fonts");
    if (home) addFolder(std::string(home) + "/Library/Fonts");
#endif
}

bool find(const std::string &name, std::string &path)
{
    auto found = byName.find(name);
    if (found == byName.end()) return false;
    path = found->second;
    return true;
}

const std::map<std::string, std::string> &all() { return byName; }
} // namespace SystemFonts
