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

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "memory";

static Memory::Releaser releasers[4];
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

// For stb_image, which is C (lib/stb_image/src/stb_image.c).
extern "C" void *memoryAllocate(size_t bytes) { return Memory::allocate(bytes); }
extern "C" void *memoryReallocate(void *p, size_t bytes) { return Memory::reallocate(p, bytes); }
// For HarfBuzz, which is C++ but allocates as C does (components/harfbuzz/hb-diptyx-config.h).
extern "C" void *memoryCallocate(size_t count, size_t bytes)
{
    if (bytes && count > SIZE_MAX / bytes) return nullptr;
    void *p = Memory::allocate(count * bytes);
    if (p) memset(p, 0, count * bytes);
    return p;
}
extern "C" void memoryFree(void *p) { free(p); }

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
static void *allocate(std::size_t size, void *caller)
{
    if (size == 0) size = 1;
    allocated.fetch_add(1, std::memory_order_relaxed);
    if (xTaskGetCurrentTaskHandle() == mainTask) serveAsked();
    bool test = injected();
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
void operator delete(void *block) noexcept { free(block); }
void operator delete[](void *block) noexcept { free(block); }
void operator delete(void *block, std::size_t) noexcept { free(block); }
void operator delete[](void *block, std::size_t) noexcept { free(block); }
void operator delete(void *block, const std::nothrow_t &) noexcept { free(block); }
void operator delete[](void *block, const std::nothrow_t &) noexcept { free(block); }
