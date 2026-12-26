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
#include <algorithm>
#include <atomic>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>

extern "C" {
void *__libc_malloc(size_t);
void *__libc_calloc(size_t, size_t);
void __libc_free(void *);
void *__libc_memalign(size_t, size_t);
}

// The regions (tlsfHeapStartRegions), in one block of the host's, in order, so a block's
// offset and ownership are as in one region; tlsf is the first's, set once there are any.
struct Region {
    char *start, *end;
    tlsf_t tlsf;
};
static const int MOST_REGIONS = 8;
static Region regions[MOST_REGIONS];
static int regionCount = 0;
static tlsf_t tlsf = nullptr;
static char *start = nullptr, *end = nullptr;
static void walkRegions(tlsf_walker walker, void *user)
{
    for (int i = 0; i < regionCount; i++) tlsf_walk_pool(tlsf_get_pool(regions[i].tlsf), walker, user);
}
static tlsf_t regionOf(const void *p)
{
    for (int i = 0; i < regionCount; i++)
        if (p >= (const void *)regions[i].start && p < (const void *)regions[i].end) return regions[i].tlsf;
    return nullptr;
}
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
// The allocator at work, while the access tracker runs: the pages it opens are closed again
// as it returns (below, with the tracker).
struct AllocatorAtWork {
    bool was;
    AllocatorAtWork();
    ~AllocatorAtWork();
};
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

// Allocations by call stack (tlsfHeapSites): the largest asked for, how many, and their bytes.
// The tables of the heap's own accounts, from glibc directly: through operator new, which
// the firmware takes over (its pools first), they would take the firmware's own memory, and
// under the X3's model (--tlsf x3) recording sites left books short.
template <typename T>
struct HostAllocator {
    using value_type = T;
    HostAllocator() = default;
    template <typename U>
    HostAllocator(const HostAllocator<U> &) {}
    T *allocate(size_t n)
    {
        if (void *p = __libc_malloc(n * sizeof(T))) return static_cast<T *>(p);
        throw std::bad_alloc();
    }
    void deallocate(T *p, size_t) { __libc_free(p); }
    template <typename U>
    bool operator==(const HostAllocator<U> &) const { return true; }
    template <typename U>
    bool operator!=(const HostAllocator<U> &) const { return false; }
};
using HostString = std::basic_string<char, std::char_traits<char>, HostAllocator<char>>;
// A table itself, made and let go in glibc's memory too.
template <typename T>
static T *hostNew()
{
    void *p = __libc_malloc(sizeof(T));
    if (!p) throw std::bad_alloc();
    return new (p) T();
}
template <typename T>
static void hostDelete(T *p)
{
    if (!p) return;
    p->~T();
    __libc_free(p);
}
template <typename V>
using HostTable = std::unordered_map<HostString, V, std::hash<HostString>, std::equal_to<HostString>,
                                     HostAllocator<std::pair<const HostString, V>>>;

// Deep enough to pass the allocator's own layers (a pool, Memory, operator new, the
// container) and reach the code that asked.
static const int SITE_FRAMES = 20;
struct Site {
    size_t most = 0, bytes = 0;
    long count = 0;
    int depth = 0;
    void *frames[SITE_FRAMES];
};
static HostTable<Site> *sites = nullptr;

// The cap (tlsfHeapCap): requests over it, by call stack, each reported once as it is first
// seen; refused too if asked.
static size_t capBytes = 0;
static bool capRefuses = false;
static HostTable<size_t> *overCap = nullptr;
static long overCapCount = 0;

static void writeFrames(FILE *f, void *const *frames, int depth);

// Whether a request of size, from the stack given (its first two frames the allocator's),
// is over the cap: noted, and reported where its stack is new or its size the largest yet.
static bool overTheCap(size_t size, void *const *frames, int depth)
{
    if (!capBytes || size <= capBytes || depth <= 2) return false;
    overCapCount++;
    int n = std::min(depth - 2, SITE_FRAMES);
    bool was = recording;
    recording = true;   // the table and the report are glibc's
    if (!overCap) overCap = hostNew<HostTable<size_t>>();
    size_t &most = (*overCap)[HostString((const char *)(frames + 2), n * sizeof(void *))];
    if (size > most) {
        most = size;
        fprintf(stderr, "cap: %zu bytes asked, over %zu%s, from", size, capBytes, capRefuses ? " (refused)" : "");
        writeFrames(stderr, frames, n + 2);
        fputc('\n', stderr);
    }
    recording = was;
    return capRefuses;
}

bool tlsfHeapCapRefuses(size_t size)
{
    if (!capBytes || size <= capBytes || recording) return false;
    std::lock_guard<std::recursive_mutex> guard(lock);
    void *frames[SITE_FRAMES + 2];
    bool was = recording;
    recording = true;   // backtrace's own allocations are glibc's
    int depth = backtrace(frames, SITE_FRAMES + 2);
    recording = was;
    return overTheCap(size, frames, depth);
}

void tlsfHeapCap(size_t bytes, bool refuse)
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    capBytes = bytes;
    capRefuses = refuse;
    bool was = recording;
    recording = true;
    hostDelete(overCap);
    overCap = nullptr;
    recording = was;
    overCapCount = 0;
}

long tlsfHeapOverCap()
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    return overCapCount;
}

static void noteSite(size_t size, void *const *frames, int depth)
{
    if (!sites || depth <= 2) return;
    int n = std::min(depth - 2, SITE_FRAMES);
    bool was = recording;
    recording = true;   // the table is glibc's
    Site &s = (*sites)[HostString((const char *)(frames + 2), n * sizeof(void *))];
    recording = was;
    if (!s.depth) {
        s.depth = n;
        memcpy(s.frames, frames + 2, n * sizeof(void *));
    }
    s.most = std::max(s.most, size);
    s.bytes += size;
    s.count++;
}

void tlsfHeapSites(const char *path)
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    bool was = recording;
    recording = true;
    if (path && sites)
        if (FILE *f = fopen(path, "w")) {
            for (const auto &[key, s] : *sites) {
                fprintf(f, "%zu\t%ld\t%zu", s.most, s.count, s.bytes);
                // writeFrames skips the allocator's two frames, which the key has left out.
                void *frames[SITE_FRAMES + 2] = {nullptr, nullptr};
                memcpy(frames + 2, s.frames, s.depth * sizeof(void *));
                writeFrames(f, frames, s.depth + 2);
                fputc('\n', f);
            }
            fclose(f);
        }
    if (!sites) sites = hostNew<HostTable<Site>>();
    else sites->clear();
    recording = was;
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
    noteSite(size, o.frames, o.depth);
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
    noteSite(size, frames, depth);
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
    return tlsfHeapStartRegions(&bytes, 1);
}

bool tlsfHeapStartRegions(const size_t *sizes, int count)
{
    if (count < 1 || count > MOST_REGIONS || tlsf) return false;
    // backtrace() loads libgcc's unwinder the first time; it does so now, from glibc's heap.
    void *frames[4];
    recording = true;
    backtrace(frames, 4);
    recording = false;
    // ESP-IDF's TLSF sizes its first-level index from the most it will hold; a pool that is not
    // a power of two can hold a block past that index (a 250K pool faulted as it was made), so
    // the most is the next power of two. Each region is given its control structure besides
    // its size, as the device's sizes are what each has free, and 16-byte boundaries.
    size_t most[MOST_REGIONS], bytes[MOST_REGIONS], total = 0;
    for (int i = 0; i < count; i++) {
        most[i] = 1;
        while (most[i] < sizes[i]) most[i] <<= 1;
        void *scratch = __libc_memalign(16, sizes[i] + 65536);
        if (!scratch) return false;
        tlsf_t t = tlsf_create_with_pool(scratch, sizes[i] + 65536, most[i]);
        size_t control = t ? tlsf_size(t) + tlsf_pool_overhead() : 0;
        __libc_free(scratch);
        if (!t) return false;
        bytes[i] = (sizes[i] + control + 15) & ~(size_t)15;
        total += bytes[i];
    }
    start = (char *)__libc_memalign(4096, total);
    if (!start) return false;
    end = start + total;
    grow();
    char *at = start;
    for (int i = 0; i < count; i++) {
        regions[i].start = at;
        regions[i].end = at + bytes[i];
        regions[i].tlsf = tlsf_create_with_pool(at, bytes[i], most[i]);
        if (!regions[i].tlsf) return false;
        at += bytes[i];
    }
    regionCount = count;
    tlsf = regions[0].tlsf;
    return true;
}

bool tlsfHeapStrictMode = false;
void tlsfHeapStrict(bool on) { tlsfHeapStrictMode = on; }
bool tlsfHeapIsStrict() { return tlsfHeapStrictMode; }

bool tlsfHeapActive() { return tlsf != nullptr; }
bool tlsfHeapOwns(const void *p) { return p >= (const void *)start && p < (const void *)end; }
size_t tlsfHeapUsable(void *p)
{
    AllocatorAtWork work;
    return tlsf_block_size(p);
}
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
    AllocatorAtWork work;
    if (tlsfHeapCapRefuses(size)) {
        if (refused) *refused = true;
        return nullptr;
    }
    if (size > stats.largestAsked) {
        stats.largestAsked = size;
        recording = true;   // backtrace's own allocations are glibc's
        stats.largestDepth = backtrace(stats.largestFrames, 16);
        recording = false;
    }
    // The device's blocks are aligned to 4 bytes (TLSF configured for a 32-bit chip), as these
    // are unless more is asked: aligned allocation asks TLSF for room for the gap besides,
    // which can take a request into the next size class, so that a free block the device's
    // malloc would use (114,688 bytes of pages from 115,616) was refused.
    void *p = nullptr;
    for (int i = 0; i < regionCount && !p; i++)
        p = align > 4 ? tlsf_memalign(regions[i].tlsf, align, size ? size : 1) : tlsf_malloc(regions[i].tlsf, size ? size : 1);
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
    AllocatorAtWork work;
    if (Origin *o = find(p)) {
        o->ptr = TOMB;
        count--;
    }
    account(p, false);
    tlsf_free(regionOf(p), p);
}

static size_t largestFree()
{
    size_t largest = 0;
    walkRegions([](void *, size_t size, int used, void *user) {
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
    AllocatorAtWork work;
    struct Sum { size_t free, largest; } sum{0, 0};
    walkRegions([](void *, size_t size, int used, void *user) {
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
    AllocatorAtWork work;
    recording = true; // the dump's own allocations, the file's buffer, are glibc's
    FILE *f = fopen(path, "w");
    if (f) {
        walkRegions([](void *ptr, size_t size, int used, void *user) {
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

// The access tracker (tlsfHeapAccessStart): each whole page of the heap, protected; a fault
// notes the page read (opened for reading) or written (opened), from the x86 fault's write bit.
// A fault inside the allocator (its walks of the heap, a block's header) opens the page only
// until the allocator returns, so its own reads are not counted as the program's.
static const size_t PAGE = 4096;
static size_t trackedPages = 0;
static uint8_t *pageState = nullptr;    // 0 untouched, 1 read, 2 written
static uint8_t *walked = nullptr;       // opened by the allocator, to be closed again
static size_t *walkedList = nullptr;
static size_t walkedCount = 0;
static std::atomic<bool> tracking{false};
static thread_local bool inAllocator = false;
static struct sigaction previousAction;

static int protectionOf(uint8_t state)
{
    return state == 2 ? PROT_READ | PROT_WRITE : state == 1 ? PROT_READ : PROT_NONE;
}

static void onFault(int, siginfo_t *info, void *context)
{
    char *at = (char *)info->si_addr;
    if (!tracking || at < start || at >= start + trackedPages * PAGE) {
        // Not the tracker's: the fault happens again under the handler before it.
        sigaction(SIGSEGV, &previousAction, nullptr);
        return;
    }
    size_t i = (size_t)(at - start) / PAGE;
    char *page = start + i * PAGE;
    if (inAllocator) {
        if (!walked[i]) {
            walked[i] = 1;
            walkedList[walkedCount++] = i;
        }
        mprotect(page, PAGE, PROT_READ | PROT_WRITE);
        return;
    }
    bool write = ((ucontext_t *)context)->uc_mcontext.gregs[REG_ERR] & 2;
    if (write) pageState[i] = 2;
    else if (pageState[i] < 1) pageState[i] = 1;
    mprotect(page, PAGE, protectionOf(pageState[i]));
}

AllocatorAtWork::AllocatorAtWork() : was(inAllocator) { inAllocator = true; }
AllocatorAtWork::~AllocatorAtWork()
{
    inAllocator = was;
    if (was || !tracking) return;
    for (size_t k = 0; k < walkedCount; k++) {
        size_t i = walkedList[k];
        walked[i] = 0;
        mprotect(start + i * PAGE, PAGE, protectionOf(pageState[i]));
    }
    walkedCount = 0;
}

// At each tick (tlsfHeapAccessTick, once an operation such as a page turn), the pages touched
// since the last are counted (read, or written) and closed again, so a page's counts say how
// many operations used it.
static uint32_t *readTicks = nullptr, *writeTicks = nullptr;
static uint32_t ticks = 0;

void tlsfHeapAccessTick()
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    if (!tracking) return;
    for (size_t i = 0; i < trackedPages; i++) {
        if (pageState[i] == 2) writeTicks[i]++;
        else if (pageState[i] == 1) readTicks[i]++;
        pageState[i] = 0;
    }
    ticks++;
    mprotect(start, trackedPages * PAGE, PROT_NONE);
}

void tlsfHeapAccessStart()
{
    if (!tlsf) return;
    std::lock_guard<std::recursive_mutex> guard(lock);
    if (tracking) return;
    if (!pageState) {
        // Only whole pages: the last part page may hold the C library's own data.
        trackedPages = (size_t)(end - start) / PAGE;
        pageState = (uint8_t *)__libc_calloc(trackedPages, 1);
        walked = (uint8_t *)__libc_calloc(trackedPages, 1);
        walkedList = (size_t *)__libc_calloc(trackedPages, sizeof(size_t));
        readTicks = (uint32_t *)__libc_calloc(trackedPages, sizeof(uint32_t));
        writeTicks = (uint32_t *)__libc_calloc(trackedPages, sizeof(uint32_t));
    }
    memset(pageState, 0, trackedPages);
    memset(readTicks, 0, trackedPages * sizeof(uint32_t));
    memset(writeTicks, 0, trackedPages * sizeof(uint32_t));
    ticks = 0;
    struct sigaction action = {};
    action.sa_sigaction = onFault;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);
    sigaction(SIGSEGV, &action, &previousAction);
    tracking = true;
    mprotect(start, trackedPages * PAGE, PROT_NONE);
}

void tlsfHeapAccessDump(const char *path)
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    if (!tracking) return;
    tracking = false;
    mprotect(start, trackedPages * PAGE, PROT_READ | PROT_WRITE);
    sigaction(SIGSEGV, &previousAction, nullptr);
    recording = true;   // the file's buffer is glibc's
    if (FILE *f = fopen(path, "w")) {
        fprintf(f, "# start %lu ticks %u\n", (unsigned long)(uintptr_t)start, ticks);
        for (size_t i = 0; i < trackedPages; i++)
            if (readTicks[i] || writeTicks[i]) fprintf(f, "%zu\t%u\t%u\n", i * PAGE, readTicks[i], writeTicks[i]);
        fclose(f);
    }
    recording = false;
}

void tlsfHeapTouch(const void *p, size_t n, bool write)
{
    if (!tracking || !n) return;
    char *from = (char *)p, *to = from + n;
    if (to <= start || from >= end) return;
    if (from < start) from = start;
    if (to > end) to = end;
    for (char *c = from - (size_t)(from - start) % PAGE; c < to; c += PAGE) {
        volatile char *v = c < from ? from : c;
        char value = *v;
        if (write) *v = value;
    }
}
