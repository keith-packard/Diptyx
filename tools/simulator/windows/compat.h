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
// What the firmware takes from POSIX that MinGW-w64 lacks or spells otherwise, for the
// simulator's Windows build; included before every file (CMakeLists.txt).
#pragma once
#ifdef _WIN32
#include <io.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <direct.h>

#ifdef __cplusplus
extern "C" {
#endif
// The firmware's paths (/sdcard, /littlefs, /assets) on the host's folders, as the linker's
// --wrap does on Linux (host/paths.cpp).
int sim_mkdir(const char *path, int mode);
struct stat;
int sim_stat(const char *path, struct stat *st);
#ifdef __cplusplus
}
#endif
// mkdir takes a mode in POSIX; Windows has none to set. stat links as stat64i32, which the
// linker's --wrap does not catch.
#define mkdir(path, mode) sim_mkdir(path, mode)
#define stat(path, st) sim_stat(path, st)

static inline struct tm *gmtime_r(const time_t *t, struct tm *out) { return gmtime_s(out, t) == 0 ? out : 0; }
static inline struct tm *localtime_r(const time_t *t, struct tm *out) { return localtime_s(out, t) == 0 ? out : 0; }
static inline long random(void) { return rand(); }
static inline void srandom(unsigned seed) { srand(seed); }
#endif
