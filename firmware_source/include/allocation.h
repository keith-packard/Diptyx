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
#include <string>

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
// The same from the kept region (Memory::kept), else the heap, whatever scope is current:
// for C libraries whose every block lasts as long as what made it (HarfBuzz's faces and
// fonts). Null when there is no room, after the caches give way.
extern "C" void *memoryKeptAllocate(size_t bytes);
extern "C" void *memoryKeptReallocate(void *p, size_t bytes);
extern "C" void *memoryKeptCallocate(size_t count, size_t bytes);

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

    // A block of memory that a bounded job allocates from, given back whole when the job is
    // done, so the job leaves no holes in the heap: the X3's heap broke up into pieces too
    // small for a book's next read, though most of it was free.
    //
    // While one is current, the main task's operator new and the C allocators that free
    // through memoryFree (memoryAllocate, memoryCallocate, memoryReallocate: Expat, miniz,
    // cJSON) take from it. It is a chain of chunks taken from the heap as they are needed,
    // each of chunk bytes, or larger for a block that needs it, so it grows in pieces the
    // heap can give even when broken up; a block is a freed one that fits, else bumped from
    // the newest chunk. A chunk that cannot be had leaves the block to the heap.
    // Memory::allocate, whose callers free with plain free, never takes from it. What a job
    // keeps is made under a Pause, from the heap. reset gives every chunk back, once every
    // block has been freed. Should blocks outlive the arena, which is logged, the chunks
    // holding them are kept, each until the last of its blocks is freed, and the rest given
    // back.
    class Arena {
    public:
        explicit Arena(size_t chunk = 8 * 1024);
        ~Arena();
        Arena(const Arena &) = delete;
        Arena &operator=(const Arena &) = delete;
        // Empty again, its chunks given back; false (and nothing changed) while blocks taken
        // from it are held.
        bool reset();
        // The most its chunks have held at once, and in use by blocks, since it was made.
        size_t peakChunks() const { return highestChunks; }
        size_t peakUse() const { return highestUse; }
        // Allocations go to the heap while one is held.
        struct Pause {
            Pause();
            ~Pause();
            Arena *was;
        };
        // For the allocators: a block from the current arena, or null; and whether a block
        // is an arena's, freed or reallocated if it is.
        static void *take(size_t bytes, void *caller = nullptr);
        // Each block still held, with what allocated it (a code address, for addr2line) and
        // its first bytes, to the log: the allocations that outlive the job.
        void reportHeld(const char *where) const;
        static bool give(void *block);
        static bool resize(void *block, size_t bytes, void *&moved);
        struct Chunk;
        struct Free;
    private:
        Chunk *chunks = nullptr;      // the newest first
        Free *freed = nullptr;        // blocks freed, for reuse
        size_t chunkBytes;
        size_t chunkTotal = 0, use = 0, highestChunks = 0, highestUse = 0;
        int held = 0;
        Arena *previous = nullptr;     // the arena made before it, not yet ended
        Arena *wasCurrent = nullptr;   // the arena current when it was made
        Chunk *owner(const void *block) const;
        void *allocate(size_t bytes, void *caller);
        void release(void *block, Chunk *chunk);
        void giveChunksBack();
    };

    // A heap of its own for allocations of one lifetime, so their blocks are never set among
    // others': without PSRAM, a cache's entries, made one by one as a chapter is laid out and
    // kept after, were left between the layout's own blocks, so that once those were freed
    // the X3's heap was a thousand holes beside them, 40 KB free and nothing larger than 3 KB.
    //
    // Its memory is taken from the heap whole, the first time it is used (at startup, while
    // the heap is whole), and kept. Within it, blocks are kept by ESP-IDF's own allocator
    // (multi_heap, TLSF), so freed ones join again. While a Use of it is held, the main
    // task's operator new and the C allocators that free through memoryFree take from it,
    // ahead of any arena; what does not fit, even after the caches give way, comes from the
    // heap, and is counted (spilled). A block is given back to whichever region holds it,
    // whatever is current when it is freed. Only the main task uses one. With no size (a
    // board with PSRAM, whose heap is large enough to stay whole) it is not made, and every
    // allocation goes to the heap.
    class Region {
    public:
        constexpr Region(const char *name, size_t bytes) : name(name), bytes(bytes) {}
        Region(const Region &) = delete;
        Region &operator=(const Region &) = delete;
        struct Use {
            explicit Use(Region &region);
            ~Use();
            Use(const Use &) = delete;
            Use &operator=(const Use &) = delete;
            Region *was;
        };
        // A block from it, or null; free with memoryFree (or operator delete).
        void *allocate(size_t size);
        // A block from the current region, or null.
        static void *take(size_t size);
        // Whether a region holds block, given back if so; resized in place or moved (null in
        // moved, the block kept, if there is no room anywhere).
        static bool give(void *block);
        static bool resize(void *block, size_t size, void *&moved);
        // The bytes a block a region holds has, or 0 for another's.
        static size_t usable(const void *block);
        // Each region's use, to the log.
        static void report();
        const char *const name;
        const size_t bytes;
    private:
        bool start();
        bool owns(const void *block) const;
        void *heap = nullptr;          // its multi_heap
        uint8_t *memory = nullptr;
        bool tried = false;
        uint32_t spilled = 0;          // allocations it had no room for
        size_t largestSpilled = 0;     // the largest of them
        size_t lowest = SIZE_MAX;      // its least free
    };
    // The region for what is kept from one layout pass to the next: the caches that fill as
    // books are laid out and drawn (glyphs, the style memo, rules read from the card's style
    // sheets), and FreeType's faces and their work. One region, so each takes the others'
    // room, and the caches give way to the faces when it is full: as two, each had to have
    // room for its worst, and either overflowed into the heap while the other had room.
    extern Region kept;

    // Where a long-lived container's blocks come from, named in its type, so it takes them
    // from there whatever scope it is changed in: a book's list of picture sizes, added to
    // as a chapter is laid out, took its entries from the layout's arena and kept the arena's
    // chunks. Lasting is the heap, never an arena or a region (what lasts as long as a book
    // or the program); Kept is the kept region, else the heap (what a cache keeps from one
    // layout pass to the next). What is left unmarked takes from the current scope (an
    // arena, a region's Use), as the short-lived blocks of a layout pass do. Freed through
    // memoryFree, which finds each block's owner. Both throw std::bad_alloc when there is no
    // room, after the caches give way, as operator new does.
    void *lastingAllocate(size_t bytes);
    void *keptAllocate(size_t bytes);
    template <typename T>
    struct Lasting {
        using value_type = T;
        Lasting() = default;
        template <typename U>
        Lasting(const Lasting<U> &) {}
        T *allocate(size_t n) { return static_cast<T *>(lastingAllocate(n * sizeof(T))); }
        void deallocate(T *p, size_t) { memoryFree(p); }
        template <typename U>
        bool operator==(const Lasting<U> &) const { return true; }
    };
    template <typename T>
    struct Kept {
        using value_type = T;
        Kept() = default;
        template <typename U>
        Kept(const Kept<U> &) {}
        T *allocate(size_t n) { return static_cast<T *>(keptAllocate(n * sizeof(T))); }
        void deallocate(T *p, size_t) { memoryFree(p); }
        template <typename U>
        bool operator==(const Kept<U> &) const { return true; }
    };
    using LastingString = std::basic_string<char, std::char_traits<char>, Lasting<char>>;
    using KeptString = std::basic_string<char, std::char_traits<char>, Kept<char>>;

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
