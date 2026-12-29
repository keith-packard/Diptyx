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

#include "allocation.h"
#include "board.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "../components/tlsf/include/tlsf.h"   // the firmware's copy, under its own names
#if defined(__SANITIZE_ADDRESS__)
#include <sanitizer/asan_interface.h>
#endif

static const char *TAG = "memory";

// Every cache's (fonts, faces, shaped words, style sheets, the cache pool, the reader's).
static Memory::Releaser releasers[8];
static int releaserCount = 0;
static TaskHandle_t mainTask = nullptr;

// Pools' blocks freed on another task, for the main task to give back to their pools: only the
// main task allocates from a pool (Pool::allocate), and a pool takes no lock, so a block given
// back from another task while the main task allocated would break it (as the simulator's
// command thread once did, 5f6d2781). No task but the main one frees a pool's block today;
// one that does has it queued here, under a lock, and the main task gives the queue back at
// its next allocation or free and as a mode changes. A full queue leaves the block held, its
// page with it, until its pool ends, which is logged.
static constexpr int DEFERRED_MOST = 16;
static void *deferred[DEFERRED_MOST];
static std::atomic<int> deferredCount{0};   // read without the lock only to see whether any are queued
static int deferredLost = 0;
static portMUX_TYPE deferredLock = portMUX_INITIALIZER_UNLOCKED;

static bool deferFree(void *block)
{
    taskENTER_CRITICAL(&deferredLock);
    int n = deferredCount.load();
    bool queued = n < DEFERRED_MOST;
    if (queued) {
        deferred[n] = block;
        deferredCount = n + 1;
    } else deferredLost++;
    taskEXIT_CRITICAL(&deferredLock);
    return queued;
}

static void giveDeferred()
{
    void *taken[DEFERRED_MOST];
    taskENTER_CRITICAL(&deferredLock);
    int n = deferredCount.load(), lost = deferredLost;
    memcpy(taken, deferred, n * sizeof taken[0]);
    deferredCount = 0;
    deferredLost = 0;
    taskEXIT_CRITICAL(&deferredLock);
    for (int i = 0; i < n; i++) Memory::Pool::give(taken[i]);
    if (lost) ESP_LOGE("memory", "%d blocks freed on another task, past the queue's %d: held until their pools end", lost, DEFERRED_MOST);
}

static std::atomic<uint32_t> countdown{0};    // allocations until an injected failure
static std::atomic<bool> mainOnly{false};
static std::atomic<uint32_t> failed{0};
static std::atomic<uint32_t> allocated{0};   // operator new's calls, for tests
// Other tasks' requests that the main task give way (release), each a number; the last the
// main task served, and whether serving it freed anything.
static std::atomic<uint32_t> asked{0};
static std::atomic<uint32_t> answered{0};
static std::atomic<bool> answeredFreed{false};
static void (*waker)() = nullptr;
// How long another task waits for the main task to give way before failing.
static const int REQUEST_WAIT_MS = 2000;

void Memory::onShortage(Releaser releaser)
{
    if (releaserCount < (int)(sizeof releasers / sizeof releasers[0])) releasers[releaserCount++] = releaser;
    else ESP_LOGE(TAG, "no room for another releaser: its cache will not give way");
}

static bool releaseHere()
{
    bool freed = false;
    for (int i = 0; i < releaserCount; i++) freed |= releasers[i]();
    return freed;
}

// On the main task, the requests from other tasks not yet served, when its caches are not
// being changed: at its next allocation, or when the main loop wakes (serveRequests).
static void serveAsked()
{
    uint32_t want = asked.load();
    if (want == answered.load()) return;
    answeredFreed = releaseHere();
    answered = want;
}

void Memory::serveRequests()
{
    if (xTaskGetCurrentTaskHandle() == mainTask) serveAsked();
}

void Memory::setWaker(void (*wake)()) { waker = wake; }

bool Memory::release()
{
    if (xTaskGetCurrentTaskHandle() == mainTask) return releaseHere();
    // The caches are the main task's, so another task asks it to give way, waking its loop,
    // and waits for the answer: served as soon as it allocates or its loop wakes, unless it
    // is itself waiting on this task (a lock this task holds), which the wait's end covers.
    if (!mainTask || !releaserCount) return false;
    uint32_t ticket = asked.fetch_add(1) + 1;
    if (waker) waker();
    TickType_t asked = xTaskGetTickCount(), until = asked + pdMS_TO_TICKS(REQUEST_WAIT_MS);
    while ((int32_t)(answered.load() - ticket) < 0) {
        if ((int32_t)(xTaskGetTickCount() - until) >= 0) {
            ESP_LOGW(TAG, "The main task did not give way within %d ms", REQUEST_WAIT_MS);
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    bool freed = answeredFreed;
    ESP_LOGI(TAG, "The main task gave way in %u ms, %s", (unsigned)pdTICKS_TO_MS(xTaskGetTickCount() - asked),
             freed ? "freeing memory" : "with nothing to free");
    return freed;
}

void *Memory::allocate(size_t bytes, uint32_t caps)
{
    if (xTaskGetCurrentTaskHandle() == mainTask) serveAsked();
    void *p = caps ? heap_caps_malloc(bytes, caps) : malloc(bytes);
    if (!p && bytes && release()) p = caps ? heap_caps_malloc(bytes, caps) : malloc(bytes);
    // Counted as operator new's are, so work that asks whether memory ran out (a picture's
    // master, a chapter's compiling) knows of a C library's shortage too: stb_image's, which
    // made masters of pictures that "decoded to nothing" and so were left out for good.
    if (!p && bytes) failed++;
    return p;
}

// A realloc that fails leaves the block as it was, so it is asked for again; GCC takes the
// second call for a use after the first freed it.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wuse-after-free"
void *Memory::reallocate(void *old, size_t bytes)
{
    void *p = realloc(old, bytes);
    if (!p && bytes && release()) p = realloc(old, bytes);
    if (!p && bytes) failed++;   // as Memory::allocate counts them
    return p;
}
#pragma GCC diagnostic pop

// ---- Pages (allocation.h) ----

// The pages, in a few spans of the heap's memory, each its pages in order.
static const int MOST_PAGES = 64;
static const int MOST_SPANS = 8;
struct Span {
    uint8_t *start;
    int first, count;   // its first page's number, and its pages
};
static Span spans[MOST_SPANS];
static int spanCount = 0, pageTotal = 0;

// Each page: free, or a pool's, in a segment, the pages added to its TLSF heap as one pool,
// whose first page holds the segment's length and its blocks held.
struct PageInfo {
    int8_t slot = -1;      // its pool's slot, or -1 when free
    uint8_t length = 0;    // on a segment's first page, its pages
    uint16_t first = 0;    // its segment's first page
    uint16_t blocks = 0;   // on a segment's first page, its blocks held
};
static PageInfo pageInfo[MOST_PAGES];

static uint8_t *pageAddress(int page)
{
    for (int i = 0; i < spanCount; i++)
        if (page >= spans[i].first && page < spans[i].first + spans[i].count)
            return spans[i].start + (size_t)(page - spans[i].first) * Memory::PAGE;
    return nullptr;
}

static int pageOf(const void *block)
{
    const uint8_t *p = static_cast<const uint8_t *>(block);
    for (int i = 0; i < spanCount; i++)
        if (p >= spans[i].start && p < spans[i].start + (size_t)spans[i].count * Memory::PAGE)
            return spans[i].first + (int)((p - spans[i].start) / Memory::PAGE);
    return -1;
}

// Each pool's TLSF heap, in a slot of its own, so that when a pool ends with blocks held, the
// heap that holds them stays until they are freed (draining): the six that last (lasting,
// kept, faces, json, xml, view), the mode's (menus or book), two for arenas, which nest (a
// picture's within a compile), and one for a mode ended with blocks held.
static const int SLOTS = 10;
static const size_t MOST_SEGMENT = 128 * 1024;   // the most a block of a pool may hold
struct Slot {
    alignas(8) uint8_t control[256 * sizeof(void *)];   // TLSF's control: 920 bytes, or 1,788 with 64-bit pointers
    tlsf_t tlsf = nullptr;
    Memory::Pool *pool = nullptr;   // null: free, or draining when inUse
    bool inUse = false;
    int pages = 0;                  // its pages
    int blocks = 0;                 // its blocks held
    size_t use = 0;                 // their bytes
    int spare = -1;                 // an empty page kept for its next block, or -1
};
static Slot slots[SLOTS];

// The pool the main task's allocations come from (the mode's, with none).
static Memory::Pool *currentPool = nullptr;

Memory::Pool Memory::lasting("lasting");
Memory::Pool Memory::kept("kept");
Memory::Pool Memory::faces("faces");
Memory::Pool Memory::json("json");
Memory::Pool Memory::xml("xml");
Memory::Pool Memory::menus("menus");
Memory::Pool Memory::book("book");
// The mode's pool (enterMode): lasting until the first mode.
static Memory::Pool *modeOf = &Memory::lasting;

#if defined(__linux__)
// On a computer (the simulator), an address in the program counted from its start, as
// addr2line takes it, so it can be looked up whatever the program was loaded at.
extern "C" char __executable_start;
#endif

#if defined(DIPTYX_SIMULATOR) && defined(__linux__)
// TEMPORARY: in the simulator, each block's call stack and pool, in a table of its own (it may
// not allocate), for reportHeld: a block's caller is mostly the C++ library's.
#include <execinfo.h>
#ifdef HAVE_TLSF
#include "tlsfHeap.h"
#endif
namespace {
struct BlockStack {
    const void *block;
    int slot;   // its pool's slot, or -1 once freed
    void *frames[24];
    int depth;
};
BlockStack blockStacks[1 << 16];
BlockStack &stackSlot(const void *block)
{
    size_t at = ((uintptr_t)block >> 3) & ((1 << 16) - 1);
    for (int probe = 0; probe < 16; probe++) {
        BlockStack &s = blockStacks[(at + probe) & ((1 << 16) - 1)];
        if (s.block == block || !s.block) return s;
    }
    return blockStacks[at];
}
void recordStack(const void *block, int slot)
{
    BlockStack &s = stackSlot(block);
    s.block = block;
    s.slot = slot;
    s.depth = backtrace(s.frames, 24);
#ifdef HAVE_TLSF
    tlsfHeapTraceNote(tlsf_block_size(const_cast<void *>(block)), s.frames, s.depth);   // the allocation fence's trace
#endif
}
void forgetStack(const void *block)
{
    BlockStack &s = stackSlot(block);
    if (s.block == block) s.slot = -1;
}
// Each block of slot's pool held, to path, in the simulator's heap dumps' form (tlsfHeap.h):
// offset, size, "used", mark 0, then its stack's frames as the program and an offset in it.
void dumpPool(int slot, const char *path)
{
    FILE *f = fopen(path, "w");
    if (!f) return;
    for (const BlockStack &s : blockStacks) {
        if (!s.block || s.slot != slot) continue;
        fprintf(f, "%ld\t%u\tused\t0", (long)(uintptr_t)s.block, (unsigned)tlsf_block_size(const_cast<void *>(s.block)));
        for (int i = 2; i < s.depth; i++)
            fprintf(f, "\tduodecimo-simulator+%#lx", (unsigned long)((uintptr_t)s.frames[i] - (uintptr_t)&__executable_start));
        fprintf(f, "\n");
    }
    // Its free blocks, segment by segment, with the segment's first page as their mark.
    for (int page = 0; page < pageTotal; page++) {
        if (pageInfo[page].slot != slot || pageInfo[page].first != page) continue;
        struct Walk { FILE *f; int page; } walk{f, page};
        tlsf_walk_pool(pageAddress(page), [](void *block, size_t size, int used, void *user) {
            Walk &w = *static_cast<Walk *>(user);
            if (!used) fprintf(w.f, "%ld\t%u\tfree\t%d\n", (long)(uintptr_t)block, (unsigned)size, w.page);
            return true;
        }, &walk);
    }
    fclose(f);
}
// POOL_PEAK_DUMP=DIR: each pool dumped to DIR/NAME.tsv at each new peak of its blocks' bytes,
// 4 KB past the last, so the file left shows what it held at its highest.
void peakDump(const char *name, int slot, size_t use)
{
    static const char *dir = getenv("POOL_PEAK_DUMP");
    // By pool name, not slot: a job's arena is made anew in whatever slot is free, and its
    // smaller peak rewrote the file of a larger one before it.
    static const char *names[SLOTS * 2];
    static size_t dumped[SLOTS * 2];
    static bool dumping = false;   // writing the file may allocate
    if (!dir || dumping) return;
    int at = -1;
    for (int i = 0; i < SLOTS * 2 && at < 0; i++)
        if (!names[i] || !strcmp(names[i], name)) at = i;
    if (at < 0) return;
    names[at] = name;
    if (use < dumped[at] + 4096) return;
    dumped[at] = use;
    dumping = true;
    char path[512];
    snprintf(path, sizeof path, "%s/%s.tsv", dir, name);
    dumpPool(slot, path);
    dumping = false;
}
// Each pool in use dumped to DIR/NAME.tsv; a second of a name (an arena nested in another)
// to DIR/NAME-2.tsv, and so on.
void dumpEachPool(const char *dir)
{
    for (int i = 0; i < SLOTS; i++) {
        if (!slots[i].inUse) continue;
        const char *name = slots[i].pool ? slots[i].pool->name : "draining";
        int same = 1;
        for (int j = 0; j < i; j++)
            if (slots[j].inUse && !strcmp(slots[j].pool ? slots[j].pool->name : "draining", name)) same++;
        char path[512];
        if (same > 1) snprintf(path, sizeof path, "%s/%s-%d.tsv", dir, name, same);
        else snprintf(path, sizeof path, "%s/%s.tsv", dir, name);
        dumpPool(i, path);
    }
}
// OOM_POOLS=DIR: each pool dumped at the first allocation that fails, so the files show what
// the pools held then.
void failDump()
{
    if (const char *dir = getenv("OOM_POOLS")) dumpEachPool(dir);
}
void printHeld(const char *where, int slot)
{
    int shown = 0;
    for (const BlockStack &s : blockStacks) {
        if (!s.block || s.slot != slot || shown++ >= 24) continue;
        char line[512];
        int at = 0;
        for (int i = 2; i < s.depth && at < (int)sizeof line - 12; i++)
            at += snprintf(line + at, sizeof line - at, " %lx", (unsigned long)((uintptr_t)s.frames[i] - (uintptr_t)&__executable_start));
        ESP_LOGW(TAG, "%s: held, %u bytes: stack:%s", where, (unsigned)tlsf_block_size(const_cast<void *>(s.block)), line);
    }
}
}
void Memory::Pool::dumpAll(const char *dir) { dumpEachPool(dir); }
#else
static void recordStack(const void *, int) {}
static void forgetStack(const void *) {}
// Without the simulator's stacks, each block of slot's pool held, by its size and its first
// bytes, which mostly say what it is (a string's text, an object's vtable, a path): walked
// through the pool's segments, the first 24.
static void printHeld(const char *where, int slot)
{
    struct Walk { const char *where; int shown; } walk{where, 0};
    for (int page = 0; page < pageTotal; page++) {
        if (pageInfo[page].slot != slot || pageInfo[page].first != page) continue;
        tlsf_walk_pool(pageAddress(page), [](void *block, size_t size, int used, void *user) {
            Walk &w = *static_cast<Walk *>(user);
            if (!used || w.shown++ >= 24) return true;
            const uint8_t *b = static_cast<const uint8_t *>(block);
            char hex[16 * 3 + 1], text[17];
            for (int i = 0; i < 16; i++) {
                uint8_t c = i < (int)size ? b[i] : 0;
                snprintf(hex + 3 * i, 4, "%02x ", c);
                text[i] = c >= 0x20 && c < 0x7f ? (char)c : '.';
            }
            text[16] = 0;
            ESP_LOGW(TAG, "%s: held, %u bytes at %p: %s|%s|", w.where, (unsigned)size, block, hex, text);
            return true;
        }, &walk);
    }
}
static void peakDump(const char *, int, size_t) {}
static void failDump() {}
#endif

bool Memory::startPages(size_t reserve)
{
    if (BOARD_PSRAM || pageTotal) return pageTotal > 0;
    // The largest pieces of the heap, until what is left is the reserve: the other tasks and
    // the C library have the smaller pieces.
    while (spanCount < MOST_SPANS && pageTotal < MOST_PAGES) {
        size_t free = heap_caps_get_free_size(MALLOC_CAP_8BIT);
        size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
        if (free < reserve + PAGE) break;
        size_t want = std::min(largest, free - reserve);
        int count = std::min((int)(want / PAGE), MOST_PAGES - pageTotal);
        if (count < 1) break;
        uint8_t *start = static_cast<uint8_t *>(heap_caps_malloc((size_t)count * PAGE, MALLOC_CAP_8BIT));
        if (!start) break;
        spans[spanCount++] = {start, pageTotal, count};
        pageTotal += count;
    }
    ESP_LOGI(TAG, "%d pages of %u bytes in %d spans; the heap keeps %u bytes", pageTotal, (unsigned)PAGE, spanCount,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT));
    return pageTotal > 0;
}

// The pages of a new segment of length pages, all free and in one span: from the top of
// memory, or the bottom; -1 if there are none.
static int freeRun(int length, bool high)
{
    for (int s = high ? spanCount - 1 : 0; high ? s >= 0 : s < spanCount; s += high ? -1 : 1) {
        const Span &span = spans[s];
        int run = 0;
        for (int i = 0; i < span.count; i++) {
            int page = high ? span.first + span.count - 1 - i : span.first + i;
            run = pageInfo[page].slot < 0 ? run + 1 : 0;
            if (run == length) return high ? page : page - length + 1;
        }
    }
    return -1;
}

// Give a segment's pages back, its heap's pool removed.
static void removeSegment(Slot &slot, int first)
{
    int length = pageInfo[first].length;
    tlsf_remove_pool(slot.tlsf, pageAddress(first));
    for (int i = 0; i < length; i++) pageInfo[first + i] = PageInfo();
    slot.pages -= length;
    if (slot.spare == first) slot.spare = -1;
}

#ifdef DIPTYX_SIMULATOR
// The simulator's budget survey (Memory::Pool::report): each kind of pool's most pages and
// bytes and what it spilled, by name, over the whole run (a layout's arena is made anew for
// each, so a pool's own counts are not enough); and every kind's pages at the moment the
// fewest pages were free, which is what a budget table must fit within.
namespace {
struct Survey {
    const char *name;
    int mostPages;
    size_t mostUse;
    uint32_t spills;
    int pagesAtFullest;
};
Survey surveys[24];
int surveyCount = 0;
int fewestFree = 1 << 30;
Survey &surveyOf(const char *name)
{
    for (int i = 0; i < surveyCount; i++)
        if (!strcmp(surveys[i].name, name)) return surveys[i];
    if (surveyCount < 24) {
        surveys[surveyCount] = {name, 0, 0, 0, 0};
        return surveys[surveyCount++];
    }
    return surveys[23];
}
}
#endif

#ifdef DIPTYX_SIMULATOR
// What a pool refusing at its cap asked of the caches, for the refusal's line: 2, they were
// asked and freed nothing; 3, they gave way and there was still no room; 4, a cache's own
// addition, which asks none (memoryCacheAllocate).
static int releaseSeen = 0;
#endif

struct Memory::PoolAccess {
    static Slot *slotOf(const Pool &pool) { return pool.slot >= 0 ? &slots[pool.slot] : nullptr; }
    static void used(Pool &pool, const Slot &s)
    {
        pool.mostPages = std::max(pool.mostPages, s.pages);
        pool.mostUse = std::max(pool.mostUse, s.use);
#ifdef DIPTYX_SIMULATOR
        Survey &survey = surveyOf(pool.name);
        survey.mostPages = std::max(survey.mostPages, s.pages);
        survey.mostUse = std::max(survey.mostUse, s.use);
        int free = Pool::freePages();
        if (free < fewestFree) {
            fewestFree = free;
            for (int i = 0; i < surveyCount; i++) surveys[i].pagesAtFullest = 0;
            for (const Slot &t : slots)
                if (t.inUse) surveyOf(t.pool ? t.pool->name : "(ended, draining)").pagesAtFullest += t.pages;
        }
#endif
    }
    static void spill(Pool &pool, size_t bytes)
    {
        pool.spilled++;
        pool.largestSpilled = std::max(pool.largestSpilled, bytes);
#ifdef DIPTYX_SIMULATOR
        Survey &survey = surveyOf(pool.name);
        survey.spills++;
        // Which pool refused, the first few times (DUODECIMO_REFUSAL_TRACE=N: the first N, with
        // their calls, whatever their size); and with $POOL_REFUSED_DUMP=DIR:NAME, the pools
        // dumped (DIR/POOL.tsv) at NAME's first refusal.
        static const int tracing = getenv("DUODECIMO_REFUSAL_TRACE") ? atoi(getenv("DUODECIMO_REFUSAL_TRACE")) : 0;
        const Slot *s = slotOf(pool);
        if (survey.spills <= std::max(4, tracing))
            ESP_LOGW(TAG, "pool %s refused %u bytes: %d of its %d pages, %u bytes in use; caches %s", pool.name,
                     (unsigned)bytes, s ? s->pages : 0, pool.pageLimit, s ? (unsigned)s->use : 0u,
                     releaseSeen == 2   ? "asked, freed nothing"
                     : releaseSeen == 3 ? "gave way, still no room"
                     : releaseSeen == 4 ? "a cache's addition, not asked"
                                        : "not asked");
        releaseSeen = 0;
#ifdef __linux__
        // A large refusal's calls, the first few, as offsets for addr2line: a refusal is no
        // failure (its caller may manage without), so failDump's trace does not show it.
        if ((bytes > 4096 && survey.spills <= 4) || survey.spills <= tracing) {
            void *frames[16];
            int depth = backtrace(frames, 16);
            char line[16 * 12 + 1], *at = line;
            line[0] = 0;
            for (int i = 1; i < depth; i++)
                at += snprintf(at, line + sizeof line - at, " %#lx",
                               (unsigned long)((uintptr_t)frames[i] - (uintptr_t)&__executable_start));
            ESP_LOGW(TAG, "refused allocation's calls:%s", line);
        }
        static const char *dump = getenv("POOL_REFUSED_DUMP");
        if (dump && survey.spills == 1) {
            const char *colon = strrchr(dump, ':');
            if (colon && !strcmp(colon + 1, pool.name)) {
                std::string dir(dump, colon - dump);
                dumpEachPool(dir.c_str());
            }
        }
#endif
#endif
    }
};

Memory::Pool::Pool(const char *name) : name(name) {}

Memory::Pool::~Pool() { end(); }

int Memory::Pool::end()
{
    if (currentPool == this) currentPool = nullptr;
    if (slot < 0) return 0;
    Slot &s = slots[slot];
    int held = s.blocks;
    if (s.spare >= 0) removeSegment(s, s.spare);
    if (s.blocks == 0) {
        s = Slot();
    } else {
        // Its blocks outlived it: their pages, and its heap, stay until they are freed.
        ESP_LOGW(TAG, "%s ended with %d blocks held: %d pages are kept until they are freed", name, s.blocks, s.pages);
        static int reported = 0;   // the first few pools' only, as each may log 24 blocks
        if (reported++ < 12) reportHeld("outlived its pool");
        s.pool = nullptr;
    }
    slot = -1;
    return held;
}

Memory::Pool &Memory::modePool() { return *modeOf; }

int Memory::enterMode(Pool &mode)
{
    Pool *was = modeOf;
    modeOf = &mode;
    if (!pageTotal) return 0;
    giveDeferred();
    int left = 0;
    // A mode entered again (one book after another) starts afresh too. One whose blocks are
    // not all freed keeps its heap and their pages, its next visit going on in them, rather
    // than draining in a slot of its own: a few blocks never freed, each left a slot draining,
    // and once the slots ran out a book's pool had none and took from the heap.
    if (was != &lasting) {
        if (int held = was->held()) {
            ESP_LOGW(TAG, "%s ends with %d blocks held, kept for its next visit", was->name, held);
            was->reportHeld("left by its mode");
            left += held;
        } else {
            was->end();
        }
    }
    // The pools of no one mode: by now each mode has let go of what it put in them.
    for (Pool *pool : {&kept, &faces, &json, &xml})
        if (int held = pool->held()) {
            ESP_LOGW(TAG, "%s holds %d blocks as %s begins", pool->name, held, mode.name);
            pool->reportHeld("left at a change of mode");
            left += held;
        }
    // What lasts is made at startup; a change of mode adds none.
    static int lastingHeld = -1;
    int now = lasting.held();
    if (lastingHeld >= 0 && now > lastingHeld) {
        ESP_LOGW(TAG, "lasting holds %d blocks more than at the last change of mode", now - lastingHeld);
        left += now - lastingHeld;
    }
    lastingHeld = now;
    ESP_LOGI(TAG, "mode: %s, from %s, %d blocks left", mode.name, was->name, left);
    Pool::report();
    return left;
}

// Without PSRAM, each pool's most pages: the budget table. Every component's blocks come from a
// pool of its own (Memory::heapAllowed), and the pools present at once in each phase fit the
// pages, 15 since the fonts' own memory came out of the heap (the point store, the glyph
// ring, and FreeType's hint slot, 16 KB; 17 before): always lasting (with an open book's
// view), faces, kept, and the mode's (9); then, laying a chapter out, xml and the layout's
// arena (6); or making a picture's master, picture (6). The faces pool gave the two pages:
// it no longer holds a glyph's points, its coverage, a size's hinting state, the
// interpreter's stack, or a face's control values, and over 142 books its most was 15.9 KB
// at a cap of two pages, where one page left text set in other faces (2026-12-29). (Compiling a chapter, xml and compile, went with the compiler, 2026-12-28.) A pool at its cap makes room within its own pages, its caches
// giving way, else refuses: what it holds is what a component must fit, by construction.
// Measured unbounded (2026-12-27, the real and TrueType books): lasting 3 to 5, faces 4 to 6,
// kept 2 to 4, book 3 to 4, xml 2 to 4, arena 2 to 3, compile 6 to 7, picture 10 to 11.
static const struct {
    const char *name;
    int pages;
} POOL_CAPS[] = {
    {"lasting", 2}, {"faces", 2}, {"kept", 2}, {"menus", 3}, {"book", 3}, {"json", 1},
    {"xml", 3},     {"arena", 3}, {"picture", 6},
};

bool Memory::Pool::bind()
{
#ifdef DIPTYX_SIMULATOR
    // $DUODECIMO_UNCAPPED: no caps, for checking on a large heap that a change keeps the pages.
    static const bool uncapped = getenv("DUODECIMO_UNCAPPED") != nullptr;
#else
    static const bool uncapped = false;
#endif
    if (!BOARD_PSRAM && !pageLimit && !uncapped) {
        for (const auto &cap : POOL_CAPS)
            if (!strcmp(cap.name, name)) pageLimit = cap.pages;
#ifdef DIPTYX_SIMULATOR
        // $DUODECIMO_CAPS=NAME=PAGES,...: caps tried in place of the table's.
        if (const char *caps = getenv("DUODECIMO_CAPS")) {
            size_t length = strlen(name);
            for (const char *at = caps; *at; at += strcspn(at, ","), at += *at == ',')
                if (!strncmp(at, name, length) && at[length] == '=') pageLimit = atoi(at + length + 1);
        }
#endif
        if (!pageLimit) ESP_LOGE(TAG, "%s: a pool with no cap in the budget table (POOL_CAPS)", name);
    }
    for (int i = 0; i < SLOTS; i++)
        if (!slots[i].inUse) {
            Slot &s = slots[i];
            s = Slot();
            s.tlsf = tlsf_create(s.control, MOST_SEGMENT);
            if (!s.tlsf || tlsf_size(s.tlsf) > sizeof s.control) {
                ESP_LOGE(TAG, "%s: no TLSF heap", name);
                return false;
            }
            s.inUse = true;
            s.pool = this;
            slot = i;
            return true;
        }
    ESP_LOGE(TAG, "%s: no slot for its heap", name);
    return false;
}

// Under AddressSanitizer (the simulator's sanitized build), a pool's freed blocks are
// poisoned, so a block used after it is freed is caught there, as one of the heap's is; TLSF,
// which keeps its lists inside free blocks, is built without the sanitizer.
#if defined(__SANITIZE_ADDRESS__)
static void poison(void *block, size_t bytes) { ASAN_POISON_MEMORY_REGION(block, bytes); }
static void unpoison(void *block, size_t bytes) { ASAN_UNPOISON_MEMORY_REGION(block, bytes); }
#else
static void poison(void *, size_t) {}
static void unpoison(void *, size_t) {}
#endif

static void checkPool(tlsf_t tlsf, const char *where, size_t bytes);

static bool outsidePools = false;
bool Memory::heapAllowed()
{
    return !(pageTotal && !outsidePools && mainTask && xTaskGetCurrentTaskHandle() == mainTask);
}

// The heap's block for an allocator whose pool refused, where it may have one (heapAllowed);
// else the refusal counted, as Memory::allocate counts its failures.
static void *heapOtherwise(size_t bytes)
{
    if (Memory::heapAllowed()) return Memory::allocate(bytes);
    if (bytes) failed++;
    return nullptr;
}

#ifdef DIPTYX_SIMULATOR
// The simulator's spill survey (tools/simulator/host/heap.cpp): whether an allocation now
// belongs to a pool, made on the main task while the pages run, outside OutsidePools.
extern "C" bool memorySpillWatched(void) { return !Memory::heapAllowed(); }
#endif
#if defined(DIPTYX_SIMULATOR) && defined(HAVE_TLSF)
extern "C" void tlsfSpillReport(void);
#endif
// Each block taken within a no-allocation scope, counted (Memory::NoAllocation, below).
#ifdef DIPTYX_SIMULATOR
static void noteNoAllocation(size_t bytes);
#else
static void noteNoAllocation(size_t) {}
#endif
Memory::OutsidePools::OutsidePools() : was(outsidePools) { outsidePools = true; }
Memory::OutsidePools::~OutsidePools() { outsidePools = was; }

void *Memory::Pool::allocate(size_t bytes, bool giveWay)
{
    if (!pageTotal || xTaskGetCurrentTaskHandle() != mainTask) return nullptr;
    noteNoAllocation(bytes);
    if (deferredCount) giveDeferred();
    if (slot < 0 && !bind()) return nullptr;
#ifdef HAVE_TLSF
    // The simulator's cap on a single request (tlsfHeapCap), which a pool's blocks are under
    // as the heap's are.
    if (tlsfHeapCapRefuses(bytes)) {
        PoolAccess::spill(*this, bytes);
        return nullptr;
    }
#endif
    Slot &s = slots[slot];
    checkPool(s.tlsf, "before making", bytes);
    void *block = tlsf_malloc(s.tlsf, bytes);
    // Else a page more, or a run of them for a larger block; once more after the caches
    // give way, which may free pages.
    int more = 0;   // a page more, for a request TLSF's rounding put past its segment
    for (int tries = 0; !block && tries < 2; tries++) {
        size_t need = bytes + tlsf_pool_overhead() + 4 * tlsf_alloc_overhead() + 16;
        int length = (int)((need + PAGE - 1) / PAGE) + more;
        if ((size_t)length * PAGE > MOST_SEGMENT) break;
        if (pageLimit && s.pages + length > pageLimit) {
            // At its limit: room made within its own pages, once.
#ifdef DIPTYX_SIMULATOR
            releaseSeen = giveWay ? 2 : 4;
#endif
            if (tries == 0 && giveWay && release()) {
#ifdef DIPTYX_SIMULATOR
                releaseSeen = 3;
#endif
                block = tlsf_malloc(s.tlsf, bytes);
                continue;
            }
            break;
        }
        int first = freeRun(length, high);
        if (first < 0) {
            if (tries == 0 && giveWay && release()) continue;
            break;
        }
        if (!tlsf_add_pool(s.tlsf, pageAddress(first), (size_t)length * PAGE)) break;
        for (int i = 0; i < length; i++) pageInfo[first + i] = {(int8_t)slot, 0, (uint16_t)first, 0};
        pageInfo[first].length = (uint8_t)length;
        s.pages += length;
        block = tlsf_malloc(s.tlsf, bytes);
        if (!block) {
            // TLSF looks for a request rounded up to its size class (to 256 bytes between 4
            // and 8 KB), which can pass the segment's room: a request just under a page found
            // no room in a page of its own, and the page, holding no block, was never given
            // back, so the pool kept it empty while it lived (What If? on the X3's model, its
            // layout arena 4 empty pages). The segment given back, and one a page longer tried.
            removeSegment(s, first);
            if (!more) {
                more = 1;
                tries--;
            }
        }
    }
    if (!block) {
        PoolAccess::spill(*this, bytes);
        return nullptr;
    }
    unpoison(block, tlsf_block_size(block));
    checkPool(s.tlsf, "making", bytes);
    int first = pageInfo[pageOf(block)].first;
    pageInfo[first].blocks++;
    if (s.spare == first) s.spare = -1;
    s.blocks++;
    s.use += tlsf_block_size(block);
    PoolAccess::used(*this, s);
    recordStack(block, slot);
    peakDump(name, slot, s.use);
    return block;
}

Memory::Pool::Use::Use(Pool &pool) : was(currentPool) { currentPool = &pool; }
Memory::Pool::Use::~Use() { currentPool = was; }

void *Memory::Pool::take(size_t bytes)
{
    if (outsidePools) return nullptr;   // the heap's, as the caller then takes it from there
    return (currentPool ? currentPool : modeOf)->allocate(bytes);
}

#ifdef DIPTYX_SIMULATOR
// $DUODECIMO_POOL_CHECK: a pool's heap checked whole before and after each of its blocks is
// made or let go, stopping at the first that finds it damaged, with the call that did.
static void checkPool(tlsf_t tlsf, const char *where, size_t bytes)
{
    static const bool on = getenv("DUODECIMO_POOL_CHECK") != nullptr;
    if (!on || !tlsf || tlsf_check(tlsf) == 0) return;
    fprintf(stderr, "pool check: damaged %s a block of %zu bytes\n", where, bytes);
    abort();
}
#else
static void checkPool(tlsf_t, const char *, size_t) {}
#endif

bool Memory::Pool::give(void *block)
{
    if (!block) return false;
    int page = pageOf(block);
    if (page < 0) return false;
    if (mainTask && xTaskGetCurrentTaskHandle() != mainTask) {
        deferFree(block);
        return true;
    }
    if (deferredCount) giveDeferred();
    int first = pageInfo[page].first;
    Slot &s = slots[pageInfo[page].slot];
    checkPool(s.tlsf, "before freeing", tlsf_block_size(block));
    forgetStack(block);
    s.use -= tlsf_block_size(block);
    poison(block, tlsf_block_size(block));
    tlsf_free(s.tlsf, block);
    checkPool(s.tlsf, "freeing", 0);
    s.blocks--;
    // An empty page goes back at once: kept for its pool's next block, the pools' spares held
    // pages that others needed.
    if (--pageInfo[first].blocks == 0) removeSegment(s, first);
    if (!s.pool && s.blocks == 0) {
        if (s.spare >= 0) removeSegment(s, s.spare);
        s = Slot();   // a draining heap, its last block freed
    }
    return true;
}

bool Memory::Pool::resize(void *block, size_t bytes, void *&moved)
{
    if (!block) return false;
    int page = pageOf(block);
    if (page < 0) return false;
    size_t had = tlsf_block_size(block);
    if (bytes <= had) {
        moved = block;
        return true;
    }
    // From the pool that holds it, if it has not ended, else the current one, else the heap
    // where it may be used (heapAllowed); the old block kept, with moved null, if there is no
    // room anywhere. Moved to the heap where it may not be, FreeType's block could never grow
    // again while drawing, and every glyph after was short with no refusal logged.
    Slot &s = slots[pageInfo[page].slot];
    void *grown = s.pool ? s.pool->allocate(bytes) : take(bytes);
    if (!grown) grown = heapOtherwise(bytes);
    if (grown) {
        memcpy(grown, block, had);
        give(block);
    }
    moved = grown;
    return true;
}

size_t Memory::Pool::usable(const void *block)
{
    return block && pageOf(block) >= 0 ? tlsf_block_size(const_cast<void *>(block)) : 0;
}

int Memory::Pool::pages() const { return slot >= 0 ? slots[slot].pages : 0; }
int Memory::Pool::held() const { return slot >= 0 ? slots[slot].blocks : 0; }

void Memory::Pool::reportHeld(const char *where) const
{
    if (slot >= 0) printHeld(where, slot);
}

int Memory::Pool::freePages()
{
    if (!pageTotal) return -1;
    int free = 0;
    for (int i = 0; i < pageTotal; i++) free += pageInfo[i].slot < 0;
    return free;
}

int Memory::Pool::currentRoom()
{
    if (!pageTotal) return -1;
    Pool *pool = currentPool ? currentPool : modeOf;
    int free = freePages();
    if (!pool->pageLimit) return free;
    int held = pool->slot >= 0 ? slots[pool->slot].pages : 0;
    return std::min(free, std::max(0, pool->pageLimit - held));
}

void Memory::Pool::report()
{
    if (!pageTotal) return;
    int free = freePages();
    ESP_LOGI(TAG, "pages: %d of %d free; the heap %u free, largest %u", free, pageTotal,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    for (const Slot &s : slots)
        if (s.inUse)
            ESP_LOGI(TAG, "pool %s: %d pages, %d blocks of %u bytes", s.pool ? s.pool->name : "(ended, draining)", s.pages,
                     s.blocks, (unsigned)s.use);
    for (Pool *pool : {&lasting, &kept})
        ESP_LOGI(TAG, "pool %s: at most %d pages, %u bytes of blocks; %u spilled, the largest %u", pool->name,
                 pool->mostPages, (unsigned)pool->mostUse, (unsigned)pool->spilled, (unsigned)pool->largestSpilled);
#ifdef DIPTYX_SIMULATOR
#ifdef HAVE_TLSF
    tlsfSpillReport();
#endif
    ESP_LOGI(TAG, "budget survey: the fewest pages free %d", fewestFree);
    for (int i = 0; i < surveyCount; i++)
        ESP_LOGI(TAG, "budget survey: %s at most %d pages, %u bytes; %u spilled; %d pages at the fullest", surveys[i].name,
                 surveys[i].mostPages, (unsigned)surveys[i].mostUse, (unsigned)surveys[i].spills, surveys[i].pagesAtFullest);
#endif
}

Memory::Arena::Arena(const char *name) : Pool(name), current(*this) { high = false; }

Memory::Arena::~Arena() {}

Memory::Arena::Pause::Pause() : Use(*modeOf) {}

// For stb_image, which is C (lib/stb_image/src/stb_image.c).
extern "C" void *memoryAllocate(size_t bytes)
{
    if (void *block = Memory::Pool::take(bytes)) return block;
    return heapOtherwise(bytes);
}
extern "C" void *memoryReallocate(void *p, size_t bytes)
{
    if (!p) return memoryAllocate(bytes);
    void *moved;
    if (Memory::Pool::resize(p, bytes, moved)) return moved;
    return Memory::reallocate(p, bytes);
}
// For HarfBuzz, which is C++ but allocates as C does (components/harfbuzz/hb-diptyx-config.h).
extern "C" void *memoryCallocate(size_t count, size_t bytes)
{
    if (bytes && count > SIZE_MAX / bytes) return nullptr;
    void *p = memoryAllocate(count * bytes);
    if (p) memset(p, 0, count * bytes);
    return p;
}
extern "C" void *memoryKeptAllocate(size_t bytes)
{
    if (void *block = Memory::kept.allocate(bytes)) return block;
    return heapOtherwise(bytes);
}
extern "C" void *memoryCacheAllocate(size_t bytes)
{
    if (void *block = Memory::kept.allocate(bytes, false)) return block;
    return Memory::heapAllowed() ? malloc(bytes) : nullptr;
}
extern "C" void *memoryKeptReallocate(void *p, size_t bytes)
{
    if (!p) return memoryKeptAllocate(bytes);
    void *moved;
    if (Memory::Pool::resize(p, bytes, moved)) return moved;
    return Memory::reallocate(p, bytes);   // a block that came from the heap stays there
}
extern "C" void *memoryKeptCallocate(size_t count, size_t bytes)
{
    if (bytes && count > SIZE_MAX / bytes) return nullptr;
    void *p = memoryKeptAllocate(count * bytes);
    if (p) memset(p, 0, count * bytes);
    return p;
}
extern "C" void *memoryJsonAllocate(size_t bytes)
{
    if (void *block = Memory::json.allocate(bytes)) return block;
    return heapOtherwise(bytes);
}
extern "C" void *memoryXmlAllocate(size_t bytes)
{
    if (void *block = Memory::xml.allocate(bytes)) return block;
    return heapOtherwise(bytes);
}
extern "C" bool memoryPaged(const void *p) { return p && pageOf(p) >= 0; }
extern "C" void memoryFree(void *p)
{
    if (!Memory::Pool::give(p)) free(p);
}

void Memory::failAfter(uint32_t count) { mainOnly = false; countdown = count; }
void Memory::failOnMainTask(uint32_t count) { mainOnly = true; countdown = count; }
uint32_t Memory::failures() { return failed; }
uint32_t Memory::allocations() { return allocated; }
void Memory::setMainTask() { mainTask = xTaskGetCurrentTaskHandle(); }

void Memory::report(const char *where, const char *what) noexcept
{
    ESP_LOGE(TAG, "%s: %s; PSRAM %u free, largest %u; internal %u free", where, what,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_CONTENT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_CONTENT),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

#ifdef DIPTYX_SIMULATOR
extern "C" void *__libc_malloc(size_t);
// The computer's own malloc, around the heap model (heap.cpp); under AddressSanitizer, its
// malloc, as the sanitizer's free takes what glibc's gave for a block it never made.
static void *computerMalloc(size_t size)
{
#ifdef __SANITIZE_ADDRESS__
    return malloc(size);
#else
    return __libc_malloc(size);
#endif
}
static thread_local int unfailing = 0;
Memory::Unfailing::Unfailing() { unfailing++; }
Memory::Unfailing::~Unfailing() { unfailing--; }

// The no-allocation scopes (Memory::NoAllocation): the innermost's name, and each call stack
// that took a block within one, in a fixed table of the simulator's own.
static const char *noAllocationScope = nullptr;
Memory::NoAllocation::NoAllocation(const char *what) : was(noAllocationScope)
{
    if (xTaskGetCurrentTaskHandle() == mainTask) noAllocationScope = what;
}
Memory::NoAllocation::~NoAllocation()
{
    if (xTaskGetCurrentTaskHandle() == mainTask) noAllocationScope = was;
}
#if defined(__linux__)
namespace {
struct NoAllocationSite {
    uint32_t hash = 0;   // 0: empty
    const char *scope = nullptr;
    int depth = 0;
    void *frames[16] = {};
    size_t most = 0;
    unsigned long long bytes = 0;
    unsigned long count = 0;
};
constexpr unsigned NO_ALLOCATION_SITES = 4096;
NoAllocationSite noAllocationSites[NO_ALLOCATION_SITES];
unsigned long noAllocationCount = 0, noAllocationLost = 0;
unsigned noAllocationSiteCount = 0;
thread_local bool noting = false;   // backtrace's own first allocation, say
}

static void noAllocationDump()
{
    ESP_LOGI(TAG, "no allocation: %lu blocks taken within the scopes, at %u call stacks%s", noAllocationCount,
             noAllocationSiteCount, noAllocationLost ? " (the table full, some not counted)" : "");
    const char *path = getenv("DUODECIMO_NO_ALLOCATION_DUMP");
    FILE *f = path ? fopen(path, "w") : nullptr;
    if (!f) return;
    for (const NoAllocationSite &s : noAllocationSites) {
        if (!s.hash) continue;
        fprintf(f, "%zu\t%lu\t%llu\t%s", s.most, s.count, s.bytes, s.scope);
        for (int i = 0; i < s.depth; i++)
            fprintf(f, "\tduodecimo-simulator+%#lx", (unsigned long)((uintptr_t)s.frames[i] - (uintptr_t)&__executable_start));
        fputc('\n', f);
    }
    fclose(f);
}

// A block of bytes taken on the main task: within a scope, counted by its call stack (past
// this and the allocator's entry), or with $DUODECIMO_NO_ALLOCATION=strict, the run stopped.
static void noteNoAllocation(size_t bytes)
{
    if (!noAllocationScope || noting || xTaskGetCurrentTaskHandle() != mainTask) return;
    noting = true;
    void *frames[18];
    int depth = backtrace(frames, 18);
    int skip = std::min(depth, 2);
    static const char *mode = getenv("DUODECIMO_NO_ALLOCATION");
    if (mode && !strcmp(mode, "strict")) {
        char line[18 * 12 + 1], *at = line;
        line[0] = 0;
        for (int i = skip; i < depth; i++)
            at += snprintf(at, line + sizeof line - at, " %#lx", (unsigned long)((uintptr_t)frames[i] - (uintptr_t)&__executable_start));
        ESP_LOGE(TAG, "no allocation: %u bytes taken within %s, from:%s", (unsigned)bytes, noAllocationScope, line);
        abort();
    }
    static bool registered = false;
    if (!registered) {
        registered = true;
        atexit(noAllocationDump);
    }
    uint32_t hash = 2166136261u;
    for (int i = skip; i < depth; i++) hash = (hash ^ (uint32_t)(uintptr_t)frames[i]) * 16777619u;
    hash |= 1;
    noAllocationCount++;
    for (unsigned n = 0, i = hash % NO_ALLOCATION_SITES; n < NO_ALLOCATION_SITES; n++, i = (i + 1) % NO_ALLOCATION_SITES) {
        NoAllocationSite &s = noAllocationSites[i];
        if (s.hash == hash) {
            s.most = std::max(s.most, bytes);
            s.bytes += bytes;
            s.count++;
            noting = false;
            return;
        }
        if (s.hash) continue;
        s.hash = hash;
        s.scope = noAllocationScope;
        s.depth = std::min(depth - skip, 16);
        memcpy(s.frames, frames + skip, s.depth * sizeof(void *));
        s.most = s.bytes = bytes;
        s.count = 1;
        noAllocationSiteCount++;
        noting = false;
        return;
    }
    noAllocationLost++;
    noting = false;
}
#else
static void noteNoAllocation(size_t) {}
#endif
// The heap model's (tools/simulator/host/heap.cpp), for each block it gives.
extern "C" void memoryNoteAllocation(size_t bytes) { noteNoAllocation(bytes); }
// Every Nth allocation on the main task fails, of any size or of size bytes alone, from when
// it is asked (the simulator's "fail every N [SIZE]", once startup, which has no paths for
// running out, is done).
static std::atomic<long> failEvery{0};
static std::atomic<size_t> failSize{0};
void Memory::failEvery(long every, size_t size)
{
    ::failSize = size;
    ::failEvery = every;
}
#endif

// Whether this allocation, of size bytes, is the one a test asked to fail.
static bool injected(size_t size)
{
#ifdef DIPTYX_SIMULATOR
    static long count = 0;
    long every = ::failEvery.load(std::memory_order_relaxed);
    size_t only = ::failSize.load(std::memory_order_relaxed);
    if (every > 0 && !unfailing && (!only || size == only) && xTaskGetCurrentTaskHandle() == mainTask &&
        ++count % every == 0)
        return true;
#else
    (void)size;
#endif
    if (!countdown.load(std::memory_order_relaxed)) return false;
    if (mainOnly && xTaskGetCurrentTaskHandle() != mainTask) return false;
    return countdown.fetch_sub(1) == 1;
}

// The replaceable allocation functions. libstdc++'s own new calls malloc and, failing, a
// new-handler; these do the same with Memory's releasers in its place, and say which
// allocation failed, its size and caller, before throwing. Its nothrow new calls the
// throwing one inside a try, so it needs no replacing, but is replaced anyway so that
// nothing depends on that.
static void *fromHeap(std::size_t size, void *caller, bool test, const Memory::Pool *asked = nullptr);
#ifdef DIPTYX_SIMULATOR
// In the simulator, every Nth allocation on the main task first has the caches give way
// ($DUODECIMO_RELEASE_EVERY), as one that finds no room would: under AddressSanitizer, with
// no pages, anything used after a cache frees it is caught where it is used.
static void releaseStorm()
{
    static long every = -1;
    static long count = 0;
    if (every < 0) {
        const char *setting = getenv("DUODECIMO_RELEASE_EVERY");
        every = setting ? atol(setting) : 0;
    }
    if (every > 0 && xTaskGetCurrentTaskHandle() == mainTask && ++count % every == 0) Memory::release();
}
#else
static void releaseStorm() {}
#endif
static void *allocate(std::size_t size, void *caller)
{
    if (size == 0) size = 1;
#ifdef DIPTYX_SIMULATOR
    // The simulator's own work (Unfailing: a card path mapped to the computer's, inside a C
    // library call) is the computer's memory: in the firmware's pools, a long host path
    // took the book's memory, and once they were full it threw through the C library's
    // stat, which ended the simulator (Rust in Action).
    if (unfailing) {
        if (void *block = computerMalloc(size)) return block;
        throw std::bad_alloc();
    }
#endif
    allocated.fetch_add(1, std::memory_order_relaxed);
    if (xTaskGetCurrentTaskHandle() == mainTask) serveAsked();
    releaseStorm();
    bool test = injected(size);
    if (!test)
        if (void *block = Memory::Pool::take(size)) return block;
    return fromHeap(size, caller, test);
}

// The heap's part of operator new: malloc, once more after the caches give way, else the
// failure said and thrown.
static void *fromHeap(std::size_t size, void *caller, bool test, const Memory::Pool *asked)
{
    // Once more after the caches give way, but not again: another task's release does not
    // repeat, and a second freeing of what the first freed finds nothing.
    for (int tries = 0; !test && Memory::heapAllowed() && tries < 2; tries++) {
        if (void *block = malloc(size)) return block;
        if (!Memory::release()) break;
    }
    failed++;
#if defined(DIPTYX_SIMULATOR) && defined(__linux__)
    // The caller as an offset into the simulator, for addr2line.
    caller = (void *)((uintptr_t)caller - (uintptr_t)&__executable_start);
#endif
    // The pool that refused it: the one asked, else the current one, when the pools were not
    // left for the heap.
    const Memory::Pool *pool = asked ? asked : outsidePools ? nullptr : currentPool ? currentPool : modeOf;
    ESP_LOGE(TAG, "%s allocation of %u bytes in %s failed, from %p; PSRAM %u free, largest %u",
             test ? "test: injected" : "out of memory:", (unsigned)size, pool ? pool->name : "the heap", caller,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_CONTENT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_CONTENT));
#if defined(DIPTYX_SIMULATOR) && defined(__linux__)
    // The first few, the calls that led to them, as offsets for addr2line.
    // DUODECIMO_OOM_TRACE=N: the first N (8 without it).
    static int traced = 0;
    static const int tracing = getenv("DUODECIMO_OOM_TRACE") ? atoi(getenv("DUODECIMO_OOM_TRACE")) : 8;
    if (!test && traced++ < tracing) {
        void *frames[24];
        int depth = backtrace(frames, 24);
        char line[24 * 12 + 1], *at = line;
        for (int i = 1; i < depth; i++)
            at += snprintf(at, line + sizeof line - at, " %#lx",
                           (unsigned long)((uintptr_t)frames[i] - (uintptr_t)&__executable_start));
        ESP_LOGE(TAG, "failed allocation's calls:%s", line);
    }
#endif
    // The first time, the pools as they stand: what held the memory that ran out.
    static bool reported = false;
    if (!test && !reported) {
        reported = true;
        Memory::Pool::report();
        failDump();
        memoryFailed();
    }
    throw std::bad_alloc();
}

// Nothing on the device; the simulator's dumps the heap ($OOM_DUMP).
extern "C" __attribute__((weak)) void memoryFailed(void) {}

// Memory::In<T, pool>, Memory::InPool: from pool, whatever pool is current; else the heap,
// as operator new.
void *Memory::poolAllocate(Pool &pool, size_t bytes)
{
    if (bytes == 0) bytes = 1;
    allocated.fetch_add(1, std::memory_order_relaxed);
    if (xTaskGetCurrentTaskHandle() == mainTask) serveAsked();
    releaseStorm();
    bool test = injected(bytes);
    if (!test)
        if (void *block = pool.allocate(bytes)) return block;
    return fromHeap(bytes, __builtin_return_address(0), test, &pool);
}

void *operator new(std::size_t size) { return allocate(size, __builtin_return_address(0)); }
void *operator new[](std::size_t size) { return allocate(size, __builtin_return_address(0)); }
void *operator new(std::size_t size, const std::nothrow_t &) noexcept
{
    try { return allocate(size, __builtin_return_address(0)); } catch (...) { return nullptr; }
}
void *operator new[](std::size_t size, const std::nothrow_t &) noexcept
{
    try { return allocate(size, __builtin_return_address(0)); } catch (...) { return nullptr; }
}
void operator delete(void *block) noexcept { memoryFree(block); }
void operator delete[](void *block) noexcept { memoryFree(block); }
void operator delete(void *block, std::size_t) noexcept { memoryFree(block); }
void operator delete[](void *block, std::size_t) noexcept { memoryFree(block); }
void operator delete(void *block, const std::nothrow_t &) noexcept { memoryFree(block); }
void operator delete[](void *block, const std::nothrow_t &) noexcept { memoryFree(block); }
