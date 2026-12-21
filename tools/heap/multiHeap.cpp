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

// ESP-IDF's multi_heap as the firmware uses it (multi_heap.h), over ESP-IDF's TLSF, as the
// device's is: a heap's control and blocks inside the memory it is given.
#include "multi_heap.h"

#ifdef HAVE_TLSF
#include <algorithm>
#include <new>
#include "tlsf.h"

struct multi_heap_info {
    tlsf_t tlsf;
    size_t free;
    size_t blocks;
};

multi_heap_handle_t multi_heap_register(void *start, size_t size)
{
    if (size < sizeof(multi_heap_info) + 1024) return nullptr;
    auto *heap = new (start) multi_heap_info{};
    // The most it will hold, rounded up to a power of two, as tlsfHeap.cpp explains.
    size_t bytes = size - sizeof(multi_heap_info), most = 1;
    while (most < bytes) most <<= 1;
    heap->tlsf = tlsf_create_with_pool(heap + 1, bytes, most);
    if (!heap->tlsf) return nullptr;
    // The free block the pool begins as, by TLSF's own account.
    tlsf_walk_pool(tlsf_get_pool(heap->tlsf), [](void *, size_t size, int used, void *user) {
        if (!used) static_cast<multi_heap_info *>(user)->free += size;
        return true;
    }, heap);
    return heap;
}

void *multi_heap_malloc(multi_heap_handle_t heap, size_t size)
{
    void *p = tlsf_malloc(heap->tlsf, size);
    if (p) {
        heap->free -= tlsf_block_size(p) + tlsf_alloc_overhead();
        heap->blocks++;
    }
    return p;
}

void multi_heap_free(multi_heap_handle_t heap, void *p)
{
    if (!p) return;
    heap->free += tlsf_block_size(p) + tlsf_alloc_overhead();
    heap->blocks--;
    tlsf_free(heap->tlsf, p);
}

void *multi_heap_realloc(multi_heap_handle_t heap, void *p, size_t size)
{
    size_t had = p ? tlsf_block_size(p) : 0;
    void *q = tlsf_realloc(heap->tlsf, p, size);
    if (q || !size) {
        if (p) { heap->free += had + tlsf_alloc_overhead(); heap->blocks--; }
        if (q) { heap->free -= tlsf_block_size(q) + tlsf_alloc_overhead(); heap->blocks++; }
    }
    return q;
}

size_t multi_heap_get_allocated_size(multi_heap_handle_t, void *p) { return tlsf_block_size(p); }
size_t multi_heap_free_size(multi_heap_handle_t heap) { return heap->free; }

void multi_heap_get_info(multi_heap_handle_t heap, multi_heap_info_t *info)
{
    *info = {};
    info->total_free_bytes = heap->free;
    info->minimum_free_bytes = heap->free;
    info->allocated_blocks = heap->blocks;
    tlsf_walk_pool(tlsf_get_pool(heap->tlsf), [](void *, size_t size, int used, void *user) {
        auto *i = static_cast<multi_heap_info_t *>(user);
        if (used) return true;
        i->free_blocks++;
        i->largest_free_block = std::max(i->largest_free_block, size);
        return true;
    }, info);
}
#else
multi_heap_handle_t multi_heap_register(void *, size_t) { return nullptr; }
void *multi_heap_malloc(multi_heap_handle_t, size_t) { return nullptr; }
void multi_heap_free(multi_heap_handle_t, void *) {}
void *multi_heap_realloc(multi_heap_handle_t, void *, size_t) { return nullptr; }
size_t multi_heap_get_allocated_size(multi_heap_handle_t, void *) { return 0; }
size_t multi_heap_free_size(multi_heap_handle_t) { return 0; }
void multi_heap_get_info(multi_heap_handle_t, multi_heap_info_t *info) { *info = {}; }
#endif
