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

// --tlsf: every allocation from ESP-IDF's heap allocator, over a region the size of the
// device's PSRAM (tools/heap/tlsfHeap.cpp), so the free space breaks up as the device's does.
// Before the heap is made, and once it is full, glibc's serves (the latter counted as a
// failure, which the device would have had), unless the heap is strict (--tlsf-strict), when
// the allocation fails, as the device's would.
#if defined(HAVE_TLSF)
#include "tlsfHeap.h"
#include <execinfo.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern "C" {
void *__libc_malloc(size_t);
void *__libc_memalign(size_t, size_t);
void __libc_free(void *);
}

// Within a Sim::HostMemory, the simulator's own work (a screenshot's encoding), not the device's.
static thread_local int hostOnly = 0;

static void *take(size_t size, size_t align)
{
    if (hostOnly) return align > 8 ? __libc_memalign(align, size) : __libc_malloc(size);
    bool refused;
    if (void *p = tlsfHeapTake(size, align, &refused)) return p;
    if (refused && tlsfHeapIsStrict()) return nullptr;
    return align > 8 ? __libc_memalign(align, size) : __libc_malloc(size);
}
static size_t usable(void *p) { return tlsfHeapOwns(p) ? tlsfHeapUsable(p) : malloc_usable_size(p); }

extern "C" void *malloc(size_t size) { return take(size, 0); }
extern "C" void *calloc(size_t n, size_t size)
{
    void *p = take(n * size, 0);
    if (p) memset(p, 0, n * size);
    return p;
}
extern "C" void *memalign(size_t align, size_t size) { return take(size, align); }
extern "C" void *aligned_alloc(size_t align, size_t size) { return take(size, align); }
extern "C" int posix_memalign(void **p, size_t align, size_t size)
{
    *p = take(size, align);
    return *p ? 0 : 12; // ENOMEM
}
// A block of the firmware's pages (allocation.h) given to free or realloc, which would break
// up both its pool and this heap, which the pages came from: stopped, with its call stack.
extern "C" bool memoryPaged(const void *p);
static void notPaged(void *p, const char *what)
{
    if (!memoryPaged(p)) return;
    fprintf(stderr, "%s of a block of the firmware's pages, which only memoryFree frees:\n", what);
    void *frames[24];
    backtrace_symbols_fd(frames, backtrace(frames, 24), 2);
    abort();
}

extern "C" void free(void *p)
{
    if (!p) return;
    notPaged(p, "free");
    if (tlsfHeapOwns(p)) tlsfHeapRelease(p);
    else __libc_free(p);
}
extern "C" void *realloc(void *p, size_t size)
{
    if (!p) return malloc(size);
    notPaged(p, "realloc");
    if (!size) { free(p); return nullptr; }
    size_t old = usable(p);
    void *q = malloc(size);
    if (!q) return nullptr;
    memcpy(q, p, old < size ? old : size);
    free(p);
    return q;
}
#endif

#include "sim.h"

// The simulator's own memory (a screenshot's image and its encoding), from the host rather
// than the device's heap, which the device would never spend on them; free() takes it back.
#if defined(HAVE_TLSF)
Sim::HostMemory::HostMemory() { hostOnly++; }
Sim::HostMemory::~HostMemory() { hostOnly--; }
#else
Sim::HostMemory::HostMemory() {}
Sim::HostMemory::~HostMemory() {}
#endif
