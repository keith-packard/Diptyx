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
/* What HarfBuzz makes once and keeps, freed on request rather than at exit. */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* HarfBuzz frees what it makes at first use (its Unicode and OpenType font functions, the
 * language tags it was given) only at exit, through hb_atexit, which hb-diptyx-config.h
 * makes this: each such function is recorded instead. */
void hb_diptyx_atexit(void (*function)(void));

/* This frees everything recorded, the last made first, as exit would; HarfBuzz makes each
 * again at its next use. Nothing may still hold one: the buffers, fonts, and faces made
 * with them are destroyed first. */
void hb_diptyx_free_statics(void);

#ifdef __cplusplus
}
#endif
