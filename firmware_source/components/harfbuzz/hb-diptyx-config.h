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
/* HarfBuzz's configuration for the Diptyx firmware and its host tools, read after hb-config.hh
 * applies HB_TINY (HB_CONFIG_OVERRIDE_H). */
#pragma once

/* Its allocations go through the firmware's Memory, so that when PSRAM runs short the open
 * book's caches give way before HarfBuzz's allocation fails (src/allocation.cpp). Its faces,
 * fonts, and the tables they load as text is shaped last as long as the fonts, so they come
 * from the kept region, not a layout's arena. HarfBuzz declares the four itself. */
#define hb_malloc_impl memoryKeptAllocate
#define hb_calloc_impl memoryKeptCallocate
#define hb_realloc_impl memoryKeptReallocate
#define hb_free_impl memoryFree

/* What HarfBuzz makes once at its first use, freed at exit there, is recorded instead, so a
 * change of mode can free it all and leave none of HarfBuzz's memory (hb-diptyx.h). */
#include "hb-diptyx.h"
#define hb_atexit(function) hb_diptyx_atexit(function)

/* HB_LEAN's HB_NO_ERRNO stands a thread-local of HarfBuzz's own in for errno, which picolibc
 * declares otherwise; the C library's errno serves. */
#undef HB_NO_ERRNO
