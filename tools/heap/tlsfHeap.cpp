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

#include "tlsfHeap.h"
#include "tlsf.h"
#include <dlfcn.h>
#include <execinfo.h>
#include <mutex>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern "C" {
void *__libc_malloc(size_t);
void *__libc_calloc(size_t, size_t);
void __libc_free(void *);
void *__libc_memalign(size_t, size_t);
}

static tlsf_t tlsf = nullptr;
static char *start = nullptr, *end = nullptr;
static int mark = 0;
static long failures = 0;
// Since the last mark: allocations and frees, bytes allocated, the most in use, and the
// smallest largest free block seen, sampled (a walk of the pool) every SAMPLE allocations
// and whenever use reaches a new peak, as the moment an allocation fails is rarely the
// moment the heap is looked at.
static const long SAMPLE = 512;
static size_t inUse = 0, sampledPeak = 0;
static TlsfHeapStats stats;
static size_t largestFree();
static std::recursive_mutex lock;
static thread_local bool recording = false; // what recording allocates is glibc's

// Where each block in use was allocated: a table in glibc's memory, keyed by address.
struct Origin {
    void *ptr;
    size_t size;
    int mark;
    int depth;
    void *frames[12];
};
static Origin *origins = nullptr;
static size_t slots = 0, count = 0;
static void *const TOMB = (void *)1;
static size_t slotOf(const void *p) { return ((uintptr_t)p >> 4) * 0x9E3779B97F4A7C15ull % slots; }

static void grow()
{
    size_t oldSlots = slots;
    Origin *old = origins;
    slots = oldSlots ? oldSlots * 2 : 1 << 16;
    origins = (Origin *)__libc_calloc(slots, sizeof(Origin));
    count = 0;
    for (size_t i = 0; i < oldSlots; i++)
        if (old[i].ptr && old[i].ptr != TOMB) {
            size_t j = slotOf(old[i].ptr);
            while (origins[j].ptr) j = (j + 1) % slots;
            origins[j] = old[i];
            count++;
        }
    __libc_free(old);
}

static Origin *find(const void *p)
{
    size_t i = slotOf(p);
    for (size_t n = 0; origins[i].ptr && n < slots; n++, i = (i + 1) % slots)
        if (origins[i].ptr == p) return &origins[i];
    return nullptr;
}

// Where each allocation is written while tracing (tlsfHeapTrace), or null.
static FILE *traceFile = nullptr;

// A call stack as the dump writes it: each frame past the allocator's own as module+offset.
static void writeFrames(FILE *f, void *const *frames, int depth)
{
    for (int k = 2; k < depth; k++) {
        Dl_info info;
        if (dladdr(frames[k], &info) && info.dli_fname)
            fprintf(f, "\t%s+%#lx", info.dli_fname, (long)((char *)frames[k] - (char *)info.dli_fbase));
    }
}

static void remember(void *p, size_t size)
{
    if ((count + 1) * 2 > slots) grow();
    size_t i = slotOf(p);
    while (origins[i].ptr && origins[i].ptr != TOMB) i = (i + 1) % slots;
    Origin &o = origins[i];
    o.ptr = p;
    o.size = size;
    o.mark = mark;
    count++;
    recording = true;
    o.depth = backtrace(o.frames, 12);
    if (traceFile) {
        fprintf(traceFile, "%zu", size);
        writeFrames(traceFile, o.frames, o.depth);
        fputc('\n', traceFile);
    }
    recording = false;
}

void tlsfHeapTraceNote(size_t size, void *const *frames, int depth)
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    if (!traceFile) return;
    bool was = recording;
    recording = true;   // the file's writes are glibc's
    fprintf(traceFile, "%zu", size);
    writeFrames(traceFile, frames, depth);
    fputc('\n', traceFile);
    recording = was;
}

void tlsfHeapTrace(const char *path)
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    recording = true;   // the file's buffer is glibc's
    if (traceFile) fclose(traceFile);
    traceFile = path && *path ? fopen(path, "w") : nullptr;
    recording = false;
}

bool tlsfHeapStart(size_t bytes)
{
    // backtrace() loads libgcc's unwinder the first time; it does so now, from glibc's heap.
    void *frames[4];
    recording = true;
    backtrace(frames, 4);
    recording = false;
    start = (char *)__libc_memalign(4096, bytes);
    if (!start) return false;
    end = start + bytes;
    grow();
    // ESP-IDF's TLSF sizes its first-level index from the most it will hold; a pool that is not
    // a power of two can hold a block past that index (a 250K pool faulted as it was made), so
    // the most is the next power of two.
    size_t most = 1;
    while (most < bytes) most <<= 1;
    tlsf = tlsf_create_with_pool(start, bytes, most);
    return tlsf != nullptr;
}

bool tlsfHeapStrictMode = false;
void tlsfHeapStrict(bool on) { tlsfHeapStrictMode = on; }
bool tlsfHeapIsStrict() { return tlsfHeapStrictMode; }

bool tlsfHeapActive() { return tlsf != nullptr; }
bool tlsfHeapOwns(const void *p) { return p >= (const void *)start && p < (const void *)end; }
size_t tlsfHeapUsable(void *p) { return tlsf_block_size(p); }
void tlsfHeapMark(int m)
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    mark = m;
    stats = TlsfHeapStats{};
    stats.peakInUse = sampledPeak = inUse;
    stats.lowLargest = tlsf ? largestFree() : 0;
}

TlsfHeapStats tlsfHeapStats()
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    return stats;
}

// Where the heap is dumped at each new peak (tlsfHeapPeakDump), and the use last dumped.
static std::string peakDumpPath;
static size_t peakDumped = 0;

void tlsfHeapPeakDump(const char *path)
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    peakDumpPath = path ? path : "";
    peakDumped = 0;
}

static void account(void *p, bool taken)
{
    size_t size = tlsf_block_size(p);
    if (taken) {
        inUse += size;
        stats.taken++;
        stats.bytesTaken += size;
        if (inUse > stats.peakInUse) stats.peakInUse = inUse;
        // A peak 4 KB past the last one dumped is dumped, so the file left shows what was held
        // at the highest: what made the device's lowest free memory.
        if (!peakDumpPath.empty() && inUse >= peakDumped + 4096 && inUse >= stats.peakInUse) {
            peakDumped = inUse;
            bool was = recording;
            recording = true;   // the dump's own allocations are glibc's
            tlsfHeapDump(peakDumpPath.c_str());
            recording = was;
        }
        // A new peak is sampled once it passes the last peak sampled by 64 KB, as use rises
        // an allocation at a time while a book loads.
        if (inUse >= sampledPeak + 65536 || stats.taken % SAMPLE == 0) {
            if (inUse > sampledPeak) sampledPeak = inUse;
            size_t largest = largestFree();
            if (largest < stats.lowLargest) stats.lowLargest = largest;
        }
    } else {
        inUse -= size;
        stats.released++;
    }
}

void *tlsfHeapTake(size_t size, size_t align, bool *refused)
{
    if (refused) *refused = false;
    if (!tlsf || recording) return nullptr;
    std::lock_guard<std::recursive_mutex> guard(lock);
    if (size > stats.largestAsked) {
        stats.largestAsked = size;
        recording = true;   // backtrace's own allocations are glibc's
        stats.largestDepth = backtrace(stats.largestFrames, 16);
        recording = false;
    }
    // The device's blocks are aligned to 4 bytes (TLSF configured for a 32-bit chip); the
    // computer's C library expects 16, as max_align_t is.
    void *p = tlsf_memalign(tlsf, align > 16 ? align : 16, size ? size : 1);
    if (p) {
        remember(p, size);
        account(p, true);
    }
    else if (refused) *refused = true;
    if (!p && failures++ < 3) {
        // The first failures, where they were asked for, and the heap as it stood then
        // (to the file $TLSF_FAIL_DUMP names), as nothing on the device says.
        void *frames[24];
        int depth = backtrace(frames, 24);
        fprintf(stderr, "tlsf: %zu bytes refused, %d frames:\n", size, depth);
        backtrace_symbols_fd(frames, depth, 2);
        if (failures == 1)
            if (const char *path = getenv("TLSF_FAIL_DUMP")) tlsfHeapDump(path);
    }
    return p;
}

void tlsfHeapRelease(void *p)
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    if (Origin *o = find(p)) {
        o->ptr = TOMB;
        count--;
    }
    account(p, false);
    tlsf_free(tlsf, p);
}

static size_t largestFree()
{
    size_t largest = 0;
    tlsf_walk_pool(tlsf_get_pool(tlsf), [](void *, size_t size, int used, void *user) {
        size_t *l = (size_t *)user;
        if (!used && size > *l) *l = size;
        return true;
    }, &largest);
    return largest;
}

void tlsfHeapInfo(size_t &free, size_t &largest, long &failed)
{
    free = largest = 0;
    failed = failures;
    if (!tlsf) return;
    std::lock_guard<std::recursive_mutex> guard(lock);
    struct Sum { size_t free, largest; } sum{0, 0};
    tlsf_walk_pool(tlsf_get_pool(tlsf), [](void *, size_t size, int used, void *user) {
        Sum *s = (Sum *)user;
        if (!used) {
            s->free += size;
            if (size > s->largest) s->largest = size;
        }
        return true;
    }, &sum);
    free = sum.free;
    largest = sum.largest;
}

void tlsfHeapDump(const char *path)
{
    if (!tlsf) return;
    std::lock_guard<std::recursive_mutex> guard(lock);
    recording = true; // the dump's own allocations, the file's buffer, are glibc's
    FILE *f = fopen(path, "w");
    if (f) {
        tlsf_walk_pool(tlsf_get_pool(tlsf), [](void *ptr, size_t size, int used, void *user) {
            FILE *f = (FILE *)user;
            fprintf(f, "%ld\t%zu\t%s", (long)((char *)ptr - start), size, used ? "used" : "free");
            if (const Origin *o = used ? find(ptr) : nullptr) {
                fprintf(f, "\t%d", o->mark);
                writeFrames(f, o->frames, o->depth);
            }
            fputc('\n', f);
            return true;
        }, f);
        fclose(f);
    }
    recording = false;
}
