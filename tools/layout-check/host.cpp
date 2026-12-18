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

// Host stand-ins for what the layout code reaches outside itself: logging, the heap's
// capabilities, the card's file system, and a restart. The paths the firmware opens under
// /sdcard and /littlefs are mapped to directories layout-check is given, by wrapping the
// C library's file calls at link time (the build's --wrap options).
#include "host.h"
#include <dirent.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <string>
#include "esp_heap_caps.h"
#include "esp_vfs_fat.h"

HostState host;

// Logging. Errors are kept for the report; the chapter being laid out is recorded so a
// crash or hang can be placed; everything is printed with -v.
extern "C" void host_log(char level, const char *tag, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    size_t n = strlen(buf);
    while (n && buf[n - 1] == '\n') buf[--n] = 0;
    if (host.verbose) fprintf(stderr, "%c %s: %s\n", level, tag, buf);
    if (!host.result) return;
    if (!strncmp(buf, "render Chapter: ", 16))
        snprintf(host.result->chapter, sizeof(host.result->chapter), "%s", buf + 16);
    // Chapters are counted as indexing finds them, not again as spreads are drawn.
    if (!host.result->indexed && strstr(buf, "Memory is low")) host.result->lowMemory++;
    if (!host.result->indexed && strstr(buf, "chapter is malformed")) host.result->malformed++;
    // load() logs "loading EPUB" at error level; it is not a failure.
    if (level == 'E' && strncmp(buf, "loading EPUB", 12) != 0)
        snprintf(host.result->error, sizeof(host.result->error), "%s: %s", tag, buf);
}

// Heap accounting. Every allocation and release is counted, so the run knows the bytes in
// use and their peak. Under AddressSanitizer its allocator's hooks see them; without it,
// malloc and its relatives are replaced by wrappers of glibc's own.
static void counted(long delta)
{
    host.allocated += delta;
    if (host.allocated > host.peak) host.peak = host.allocated;
}

#if defined(__SANITIZE_ADDRESS__)
// GCC installs no header for these, though libasan provides them.
extern "C" {
int __sanitizer_install_malloc_and_free_hooks(void (*)(const volatile void *, size_t), void (*)(const volatile void *));
size_t __sanitizer_get_allocated_size(const volatile void *);
}
static void mallocHook(const volatile void *, size_t size) { counted((long)size); }
static void freeHook(const volatile void *ptr)
{
    if (ptr) counted(-(long)__sanitizer_get_allocated_size(ptr));
}
void hostCountHeap() { __sanitizer_install_malloc_and_free_hooks(mallocHook, freeHook); }
#else
extern "C" {
void *__libc_malloc(size_t);
void *__libc_calloc(size_t, size_t);
void *__libc_realloc(void *, size_t);
void *__libc_memalign(size_t, size_t);
void __libc_free(void *);
}
static bool counting = false;
static size_t usable(void *p);
static void *note(void *p)
{
    if (p && counting) counted((long)usable(p));
    return p;
}
#if defined(HAVE_TLSF)
#include "tlsfHeap.h"
#endif
// The usable size of a block, glibc's or the TLSF heap's.
static size_t usable(void *p)
{
#if defined(HAVE_TLSF)
    if (tlsfHeapOwns(p)) return tlsfHeapUsable(p);
#endif
    return malloc_usable_size(p);
}
static void *take(size_t size, size_t align)
{
#if defined(HAVE_TLSF)
    // The device's heap failing is counted; the walk goes on in glibc's.
    if (void *p = tlsfHeapTake(size, align)) return p;
#endif
    return align > 8 ? __libc_memalign(align, size) : __libc_malloc(size);
}
extern "C" void *malloc(size_t size) { return note(take(size, 0)); }
extern "C" void *calloc(size_t n, size_t size)
{
    void *p = take(n * size, 0);
    if (p) memset(p, 0, n * size);
    return note(p);
}
extern "C" void *memalign(size_t align, size_t size) { return note(take(size, align)); }
extern "C" void *aligned_alloc(size_t align, size_t size) { return note(take(size, align)); }
extern "C" int posix_memalign(void **p, size_t align, size_t size)
{
    *p = note(take(size, align));
    return *p ? 0 : 12; // ENOMEM
}
extern "C" void free(void *p)
{
    if (!p) return;
    if (counting) counted(-(long)usable(p));
#if defined(HAVE_TLSF)
    if (tlsfHeapOwns(p)) {
        tlsfHeapRelease(p);
        return;
    }
#endif
    __libc_free(p);
}
extern "C" void *realloc(void *p, size_t size)
{
    if (!p) return malloc(size);
    if (!size) { free(p); return nullptr; }
    size_t old = usable(p);
    void *q = malloc(size);
    if (!q) return nullptr;
    memcpy(q, p, old < size ? old : size);
    free(p);
    return q;
}
void hostCountHeap() { counting = true; }
#endif

#if defined(HAVE_TLSF) && !defined(__SANITIZE_ADDRESS__)
bool hostTlsfStart(size_t bytes) { return tlsfHeapStart(bytes); }
void hostTlsfBook(int book) { tlsfHeapMark(book); }
void hostTlsfInfo(size_t &free, size_t &largest, long &failures) { tlsfHeapInfo(free, largest, failures); }
void hostTlsfDump(const char *path) { tlsfHeapDump(path); }
void *hostInternalMalloc(size_t size) { return __libc_malloc(size); }
#elif !defined(__SANITIZE_ADDRESS__)
bool hostTlsfStart(size_t) { return false; }
void hostTlsfBook(int) {}
void hostTlsfInfo(size_t &free, size_t &largest, long &failures) { free = largest = 0; failures = 0; }
void hostTlsfDump(const char *) {}
void *hostInternalMalloc(size_t size) { return __libc_malloc(size); }
#else
bool hostTlsfStart(size_t) { return false; }
void hostTlsfBook(int) {}
void hostTlsfInfo(size_t &free, size_t &largest, long &failures) { free = largest = 0; failures = 0; }
void hostTlsfDump(const char *) {}
void *hostInternalMalloc(size_t size) { return malloc(size); }
#endif

// The free memory the firmware sees is what is left of the emulated PSRAM once the bytes
// allocated since the book was opened are taken out. Internal RAM is not emulated; the
// layout code only logs it.
size_t heap_caps_get_free_size(unsigned caps)
{
    if (caps & MALLOC_CAP_INTERNAL) return 160 * 1024;
    long used = host.allocated - host.bookBase;
    return used >= (long)host.psram ? 0 : host.psram - (used > 0 ? used : 0);
}
size_t heap_caps_get_largest_free_block(unsigned caps) { return heap_caps_get_free_size(caps); }

// Paths. /sdcard/book_data is the run's data directory (one for each worker, since the
// book font cache in it is written as books are read), the rest of /sdcard is the card
// directory, and /littlefs is beside the data.
static bool under(const char *path, const char *prefix, const char **rest)
{
    size_t n = strlen(prefix);
    if (strncmp(path, prefix, n) || (path[n] && path[n] != '/')) return false;
    *rest = path + n;
    return true;
}

std::string hostPath(const char *path)
{
    const char *rest;
    if (!path) return "";
    if (under(path, "/sdcard/book_data", &rest)) return host.dataDir + rest;
    if (under(path, "/sdcard", &rest)) return host.cardDir + rest;
    if (under(path, "/littlefs", &rest)) return host.dataDir + "/littlefs" + rest;
    return path;
}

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

size_t __real_fread(void *, size_t, size_t, FILE *);
size_t __real_fwrite(const void *, size_t, size_t, FILE *);
int __real_fseek(FILE *, long, int);
int __real_fseeko64(FILE *, off64_t, int);
int __real_fclose(FILE *);

// File operations counted and timed as the firmware counts the card's ("cache stats"), so
// a layout's file operations can be compared with the device's: here only the calls the
// firmware's code makes, not stdio's own reads below them, as the device counts.
}
#include "cacheStats.h"
namespace {
CacheStats::Counter cOpen("card open"), cClose("card close"), cRead("card read"), cWrite("card write"),
    cSeek("card seek"), cStat("card stat"), cUnlink("card unlink"), cRename("card rename"),
    cOpendir("card folder open"), cMkdir("card mkdir"), cAccess("card access");
struct Timed {
    CacheStats::Counter &counter;
    struct timespec from;
    size_t bytes = 0;
    explicit Timed(CacheStats::Counter &counter) : counter(counter) { clock_gettime(CLOCK_MONOTONIC, &from); }
    ~Timed()
    {
        struct timespec to;
        clock_gettime(CLOCK_MONOTONIC, &to);
        counter.miss(bytes);
        counter.micros += (to.tv_sec - from.tv_sec) * 1000000LL + (to.tv_nsec - from.tv_nsec) / 1000;
    }
};
}
extern "C" {

FILE *__wrap_fopen(const char *path, const char *mode) { Timed t(cOpen); return __real_fopen(hostPath(path).c_str(), mode); }
int __wrap_open(const char *path, int flags, ...)
{
    Timed t(cOpen);
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, mode_t);
        va_end(ap);
    }
    return __real_open(hostPath(path).c_str(), flags, mode);
}
DIR *__wrap_opendir(const char *path) { Timed t(cOpendir); return __real_opendir(hostPath(path).c_str()); }
int __wrap_stat(const char *path, struct stat *st) { Timed t(cStat); return __real_stat(hostPath(path).c_str(), st); }
int __wrap_lstat(const char *path, struct stat *st) { Timed t(cStat); return __real_lstat(hostPath(path).c_str(), st); }
int __wrap_mkdir(const char *path, mode_t mode) { Timed t(cMkdir); return __real_mkdir(hostPath(path).c_str(), mode); }
int __wrap_remove(const char *path) { Timed t(cUnlink); return __real_remove(hostPath(path).c_str()); }
int __wrap_unlink(const char *path) { Timed t(cUnlink); return __real_unlink(hostPath(path).c_str()); }
int __wrap_rename(const char *from, const char *to) { Timed t(cRename); return __real_rename(hostPath(from).c_str(), hostPath(to).c_str()); }
int __wrap_access(const char *path, int how) { Timed t(cAccess); return __real_access(hostPath(path).c_str(), how); }
int __wrap_rmdir(const char *path) { Timed t(cUnlink); return __real_rmdir(hostPath(path).c_str()); }
size_t __wrap_fread(void *p, size_t size, size_t n, FILE *f)
{
    Timed t(cRead);
    size_t got = __real_fread(p, size, n, f);
    t.bytes = got * size;
    return got;
}
size_t __wrap_fwrite(const void *p, size_t size, size_t n, FILE *f)
{
    Timed t(cWrite);
    size_t put = __real_fwrite(p, size, n, f);
    t.bytes = put * size;
    return put;
}
int __wrap_fseek(FILE *f, long offset, int whence) { Timed t(cSeek); return __real_fseek(f, offset, whence); }
int __wrap_fseeko64(FILE *f, off64_t offset, int whence) { Timed t(cSeek); return __real_fseeko64(f, offset, whence); }
int __wrap_fclose(FILE *f) { Timed t(cClose); return __real_fclose(f); }
}

// The card is taken to be the user's 32 GB card, half full, so the book font cache has its
// usual room (a tenth of the card). The free space is never more than the host file system
// holding the data directory has.
esp_err_t esp_vfs_fat_info(const char *, uint64_t *total, uint64_t *available)
{
    struct statvfs fs;
    if (statvfs(host.dataDir.c_str(), &fs) != 0) return ESP_FAIL;
    *total = 32ull << 30;
    *available = std::min<uint64_t>(*total / 2, (uint64_t)fs.f_bavail * fs.f_frsize);
    return ESP_OK;
}

void esp_restart(void)
{
    fprintf(stderr, "esp_restart called\n");
    abort();
}
