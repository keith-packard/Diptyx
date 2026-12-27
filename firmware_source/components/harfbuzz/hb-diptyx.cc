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
// HarfBuzz itself, its single-file build, compiled here with what follows.
#include "src/harfbuzz.cc"
// Named again, which does nothing (it is #pragma once), so that PlatformIO's build, which
// finds what a file depends on in its #include lines rather than through the
// HB_CONFIG_OVERRIDE_H macro that reads it, compiles HarfBuzz again when its configuration
// changes: built from src/harfbuzz.cc alone, HarfBuzz's object outlived three changes to it,
// and the X3 ran without the hb_atexit below.
#include "hb-diptyx-config.h"
#include "hb-diptyx.h"

/* HarfBuzz's release has 23 calls of hb_atexit, fewer of them built under HB_TINY; each
 * records one function at a time, and again only after it has been freed. A table with no
 * room left records nothing more, and what is not recorded stays until it is next asked
 * for, as it would without this: the change of mode's report names its blocks. */
static void (*recorded[32])(void);
static unsigned count;

void hb_diptyx_atexit(void (*function)(void))
{
    for (unsigned i = 0; i < count; i++)
        if (recorded[i] == function) return;
    if (count < sizeof recorded / sizeof recorded[0]) recorded[count++] = function;
}

void hb_diptyx_free_statics(void)
{
    // Each function made at its first use, freed in turn, makes no more: what it frees
    // records itself again only when made again.
    while (count > 0) {
        void (*function)(void) = recorded[--count];
        function();
    }
}
