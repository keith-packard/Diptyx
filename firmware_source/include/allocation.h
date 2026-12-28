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
// Whether a block is one of the pages' (Memory's pages, below), which only memoryFree frees:
// for the simulator's free to catch one given it.
extern "C" bool memoryPaged(const void *p);
// Called once, at the first allocation that fails, after the pools are reported: nothing on
// the device; the simulator dumps its heap there.
extern "C" void memoryFailed(void);
// The same from the kept pool (Memory::kept), else the heap, whatever pool is current: for C
// libraries whose every block lasts as long as what made it (HarfBuzz's faces and fonts).
// Null when there is no room, after the caches give way.
extern "C" void *memoryKeptAllocate(size_t bytes);
extern "C" void *memoryKeptReallocate(void *p, size_t bytes);
extern "C" void *memoryKeptCallocate(size_t count, size_t bytes);
// A cache's addition, from the kept pool, else the heap, without asking the caches to give way:
// what the addition may cost them was settled before (CachePool::makeRoom), and a block refused
// here means only that the entry is not kept. Null then, and not counted as a failure.
extern "C" void *memoryCacheAllocate(size_t bytes);
// cJSON's (cJSON_InitHooks, with memoryFree): from the json pool (Memory::json), whatever pool
// is current, as a JSON tree lives only while it is read or written.
extern "C" void *memoryJsonAllocate(size_t bytes);
// Expat's (xmlTree.cpp's memory suite, with memoryReallocate and memoryFree): the xml pool's.
extern "C" void *memoryXmlAllocate(size_t bytes);

namespace Memory {
    // Something that frees memory held only to save time, for operator new to call when an
    // allocation fails. Returns whether it freed anything. Called only on the main task,
    // whose caches these are; each gives nothing back while it is held (Hold).
    using Releaser = bool (*)();
    void onShortage(Releaser releaser);
    // Ask every releaser to give way; whether any memory was freed. From another task, the
    // main task is asked, and this waits (up to two seconds) for it to give way.
    bool release();
    // The main task's part: serve other tasks' requests (each cache minding its Hold). Called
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

    // Pages and pools. Without PSRAM, the main task's memory is pages of PAGE bytes, taken from
    // the heap at startup (startPages), and each allocation comes from the pool of its
    // lifetime, which takes pages as it needs them and gives each back once nothing is left on
    // it: what lasts as long as the program (lasting), what the menus or a book keep while
    // they are shown (the mode's, menus or book), what a cache keeps from one layout pass to
    // the next (kept), and what a bounded job, such as a chapter's layout, makes and frees (an
    // Arena). So no lifetime's blocks are set among another's: the X3's heap,
    // one heap for all, broke into a thousand holes between the caches' entries and the
    // layout's blocks, with 40 KB free and nothing larger than 3 KB. Within a pool, blocks are
    // kept by TLSF (components/tlsf), its pages added to it as pools; a run of pages makes a
    // block larger than a page. The heap left over serves the other tasks and the C library.
    //
    // While a Use of a pool is held, the main task's operator new and the C allocators that
    // free through memoryFree (memoryAllocate, memoryCallocate, memoryReallocate: Expat,
    // miniz, cJSON) take from it; with none, from lasting. A container that outlives the
    // scope it is changed in names its pool in its type (Lasting, Kept, below). A block is
    // given back to the pool that holds it, whatever is current when it is freed: a pool
    // ended with blocks held keeps their pages until they are freed, which is logged.
    // Memory::allocate, whose callers free with plain free, takes from the heap. Without
    // pages (a board with PSRAM, whose heap is large enough to stay whole), every pool's
    // allocation goes to the heap.
    static const size_t PAGE = 8 * 1024;
    // Take the heap's memory as pages, leaving reserve bytes for the other tasks and the C
    // library; whether any were taken.
    bool startPages(size_t reserve);
    // Whether an allocation may come from the heap the pages leave: not one made on the main
    // task while the pages run (outside OutsidePools), as every one of its components has a
    // pool of its own, capped, which its blocks come from or which refuses them; a refusal
    // stands, after the pool's caches give way within its pages, rather than spilling into
    // the memory the other tasks and the C library live in.
    bool heapAllowed();

    struct PoolAccess;   // allocation.cpp's, to its pools' accounts
    class Pool {
    public:
        explicit Pool(const char *name);
        ~Pool();
        Pool(const Pool &) = delete;
        Pool &operator=(const Pool &) = delete;
        // A block from its pages, taking another when none has room; null if no page can be
        // had, even after the caches give way. Without giveWay, the caches are not asked: for
        // a cache's own addition, which is not worth what they hold (memoryCacheAllocate).
        void *allocate(size_t bytes, bool giveWay = true);
        // The most pages it may hold: at that, the caches give way within its own pages
        // rather than it taking more, as a cache's eviction frees blocks here and there and
        // rarely a whole page for another pool. 0, no limit.
        void limitPages(int most) { pageLimit = most; }
        struct Use {
            explicit Use(Pool &pool);
            ~Use();
            Use(const Use &) = delete;
            Use &operator=(const Use &) = delete;
            Pool *was;
        };
        // For the allocators: a block from the current pool (lasting, with none), or null;
        // whether a block is a page's, freed or resized if it is; the bytes a page's block has,
        // or 0 for another's.
        static void *take(size_t bytes);
        static bool give(void *block);
        static bool resize(void *block, size_t bytes, void *&moved);
        static size_t usable(const void *block);
        // End it: its pages go back, and it starts afresh when next used. Blocks still held
        // are logged (in the simulator, with their call stacks), and keep their pages until
        // they are freed (only the first few pools ended so log them). Returns how many were
        // held.
        int end();
        // Its pages now and at most, its blocks' bytes at most, and its blocks held.
        int pages() const;
        int highestPages() const { return mostPages; }
        size_t highestUse() const { return mostUse; }
        int held() const;
        // Each block still held, to the log (in the simulator, with its call stack).
        void reportHeld(const char *where) const;
        // The pages, and each pool's, to the log.
        static void report();
        // The pages no pool holds; -1 without pages.
        static int freePages();
        // The pages the current pool may still take under its cap (POOL_CAPS), and the free
        // pages; -1 without pages.
        static int currentRoom();
#if defined(DIPTYX_SIMULATOR) && defined(__linux__)
        // In the simulator, each pool's blocks with their call stacks, to DIR/NAME.tsv in the
        // heap dumps' form (the console's "pools dump DIR").
        static void dumpAll(const char *dir);
#endif
        const char *const name;
    protected:
        // Where it takes pages: from the top of memory (what lasts), or the bottom (a job's),
        // so what lasts gathers at one end and runs of free pages stay between.
        bool high = true;
    private:
        friend struct PoolAccess;
        int slot = -1;             // its TLSF heap (allocation.cpp's slots), made when first used
        int pageLimit = 0;
        int mostPages = 0;
        size_t mostUse = 0;
        uint32_t spilled = 0;      // allocations it had no page for
        size_t largestSpilled = 0;
        bool bind();
    };
    // What lasts as long as the program, made at startup; and what a cache keeps from one
    // layout pass to the next (the glyphs, the style memo, rules read from the card's style
    // sheets, the fonts' objects and HarfBuzz's work): the caches give way to each other.
    extern Pool lasting;
    extern Pool kept;
    // FreeType's blocks: each open face's tables and its sizes' hinting, which last while it
    // is open, and its glyph loader's work, which comes and goes with every glyph. Among the
    // caches' blocks, the faces that never close (the interface's, the book's) held every one
    // of kept's pages after the caches gave way, for 22 KB of blocks, and books failed to open.
    extern Pool faces;
    // cJSON's trees and the text printed from them, each made, read or written, and deleted
    // (memoryJsonAllocate): 25 KB of a book's record, which were left among what lasts.
    extern Pool json;
    // An XML document's tree and Expat's parser, as long as the document is read (xmlTree.h).
    extern Pool xml;
    // The modes' pools: what the menus make while they are shown, and what a book makes
    // while it is read. The mode's pool is where a block comes from with no Use held (before
    // the first mode, startup's, lasting). Each mode is ended whole as the device changes to
    // the other, so neither depends on what the other left, nor finds its pages broken up
    // by it: what crosses is a small record each keeps in static memory (the book's path,
    // the menu's place), and what lasts (the settings, the fonts' index, the stash) is made
    // once, at startup, in lasting.
    extern Pool menus;
    extern Pool book;
    // Change to mode, ending the mode before it (the same mode, entered again, starts
    // afresh). By then that mode's pool, kept, faces, json, and xml, and the book's view, should hold
    // no block, and lasting none more than at the change before: each block left is logged
    // (with its call stack in the simulator, its first bytes on the device), and a mode
    // ending with blocks keeps its pool, and their pages, for its next visit. Returns how
    // many blocks were left.
    int enterMode(Pool &mode);
    // The pool of the mode the device is in (lasting, before the first).
    Pool &modePool();
    // While one is held, the main task's allocations with no pool named come from the heap,
    // as the other tasks' do: for a library that keeps what it makes past any mode, as NVS
    // keeps its entries' lists (each settings save left a block in the mode's pool, holding
    // its page after the mode ended).
    struct OutsidePools {
        OutsidePools();
        ~OutsidePools();
        OutsidePools(const OutsidePools &) = delete;
        OutsidePools &operator=(const OutsidePools &) = delete;
        bool was;
    };
    using Region = Pool;
    // The static memory plan's rule (reports/2026-12-28-static-memory-plan.md): no allocation
    // inside a parse or a presentation. While one is held on the main task, each block taken
    // there, from a pool or the heap, is counted by its call stack in the simulator, under the
    // innermost scope's name; $DUODECIMO_NO_ALLOCATION=strict stops at the first, with its
    // stack, and $DUODECIMO_NO_ALLOCATION_DUMP=FILE writes the sites as the simulator ends.
    // Nothing on the device.
    struct NoAllocation {
#ifdef DIPTYX_SIMULATOR
        explicit NoAllocation(const char *what);
        ~NoAllocation();
        const char *was;
#else
        explicit NoAllocation(const char *) {}
#endif
        NoAllocation(const NoAllocation &) = delete;
        NoAllocation &operator=(const NoAllocation &) = delete;
    };

    // A bounded job's pool, current from when it is made until it ends (a chapter's layout,
    // a book's reading for the catalog), so the job's blocks take pages of their own, given
    // back as they empty. What the job keeps is made under a Pause (from the mode's pool), or
    // named Lasting or Kept in its type.
    class Arena : public Pool {
    public:
        explicit Arena(const char *name = "arena");
        ~Arena();
        // Whether no block is held (its pages are all given back).
        bool reset() const { return held() == 0; }
        size_t peakChunks() const { return (size_t)highestPages() * PAGE; }
        size_t peakUse() const { return highestUse(); }
        // Allocations go to the mode's pool while one is held.
        struct Pause : Pool::Use {
            Pause();
        };
    private:
        Use current;
    };

    // Where a long-lived container's blocks come from, named in its type, so it takes them
    // from there whatever pool is current when it is changed: a book's list of picture sizes,
    // added to as a chapter is laid out, took its entries from the layout's arena and kept its
    // pages. Lasting is the lasting pool (what lasts as long as the program); Kept the kept
    // pool (what a cache keeps from one layout pass to the next); Mode, below, the mode's
    // pool (what lasts as long as a book, or a visit to the menus); each the heap,
    // without pages. What is left unmarked takes from the current pool, as the short-lived
    // blocks of a layout pass do. Freed through memoryFree, which finds each block's owner.
    // Both throw std::bad_alloc when there is no room, after the caches give way, as
    // operator new does.
    void *poolAllocate(Pool &pool, size_t bytes);
    // A container's allocator taking its blocks from pool P: In<T, kept>, as Kept<T> names it.
    template <typename T, Pool &P>
    struct In {
        using value_type = T;
        template <typename U>
        struct rebind {
            using other = In<U, P>;
        };
        In() = default;
        template <typename U>
        In(const In<U, P> &) {}
        T *allocate(size_t n) { return static_cast<T *>(poolAllocate(P, n * sizeof(T))); }
        void deallocate(T *p, size_t) { memoryFree(p); }
        template <typename U>
        bool operator==(const In<U, P> &) const { return true; }
    };
    template <typename T>
    using Lasting = In<T, lasting>;
    template <typename T>
    using Kept = In<T, kept>;
    // From the pool of the mode the device is in as it is changed (modePool), for what lasts
    // as long as a book or a visit to the menus but is added to by a job (a layout).
    template <typename T>
    struct Mode {
        using value_type = T;
        template <typename U>
        struct rebind {
            using other = Mode<U>;
        };
        Mode() = default;
        template <typename U>
        Mode(const Mode<U> &) {}
        T *allocate(size_t n) { return static_cast<T *>(poolAllocate(modePool(), n * sizeof(T))); }
        void deallocate(T *p, size_t) { memoryFree(p); }
        template <typename U>
        bool operator==(const Mode<U> &) const { return true; }
    };
    // What an open book's view holds (its pages' counts and starts, its bookmarks, read from
    // its record as the view opens, BookHandler::complete), let go as the view closes: among
    // what lasts, as a pool of its own held a page for a few hundred bytes, and lasting, at its
    // cap, has room for them; where they leave holes as views open and close, lasting cannot
    // grow past its pages.
    template <typename T>
    using View = In<T, lasting>;
    using LastingString = std::basic_string<char, std::char_traits<char>, Lasting<char>>;
    using ModeString = std::basic_string<char, std::char_traits<char>, Mode<char>>;
    using KeptString = std::basic_string<char, std::char_traits<char>, Kept<char>>;
    using XmlString = std::basic_string<char, std::char_traits<char>, In<char, xml>>;
    // Allocation for a class whose objects all live in one pool: its operator new and delete
    // (OutlineFont's, in kept; the XML tree's nodes, in xml).
    template <Pool &P>
    struct InPool {
        static void *operator new(size_t size) { return poolAllocate(P, size); }
        static void operator delete(void *p) { memoryFree(p); }
    };

    // A cache's own hold against giving way, for a cache that is one table (the font blocks,
    // the shaped words) or is read through during a lookup (the card sheets' rules): while it
    // is held, its releaser gives nothing back, so a failed allocation in the middle does not
    // free what is being read, while every other cache still gives way. A cache of entries
    // pins the entry in use instead. (One hold over every cache, as there was, left a pool
    // refusing small blocks for want of the glyphs it could have evicted.)
    class Hold {
    public:
        bool held() const { return depth > 0; }
        struct Guard {
            explicit Guard(Hold &hold) : hold(hold) { hold.depth++; }
            ~Guard() { hold.depth--; }
            Guard(const Guard &) = delete;
            Guard &operator=(const Guard &) = delete;
            Hold &hold;
        };
    private:
        int depth = 0;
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
#ifdef DIPTYX_SIMULATOR
    // The simulator's own work, which the device does not do (a card path mapped to the
    // computer's, inside a C library call): no injected failure while one is held.
    struct Unfailing {
        Unfailing();
        ~Unfailing();
    };
    // Every Nth allocation on the main task from now fails, as if memory had run out, so
    // the paths for running out are run under the sanitizers; of size bytes alone, unless
    // size is 0; every 0 stops it.
    void failEvery(long every, size_t size = 0);
#endif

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
