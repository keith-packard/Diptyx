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

// Host stand-in for ESP-IDF's heap capabilities. The host has one heap; the free sizes
// report what is left of an emulated PSRAM budget (layout-check's --psram), from the bytes
// the run has allocated since the book was opened, so the firmware's low-memory checks
// behave as on the device when the budget is set.
#pragma once
#include <stddef.h>
#include <stdlib.h>
#define MALLOC_CAP_EXEC (1 << 0)
#define MALLOC_CAP_32BIT (1 << 1)
#define MALLOC_CAP_8BIT (1 << 2)
#define MALLOC_CAP_DMA (1 << 3)
#define MALLOC_CAP_SPIRAM (1 << 10)
#define MALLOC_CAP_INTERNAL (1 << 11)
#define MALLOC_CAP_DEFAULT (1 << 12)
size_t heap_caps_get_free_size(unsigned caps);
size_t heap_caps_get_largest_free_block(unsigned caps);
// Internal RAM is not the emulated PSRAM heap (layout-check --tlsf): what asks for it comes
// from the computer's own.
void *hostInternalMalloc(size_t size);
static inline void *heap_caps_malloc(size_t size, unsigned caps)
{
    return caps & MALLOC_CAP_INTERNAL ? hostInternalMalloc(size) : malloc(size);
}
static inline void *heap_caps_calloc(size_t n, size_t size, unsigned caps)
{
    if (!(caps & MALLOC_CAP_INTERNAL)) return calloc(n, size);
    void *p = hostInternalMalloc(n * size);
    if (p) memset(p, 0, n * size);
    return p;
}
static inline void *heap_caps_realloc(void *p, size_t size, unsigned) { return realloc(p, size); }
static inline void heap_caps_free(void *p) { free(p); }
