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
// The firmware's paths on the host: /sdcard is the folder standing in for the card,
// /littlefs and NVS are kept in the simulator's state folder, and /assets is the firmware's
// data/ folder. Every call that takes a path goes through here (the linker's --wrap).
#include "paths.h"
#include "allocation.h"
#include "cardModel.h"
#include "systemFonts.h"
#include "sim.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <vector>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#ifndef _WIN32
#include <sys/statvfs.h>
#endif
#include <errno.h>
#include <unistd.h>
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#endif

extern "C" DIR *__real_opendir(const char *);

namespace Paths {
std::string card, state, assets, collections;

// A folder and those above it, as mkdir -p makes them.
static void makeFolders(const std::string &path)
{
    for (size_t at = 1; at <= path.size(); at++)
        if (at == path.size() || path[at] == '/' || path[at] == '\\') {
            std::string part = path.substr(0, at);
#ifdef _WIN32
            _mkdir(part.c_str());
#else
            ::mkdir(part.c_str(), 0775);
#endif
        }
}

// The folder the program is in.
static std::string programFolder()
{
#ifdef _WIN32
    char path[MAX_PATH] = "";
    GetModuleFileNameA(nullptr, path, sizeof path);
#else
    char path[4096] = "";
    ssize_t n = readlink("/proc/self/exe", path, sizeof path - 1);
    path[n > 0 ? n : 0] = 0;
#endif
    std::string program = path;
    size_t slash = program.find_last_of("/\\");
    return slash == std::string::npos ? "." : program.substr(0, slash);
}

const char *environment(const char *name)
{
    for (const char *prefix : {"DUODECIMO_", "DIPTYX_"}) {
        const char *value = getenv((std::string(prefix) + name).c_str());
        if (value) return value;
    }
    return nullptr;
}

// A folder of the simulator's in parent: the one named name, unless only the one named as
// the simulator was first named (old) exists, which then goes on holding the card or the
// settings it has.
static std::string ownFolder(const std::string &parent, const char *separator, const char *name, const char *old)
{
    struct stat st;
    std::string folder = parent + separator + name, earlier = parent + separator + old;
    if (hostStat(folder.c_str(), &st) != 0 && hostStat(earlier.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
        return earlier;
    return folder;
}

// Where the simulator keeps its card and its settings unless told: the system's places for
// a user's data and settings, in a duodecimo folder, or a diptyx one if only it exists.
//   Linux and the like (XDG): the card in $XDG_DATA_HOME/duodecimo (~/.local/share), the
//                             settings in $XDG_CONFIG_HOME/duodecimo (~/.config)
//   Windows:                  %LOCALAPPDATA%\Duodecimo and %APPDATA%\Duodecimo
//   macOS:                    ~/Library/Application Support/Duodecimo/card and .../settings
// Each entry of a folder moved into another, then the folder removed: the card and settings
// as the simulator kept them first, a level deeper than now.
static void moveEntries(const std::string &from, const std::string &to)
{
    DIR *dir = __real_opendir(from.c_str());
    if (!dir) return;
    std::vector<std::string> names;
    while (struct dirent *entry = readdir(dir))
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) names.push_back(entry->d_name);
    closedir(dir);
    makeFolders(to);
    for (const std::string &name : names) {
#ifdef _WIN32
        MoveFileExA((from + "\\" + name).c_str(), (to + "\\" + name).c_str(), 0);
#else
        ::rename((from + "/" + name).c_str(), (to + "/" + name).c_str());
#endif
    }
#ifdef _WIN32
    _rmdir(from.c_str());
#else
    ::rmdir(from.c_str());
#endif
}

void useDefaults()
{
    auto env = [](const char *name) { const char *v = getenv(name); return std::string(v && *v ? v : ""); };
    std::string data, config;
#if defined(_WIN32)
    // The card in the local application data, which a roaming profile does not copy, and the
    // settings, small, in the roaming one.
    data = ownFolder(env("LOCALAPPDATA"), "\\", "Duodecimo", "Diptyx");
    config = ownFolder(env("APPDATA"), "\\", "Duodecimo", "Diptyx");
    if (card.empty() && state.empty()) {
        moveEntries(config + "\\card", data);
        moveEntries(config + "\\settings", config);
    }
    if (card.empty()) card = data;
    if (state.empty()) state = config;
#elif defined(__APPLE__)
    data = config = ownFolder(env("HOME") + "/Library/Application Support", "/", "Duodecimo", "Diptyx");
    if (card.empty()) card = data + "/card";
    if (state.empty()) state = config + "/settings";
#else
    data = env("XDG_DATA_HOME");
    if (data.empty()) data = env("HOME") + "/.local/share";
    config = env("XDG_CONFIG_HOME");
    if (config.empty()) config = env("HOME") + "/.config";
    if (card.empty()) {
        card = ownFolder(data, "/", "duodecimo", "diptyx");
        moveEntries(card + "/card", card);
    }
    if (state.empty()) state = ownFolder(config, "/", "duodecimo", "diptyx");
#endif
    // The manual and the firmware's other assets: installed beside the program (assets on
    // Windows, ../share/duodecimo-simulator/assets in a Linux package), else the build's.
    if (assets.empty()) {
        std::string here = programFolder();
        struct stat st;
        for (const std::string &candidate : {here + "/assets", here + "/../share/duodecimo-simulator/assets"})
            if (assets.empty() && hostStat((candidate + "/userManual.epub").c_str(), &st) == 0) assets = candidate;
        if (assets.empty()) assets = SIM_ASSETS;
    }
    // The collections installed with the program, for every user (fonts, hyphenation,
    // translations, sample books), read as if on each user's card, whose own files come
    // first: card beside the program on Windows, ../share/duodecimo-simulator/card in a Linux
    // package.
    if (collections.empty()) {
        std::string here = programFolder();
        struct stat st;
        for (const std::string &candidate : {here + "/card", here + "/../share/duodecimo-simulator/card"})
            if (collections.empty() && hostStat(candidate.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
                collections = candidate;
    }
    makeFolders(card);
    makeFolders(state);
    makeFolders(state + "/books");
}

// A path under the card, after /sdcard (or /fat), or null.
const char *onCard(const char *path)
{
    for (const char *root : {"/sdcard", "/fat"}) {
        size_t n = strlen(root);
        if (strncmp(path, root, n) == 0 && (path[n] == 0 || path[n] == '/')) return path + n;
    }
    return nullptr;
}

std::string sharedFolder(const char *path)
{
    const char *rest = path ? onCard(path) : nullptr;
    struct stat st;
    if (!rest || collections.empty()) return "";
    std::string shared = collections + rest;
    return hostStat(shared.c_str(), &st) == 0 && S_ISDIR(st.st_mode) ? shared : "";
}

long cardLookups = 0;

std::string mapWrite(const char *path)
{
    Memory::Unfailing unfailing;   // called inside the C library's calls, which cannot throw
    if (!path) return "";
    if (const char *rest = onCard(path)) {
        cardLookups++;
        return card + rest;
    }
    return map(path);
}

std::string map(const char *path)
{
    Memory::Unfailing unfailing;   // as mapWrite's
    if (!path) return "";
    if (onCard(path)) cardLookups++;
    if (const char *rest = onCard(path); rest && *rest && !collections.empty()) {
        std::string own = card + rest, shared = collections + rest;
        struct stat st;
        if (hostStat(own.c_str(), &st) != 0 && hostStat(shared.c_str(), &st) == 0) return shared;
    }
    // A font in the card's fonts folder that the card lacks is the computer's, if it has one
    // (host/systemFonts.cpp).
    static const char FONTS[] = "/sdcard/fonts/";
    if (strncmp(path, FONTS, sizeof FONTS - 1) == 0 && !strchr(path + sizeof FONTS - 1, '/')) {
        std::string own = card + "/fonts/" + (path + sizeof FONTS - 1), system;
        struct stat st;
        if (hostStat(own.c_str(), &st) != 0 && SystemFonts::find(path + sizeof FONTS - 1, system)) return system;
    }
    struct { const char *prefix; const std::string *to; } roots[] = {
        {"/sdcard", &card}, {"/littlefs", &state}, {"/assets", &assets}, {"/fat", &card},
    };
    for (const auto &root : roots) {
        size_t n = strlen(root.prefix);
        if (strncmp(path, root.prefix, n) == 0 && (path[n] == 0 || path[n] == '/'))
            return *root.to + (path + n);
    }
    return path;
}
} // namespace Paths

using Paths::map;
using Paths::mapWrite;

extern "C" {
FILE *__real_fopen(const char *, const char *);
int __real_open(const char *, int, ...);
DIR *__real_opendir(const char *);
int __real_stat(const char *, struct stat *);
#ifndef _WIN32
int __real_lstat(const char *, struct stat *);
int __real_mkdir(const char *, mode_t);
#endif
int __real_remove(const char *);
int __real_unlink(const char *);
int __real_rename(const char *, const char *);
int __real_access(const char *, int);
int __real_rmdir(const char *);
#ifndef _WIN32
int __real_truncate(const char *, off_t);
int __real_statvfs(const char *, struct statvfs *);
#endif

// Whether fopen's mode writes.
static bool writes(const char *mode) { return strpbrk(mode, "wa+") != nullptr; }

// Every file is opened as binary: the firmware never wants Windows' text mode, which turns
// line ends and stops at a Ctrl-Z.
FILE *__wrap_fopen(const char *path, const char *mode)
{
#ifdef _WIN32
    std::string binary = mode;
    if (binary.find('b') == std::string::npos) binary += 'b';
    return __real_fopen(writes(mode) ? mapWrite(path).c_str() : map(path).c_str(), binary.c_str());
#else
    // A card file's calls reach the card as the device's do (host/cardModel.cpp).
    if (Paths::onCard(path)) return CardModel::open(writes(mode) ? mapWrite(path) : map(path), path, mode);
    return __real_fopen(writes(mode) ? mapWrite(path).c_str() : map(path).c_str(), mode);
#endif
}
int __wrap_open(const char *path, int flags, ...)
{
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
#ifdef _WIN32
    flags |= O_BINARY;
#endif
    bool write = flags & (O_WRONLY | O_RDWR | O_CREAT | O_TRUNC | O_APPEND);
    return __real_open(write ? mapWrite(path).c_str() : map(path).c_str(), flags, mode);
}
DIR *__wrap_opendir(const char *path)
{
    if (Paths::onCard(path)) CardModel::folder(0);
    std::string mapped = map(path);
    // The C library's 32 KB buffer for a folder is the host's; the device's FatFS handle is
    // a few hundred bytes.
    Sim::HostMemory host;
    return __real_opendir(mapped.c_str());
}
#ifndef _WIN32
int __wrap_stat(const char *path, struct stat *st)
{
    if (Paths::onCard(path)) CardModel::lookup();
    return __real_stat(map(path).c_str(), st);
}
#endif
#ifdef _WIN32
#undef mkdir
#undef stat
int sim_mkdir(const char *path, int) { return _mkdir(mapWrite(path).c_str()); }
int sim_stat(const char *path, struct stat *st) { return stat(map(path).c_str(), st); }
#else
int __wrap_lstat(const char *path, struct stat *st) { return __real_lstat(map(path).c_str(), st); }
int __wrap_mkdir(const char *path, mode_t mode)
{
    if (Paths::onCard(path)) CardModel::other();
    return __real_mkdir(mapWrite(path).c_str(), mode);
}
#endif
int __wrap_remove(const char *path)
{
#ifndef _WIN32
    if (Paths::onCard(path)) CardModel::other();
#endif
    return __real_remove(mapWrite(path).c_str());
}
int __wrap_unlink(const char *path)
{
#ifndef _WIN32
    if (Paths::onCard(path)) CardModel::other();
#endif
    return __real_unlink(mapWrite(path).c_str());
}
// A rename replaces the file it is given, as POSIX's does and the firmware's saves rely on
// (writing NAME.part, then renaming it to NAME); Windows' C library refuses one whose target
// exists, which left every save after a file's first as its .part.
int __wrap_rename(const char *from, const char *to)
{
#ifdef _WIN32
    if (MoveFileExA(mapWrite(from).c_str(), mapWrite(to).c_str(), MOVEFILE_REPLACE_EXISTING)) return 0;
    errno = GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND ? ENOENT : EACCES;
    return -1;
#else
    if (Paths::onCard(from)) CardModel::other();
    return __real_rename(mapWrite(from).c_str(), mapWrite(to).c_str());
#endif
}
int __wrap_access(const char *path, int mode)
{
#ifndef _WIN32
    if (Paths::onCard(path)) CardModel::lookup();
#endif
    return __real_access(map(path).c_str(), mode);
}
int __wrap_rmdir(const char *path) { return __real_rmdir(mapWrite(path).c_str()); }
#ifndef _WIN32
FILE *__real_fopen64(const char *, const char *);
int __real_stat64(const char *, struct stat64 *);
FILE *__wrap_fopen64(const char *path, const char *mode)
{
    if (Paths::onCard(path)) return CardModel::open(writes(mode) ? mapWrite(path) : map(path), path, mode);
    return __real_fopen64(writes(mode) ? mapWrite(path).c_str() : map(path).c_str(), mode);
}
int __wrap_stat64(const char *path, struct stat64 *st)
{
    if (Paths::onCard(path)) CardModel::lookup();
    return __real_stat64(map(path).c_str(), st);
}
int __wrap_truncate(const char *path, off_t length) { return __real_truncate(mapWrite(path).c_str(), length); }
int __wrap_statvfs(const char *path, struct statvfs *st) { return __real_statvfs(map(path).c_str(), st); }
#endif
}

// A host path's details, unmapped (host/card.cpp).
int hostStat(const char *path, struct stat *st)
{
#ifdef _WIN32
    return stat(path, st);
#else
    return __real_stat(path, st);
#endif
}
