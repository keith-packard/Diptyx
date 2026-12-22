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
#include "multi_heap.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "memory";

// Every cache's (fonts, faces, shaped words, style sheets, the cache pool, the reader's).
static Memory::Releaser releasers[8];
static int releaserCount = 0;
static int busy = 0;                          // Busy guards held, on the main task
static TaskHandle_t mainTask = nullptr;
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
    if (want == answered.load() || busy) return;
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
    if (xTaskGetCurrentTaskHandle() == mainTask) return !busy && releaseHere();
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
    return p;
}
#pragma GCC diagnostic pop

// The arena allocations on the main task come from, if any (Memory::Arena), and those that
// outlived their arenas, kept until their last block is freed.
static Memory::Arena *currentArena = nullptr;
// Every arena not yet ended, the newest first, whose blocks are freed to it whether or not it
// is current (a block is freed under a Pause, say).
static Memory::Arena *liveArenas = nullptr;

// A chunk of an arena, its blocks after it, each after a header holding its size, rounded up.
struct Memory::Arena::Chunk {
    Chunk *next;
    size_t size, top;   // the bytes after the chunk's header, and those taken
    int live;           // its blocks not yet freed
    uint8_t *data() { return reinterpret_cast<uint8_t *>(this + 1); }
};
// A freed block, kept for reuse: its payload holds the link.
struct Memory::Arena::Free {
    Free *next;
};
// The header: the block's size, and what allocated it (a code address, or 1 when unknown),
// 0 once it is freed, so the blocks still held can be found (reportHeld).
static const size_t ARENA_HEADER = 8;
static size_t arenaRounded(size_t bytes) { return (std::max<size_t>(bytes, sizeof(void *)) + 7) & ~(size_t)7; }
static uint32_t &blockSize(void *block) { return *reinterpret_cast<uint32_t *>(static_cast<uint8_t *>(block) - ARENA_HEADER); }
static uint32_t &blockCaller(void *block) { return reinterpret_cast<uint32_t *>(static_cast<uint8_t *>(block) - ARENA_HEADER)[1]; }
#if defined(__linux__)
// On a computer (the simulator), an address in the program counted from its start, as
// addr2line takes it, so it fits the word and can be looked up whatever the program was
// loaded at.
extern "C" char __executable_start;
static uint32_t callerWord(void *caller) { return caller ? (uint32_t)((uintptr_t)caller - (uintptr_t)&__executable_start) : 1; }
#else
static uint32_t callerWord(void *caller) { return caller ? (uint32_t)(uintptr_t)caller : 1; }
#endif

// The chunks of ended arenas that still hold blocks, each kept until its last is freed.
static Memory::Arena::Chunk *keptChunks = nullptr;

#if defined(DIPTYX_SIMULATOR) && defined(__linux__)
// TEMPORARY: in the simulator, each arena block's call stack, in a table of its own (it may
// not allocate), for reportHeld: a block's caller is mostly the C++ library's.
#include <execinfo.h>
namespace {
struct BlockStack {
    const void *block;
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
void recordStack(const void *block)
{
    BlockStack &s = stackSlot(block);
    s.block = block;
    s.depth = backtrace(s.frames, 24);
}
void printStack(const void *block)
{
    BlockStack &s = stackSlot(block);
    if (s.block != block) return;
    char line[512];
    int at = 0;
    for (int i = 2; i < s.depth && at < (int)sizeof line - 12; i++)
        at += snprintf(line + at, sizeof line - at, " %lx", (unsigned long)((uintptr_t)s.frames[i] - (uintptr_t)&__executable_start));
    ESP_LOGW(TAG, "  stack:%s", line);
}
}
#else
static void recordStack(const void *) {}
static void printStack(const void *) {}
#endif

static Memory::Arena::Chunk *chunkHolding(Memory::Arena::Chunk *chunks, const void *block)
{
    for (Memory::Arena::Chunk *c = chunks; c; c = c->next)
        if (block >= c->data() && block < c->data() + c->size) return c;
    return nullptr;
}

static void freeChunks(Memory::Arena::Chunk *chunks)
{
    while (chunks) {
        Memory::Arena::Chunk *next = chunks->next;
        heap_caps_free(chunks);
        chunks = next;
    }
}

Memory::Arena::Arena(size_t chunk) : chunkBytes(chunk)
{
    previous = liveArenas;
    liveArenas = this;
    wasCurrent = currentArena;
    currentArena = this;
}

Memory::Arena::~Arena()
{
    if (currentArena == this) currentArena = wasCurrent;
    for (Arena **link = &liveArenas; *link; link = &(*link)->previous)
        if (*link == this) {
            *link = previous;
            break;
        }
    if (!held) {
        giveChunksBack();
        return;
    }
    // Blocks outlived it: the chunks holding them are kept, each until its last is freed
    // (give), and the rest given back.
    static int reported = 0;   // TEMPORARY: what outlives the layout's arenas
    if (reported++ < 12) reportHeld("outlived an arena");
    size_t kept = 0;
    for (Chunk *c = chunks; c;) {
        Chunk *next = c->next;
        if (c->live) {
            kept += sizeof(Chunk) + c->size;
            c->next = keptChunks;
            keptChunks = c;
        } else heap_caps_free(c);
        c = next;
    }
    chunks = nullptr;
    ESP_LOGW(TAG, "an arena ended with %d blocks held; %u bytes of it are kept until they are freed", held, (unsigned)kept);
}

void Memory::Arena::giveChunksBack()
{
    freeChunks(chunks);
    chunks = nullptr;
    freed = nullptr;
    chunkTotal = use = 0;
}

bool Memory::Arena::reset()
{
    if (held) return false;
    giveChunksBack();
    return true;
}

Memory::Arena::Pause::Pause() : was(currentArena) { currentArena = nullptr; }
Memory::Arena::Pause::~Pause() { currentArena = was; }

Memory::Arena::Chunk *Memory::Arena::owner(const void *block) const
{
    return chunkHolding(chunks, block);
}

void *Memory::Arena::allocate(size_t bytes, void *caller)
{
    size_t need = arenaRounded(bytes);
    // A freed block that fits, without wasting more than it holds.
    for (Free **link = &freed; *link; link = &(*link)->next) {
        size_t has = blockSize(*link);
        if (has >= need && has <= 2 * need + 64) {
            void *block = *link;
            *link = (*link)->next;
            owner(block)->live++;
            blockCaller(block) = callerWord(caller);
            recordStack(block);
            held++;
            use += has;
            highestUse = std::max(highestUse, use);
            return block;
        }
    }
    // Else bumped from the newest chunk, or a new one.
    if (!chunks || chunks->top + ARENA_HEADER + need > chunks->size) {
        size_t size = std::max(chunkBytes, ARENA_HEADER + need);
        Chunk *chunk = static_cast<Chunk *>(heap_caps_malloc(sizeof(Chunk) + size, MALLOC_CAP_8BIT));
        if (!chunk) return nullptr;
        *chunk = {chunks, size, 0, 0};
        chunks = chunk;
        chunkTotal += sizeof(Chunk) + size;
        highestChunks = std::max(highestChunks, chunkTotal);
    }
    uint8_t *block = chunks->data() + chunks->top + ARENA_HEADER;
    chunks->top += ARENA_HEADER + need;
    chunks->live++;
    blockSize(block) = (uint32_t)need;
    blockCaller(block) = callerWord(caller);
    recordStack(block);
    held++;
    use += need;
    highestUse = std::max(highestUse, use);
    return block;
}

void Memory::Arena::release(void *block, Chunk *chunk)
{
    size_t size = blockSize(block);
    blockCaller(block) = 0;
    held--;
    chunk->live--;
    use -= size;
    // The topmost block of its chunk gives its room back; any other is kept for reuse.
    if (static_cast<uint8_t *>(block) + size == chunk->data() + chunk->top) chunk->top -= ARENA_HEADER + size;
    else {
        Free *f = static_cast<Free *>(block);
        f->next = freed;
        freed = f;
    }
}

void *Memory::Arena::take(size_t bytes, void *caller)
{
    Arena *arena = currentArena;
    if (!arena || xTaskGetCurrentTaskHandle() != mainTask) return nullptr;
    return arena->allocate(bytes, caller);
}

void Memory::Arena::reportHeld(const char *where) const
{
    int shown = 0;
    for (Chunk *c = chunks; c; c = c->next)
        for (size_t at = 0; at < c->top;) {
            uint8_t *block = c->data() + at + ARENA_HEADER;
            size_t size = blockSize(block);
            if (uint32_t caller = blockCaller(block); caller && shown++ < 24) {
                char text[17];
                for (int i = 0; i < 16; i++) text[i] = i < (int)size && block[i] >= 32 && block[i] < 127 ? (char)block[i] : '.';
                text[16] = 0;
                ESP_LOGW(TAG, "%s: held, %u bytes from 0x%08lx: |%s|", where, (unsigned)size, (unsigned long)caller, text);
                printStack(block);
            }
            at += ARENA_HEADER + size;
        }
}

bool Memory::Arena::give(void *block)
{
    if (!block) return false;
    // The arenas not yet ended, current or not, then the chunks kept from those ended.
    for (Arena *arena = liveArenas; arena; arena = arena->previous)
        if (Chunk *chunk = arena->owner(block)) {
            arena->release(block, chunk);
            return true;
        }
    for (Chunk **link = &keptChunks; *link; link = &(*link)->next)
        if (Chunk *c = *link; block >= c->data() && block < c->data() + c->size) {
            blockCaller(block) = 0;
            if (--c->live == 0) {
                *link = c->next;
                heap_caps_free(c);
            }
            return true;
        }
    return false;
}

bool Memory::Arena::resize(void *block, size_t bytes, void *&moved)
{
    if (!block) return false;
    Arena *arena = nullptr;
    Chunk *chunk = nullptr;
    for (Arena *a = liveArenas; a && !chunk; a = a->previous)
        if ((chunk = a->owner(block))) arena = a;
    bool kept = chunkHolding(keptChunks, block) != nullptr;
    if (!chunk && !kept) return false;
    size_t had = blockSize(block);
    // The topmost block of its chunk grows or shrinks in place where there is room.
    if (chunk && static_cast<uint8_t *>(block) + had == chunk->data() + chunk->top) {
        size_t start = static_cast<uint8_t *>(block) - chunk->data(), want = arenaRounded(bytes);
        if (start + want <= chunk->size) {
            blockSize(block) = (uint32_t)want;
            chunk->top = start + want;
            arena->use = arena->use - had + want;
            arena->highestUse = std::max(arena->highestUse, arena->use);
            moved = block;
            return true;
        }
    }
    void *grown = take(bytes);
    if (!grown) grown = Memory::allocate(bytes);
    if (grown) {
        memcpy(grown, block, std::min<size_t>(had, bytes));
        give(block);
    }
    moved = grown;   // null, the old block kept, if there is no room anywhere
    return true;
}

Memory::Region Memory::kept("kept", BOARD_KEPT_REGION);
static Memory::Region *const regions[] = {&Memory::kept};
static Memory::Region *currentRegion = nullptr;

Memory::Region::Use::Use(Region &region) : was(currentRegion) { currentRegion = &region; }
Memory::Region::Use::~Use() { currentRegion = was; }

bool Memory::Region::start()
{
    if (tried) return heap != nullptr;
    tried = true;
    if (!bytes) return false;
    // From the heap itself, as it is when first used, and kept.
    memory = static_cast<uint8_t *>(heap_caps_malloc(bytes, MALLOC_CAP_8BIT));
    if (memory) heap = multi_heap_register(memory, bytes);
    if (!heap) {
        ESP_LOGE(TAG, "no room for the %s region's %u bytes", name, (unsigned)bytes);
        free(memory);
        memory = nullptr;
        return false;
    }
    return true;
}

bool Memory::Region::owns(const void *block) const
{
    return memory && block >= memory && block < memory + bytes;
}

void *Memory::Region::allocate(size_t size)
{
    if (xTaskGetCurrentTaskHandle() != mainTask || !start()) return nullptr;
    multi_heap_handle_t h = static_cast<multi_heap_handle_t>(heap);
    void *block = multi_heap_malloc(h, size);
    // The caches give way (the ones it holds among them), and once more.
    if (!block && release()) block = multi_heap_malloc(h, size);
    if (!block) {
        spilled++;
        largestSpilled = std::max(largestSpilled, size);
    }
    lowest = std::min(lowest, multi_heap_free_size(h));
    return block;
}

void *Memory::Region::take(size_t size)
{
    return currentRegion ? currentRegion->allocate(size) : nullptr;
}

bool Memory::Region::give(void *block)
{
    if (!block) return false;
    for (Region *region : regions)
        if (region->owns(block)) {
            multi_heap_free(static_cast<multi_heap_handle_t>(region->heap), block);
            return true;
        }
    return false;
}

bool Memory::Region::resize(void *block, size_t size, void *&moved)
{
    if (!block) return false;
    for (Region *region : regions)
        if (region->owns(block)) {
            multi_heap_handle_t h = static_cast<multi_heap_handle_t>(region->heap);
            moved = multi_heap_realloc(h, block, size);
            if (!moved) {
                // Elsewhere, keeping the block should there be no room anywhere.
                size_t had = multi_heap_get_allocated_size(h, block);
                moved = Memory::allocate(size);
                if (moved) {
                    memcpy(moved, block, std::min(had, size));
                    multi_heap_free(h, block);
                }
                region->spilled++;
            }
            region->lowest = std::min(region->lowest, multi_heap_free_size(h));
            return true;
        }
    return false;
}

size_t Memory::Region::usable(const void *block)
{
    if (block)
        for (Region *region : regions)
            if (region->owns(block))
                return multi_heap_get_allocated_size(static_cast<multi_heap_handle_t>(region->heap), const_cast<void *>(block));
    return 0;
}

void Memory::Region::report()
{
    for (Region *region : regions)
        if (region->heap) {
            multi_heap_info_t info;
            multi_heap_get_info(static_cast<multi_heap_handle_t>(region->heap), &info);
            ESP_LOGI(TAG, "region %s: %u of %u free, largest %u, least %u; %u blocks; %u spilled, the largest %u",
                     region->name, (unsigned)info.total_free_bytes, (unsigned)region->bytes,
                     (unsigned)info.largest_free_block, (unsigned)region->lowest, (unsigned)info.allocated_blocks,
                     (unsigned)region->spilled, (unsigned)region->largestSpilled);
        }
}

// For stb_image, which is C (lib/stb_image/src/stb_image.c).
extern "C" void *memoryAllocate(size_t bytes)
{
    if (void *block = Memory::Region::take(bytes)) return block;
    if (void *block = Memory::Arena::take(bytes, __builtin_return_address(0))) return block;
    return Memory::allocate(bytes);
}
extern "C" void *memoryReallocate(void *p, size_t bytes)
{
    void *moved;
    if (Memory::Region::resize(p, bytes, moved)) return moved;
    if (Memory::Arena::resize(p, bytes, moved)) return moved;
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
    return Memory::allocate(bytes);
}
extern "C" void *memoryKeptReallocate(void *p, size_t bytes)
{
    if (!p) return memoryKeptAllocate(bytes);
    void *moved;
    if (Memory::Region::resize(p, bytes, moved)) return moved;
    return Memory::reallocate(p, bytes);   // a block that came from the heap stays there
}
extern "C" void *memoryKeptCallocate(size_t count, size_t bytes)
{
    if (bytes && count > SIZE_MAX / bytes) return nullptr;
    void *p = memoryKeptAllocate(count * bytes);
    if (p) memset(p, 0, count * bytes);
    return p;
}
extern "C" void memoryFree(void *p)
{
    if (!Memory::Region::give(p) && !Memory::Arena::give(p)) free(p);
}

Memory::Busy::Busy() { if (xTaskGetCurrentTaskHandle() == mainTask) busy++; }
Memory::Busy::~Busy() { if (xTaskGetCurrentTaskHandle() == mainTask) busy--; }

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

// Whether this allocation is the one a test asked to fail.
static bool injected()
{
    if (!countdown.load(std::memory_order_relaxed)) return false;
    if (mainOnly && xTaskGetCurrentTaskHandle() != mainTask) return false;
    return countdown.fetch_sub(1) == 1;
}

// The replaceable allocation functions. libstdc++'s own new calls malloc and, failing, a
// new-handler; these do the same with Memory's releasers in its place, and say which
// allocation failed, its size and caller, before throwing. Its nothrow new calls the
// throwing one inside a try, so it needs no replacing, but is replaced anyway so that
// nothing depends on that.
static void *fromHeap(std::size_t size, void *caller, bool test);
static void *allocate(std::size_t size, void *caller)
{
    if (size == 0) size = 1;
    allocated.fetch_add(1, std::memory_order_relaxed);
    if (xTaskGetCurrentTaskHandle() == mainTask) serveAsked();
    bool test = injected();
    if (!test)
        if (void *block = Memory::Region::take(size)) return block;
    if (!test)
        if (void *block = Memory::Arena::take(size, caller)) return block;
    return fromHeap(size, caller, test);
}

// The heap's part of operator new: malloc, once more after the caches give way, else the
// failure said and thrown.
static void *fromHeap(std::size_t size, void *caller, bool test)
{
    // Once more after the caches give way, but not again: another task's release does not
    // repeat, and a second freeing of what the first freed finds nothing.
    for (int tries = 0; !test && tries < 2; tries++) {
        if (void *block = malloc(size)) return block;
        if (!Memory::release()) break;
    }
    failed++;
    ESP_LOGE(TAG, "%s allocation of %u bytes failed, from %p; PSRAM %u free, largest %u",
             test ? "test: injected" : "out of memory:", (unsigned)size, caller,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_CONTENT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_CONTENT));
    throw std::bad_alloc();
}

// Memory::Lasting and Memory::Kept: whatever arena or region is current.
void *Memory::lastingAllocate(size_t bytes)
{
    if (bytes == 0) bytes = 1;
    allocated.fetch_add(1, std::memory_order_relaxed);
    if (xTaskGetCurrentTaskHandle() == mainTask) serveAsked();
    return fromHeap(bytes, __builtin_return_address(0), injected());
}
void *Memory::keptAllocate(size_t bytes)
{
    if (bytes == 0) bytes = 1;
    if (void *block = kept.allocate(bytes)) return block;
    return lastingAllocate(bytes);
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
