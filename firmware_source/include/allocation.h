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

#pragma once

#include <cstddef>
#include <cstdint>
#include <exception>

// Allocation failures. The firmware is built with C++ exceptions, so a failed new, or a
// container or string that cannot grow, throws std::bad_alloc, which the main loop and each
// task catch at the boundary of the work they were doing (see Memory::recover in main.cpp).
// Before throwing, operator new asks what is kept only to save time to give way, and tries
// again: the open book's cached chapters and dithered pictures, which hold up to 3 MB.
//
// Code that C calls (task entry points, FreeType's memory functions, the decoders' callbacks,
// the HTTP server's handlers, NimBLE's) must not let an exception reach the C code: C frames
// have no unwind tables, so it would end in std::terminate, and the C library's own locks and
// allocations would be left behind. Such functions are noexcept and catch at their top,
// returning their library's error instead (Memory::guarded).
extern "C" void *memoryAllocate(size_t bytes);
extern "C" void *memoryReallocate(void *p, size_t bytes);
extern "C" void *memoryCallocate(size_t count, size_t bytes);
extern "C" void memoryFree(void *p);

namespace Memory {
    // Something that frees memory held only to save time, for operator new to call when an
    // allocation fails. Returns whether it freed anything. Called only on the main task,
    // whose caches these are, and never while one of them is being changed (Busy).
    using Releaser = bool (*)();
    void onShortage(Releaser releaser);
    // Ask every releaser to give way; whether any memory was freed. From another task, the
    // main task is asked, and this waits (up to two seconds) for it to give way.
    bool release();
    // The main task's part: serve other tasks' requests, when it is safe to (not Busy). Called
    // as the main loop wakes, and before each of its allocations; waker wakes the loop.
    void serveRequests();
    void setWaker(void (*waker)());
    // malloc and realloc, but should they fail, what is kept only to save time is asked to
    // give way and they try once more, as operator new does: for a decoder's C allocations
    // (stb_image's, a picture's buffers), which otherwise failed while the caches held
    // memory they would have given up. Null if there is still no room.
    // With caps, heap_caps_malloc's capabilities (a session's buffers in PSRAM).
    void *allocate(size_t bytes, uint32_t caps = 0);
    void *reallocate(void *p, size_t bytes);

    // Held while a cache's containers are being changed, so a failed allocation in the middle
    // of it does not free them underneath.
    struct Busy {
        Busy();
        ~Busy();
        Busy(const Busy &) = delete;
        Busy &operator=(const Busy &) = delete;
    };

    // Testing: the Nth operator new from now (1 is the next) fails as if memory had run out,
    // once; 0 turns it off. Counts every task's allocations unless onlyThisTask, which counts
    // only the calling task's (or, from the console, the main task's: see failOnMainTask).
    void failAfter(uint32_t count);
    void failOnMainTask(uint32_t count);
    // How many allocations failed (injected or real), for the status line and tests.
    uint32_t failures();
    // How many times operator new has been called, for tests to place failures.
    uint32_t allocations();
    // The task whose allocations failOnMainTask counts, set by main_task as it starts.
    void setMainTask();

    // Run work, which C will call, so that no exception escapes: an allocation failure (or
    // anything else thrown) is logged against where, and failed is returned instead.
    template <typename R, typename F>
    R guarded(const char *where, R failed, F &&work) noexcept;
    template <typename F>
    void guarded(const char *where, F &&work) noexcept;
    void report(const char *where, const char *what) noexcept;

    // Run cleanup if the scope is left by an exception, and not otherwise: for C resources
    // (malloc'd buffers, decoders' state) that a function frees by hand on its usual paths.
    // Those paths set what they free to null, so an exception after them frees nothing twice.
    template <typename F>
    struct OnUnwind {
        F cleanup;
        int pending = std::uncaught_exceptions();
        ~OnUnwind() { if (std::uncaught_exceptions() > pending) cleanup(); }
    };
    template <typename F>
    OnUnwind<F> onUnwind(F cleanup) { return OnUnwind<F>{cleanup}; }

    // Release what p holds with release (fclose, closedir, cJSON_Delete), and clear p first,
    // so an OnUnwind guard for it, run by a later exception, finds nothing left to release.
    template <typename T, typename F>
    auto released(T *&p, F release) { T *held = p; p = nullptr; return release(held); }
}

#include <exception>
#include <new>

template <typename R, typename F>
R Memory::guarded(const char *where, R failed, F &&work) noexcept
{
    try {
        return work();
    } catch (const std::bad_alloc &) {
        report(where, "out of memory");
    } catch (const std::exception &e) {
        report(where, e.what());
    } catch (...) {
        report(where, "an exception");
    }
    return failed;
}

template <typename F>
void Memory::guarded(const char *where, F &&work) noexcept
{
    try {
        work();
    } catch (const std::bad_alloc &) {
        report(where, "out of memory");
    } catch (const std::exception &e) {
        report(where, e.what());
    } catch (...) {
        report(where, "an exception");
    }
}
