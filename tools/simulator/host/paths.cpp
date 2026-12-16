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

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace Paths {
std::string card = "card", state = "state", assets = "assets";

std::string map(const char *path)
{
    if (!path) return "";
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

extern "C" {
FILE *__real_fopen(const char *, const char *);
int __real_open(const char *, int, ...);
DIR *__real_opendir(const char *);
int __real_stat(const char *, struct stat *);
int __real_lstat(const char *, struct stat *);
int __real_mkdir(const char *, mode_t);
int __real_remove(const char *);
int __real_unlink(const char *);
int __real_rename(const char *, const char *);
int __real_access(const char *, int);
int __real_rmdir(const char *);
int __real_truncate(const char *, off_t);
int __real_statvfs(const char *, struct statvfs *);

FILE *__wrap_fopen(const char *path, const char *mode) { return __real_fopen(map(path).c_str(), mode); }
int __wrap_open(const char *path, int flags, ...)
{
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    return __real_open(map(path).c_str(), flags, mode);
}
DIR *__wrap_opendir(const char *path) { return __real_opendir(map(path).c_str()); }
int __wrap_stat(const char *path, struct stat *st) { return __real_stat(map(path).c_str(), st); }
int __wrap_lstat(const char *path, struct stat *st) { return __real_lstat(map(path).c_str(), st); }
int __wrap_mkdir(const char *path, mode_t mode) { return __real_mkdir(map(path).c_str(), mode); }
int __wrap_remove(const char *path) { return __real_remove(map(path).c_str()); }
int __wrap_unlink(const char *path) { return __real_unlink(map(path).c_str()); }
int __wrap_rename(const char *from, const char *to) { return __real_rename(map(from).c_str(), map(to).c_str()); }
int __wrap_access(const char *path, int mode) { return __real_access(map(path).c_str(), mode); }
int __wrap_rmdir(const char *path) { return __real_rmdir(map(path).c_str()); }
int __wrap_truncate(const char *path, off_t length) { return __real_truncate(map(path).c_str(), length); }
int __wrap_statvfs(const char *path, struct statvfs *st) { return __real_statvfs(map(path).c_str(), st); }
}
