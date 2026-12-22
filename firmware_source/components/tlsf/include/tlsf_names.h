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

/* Diptyx: the names this copy of TLSF is built under, apart from ESP-IDF's own (its heap's,
 * and on some chips the ROM's), so the two never meet; and heap poisoning's hook, which
 * ESP-IDF's heap may define, is not called on the firmware's pages. */
#pragma once

#define tlsf_add_pool diptyx_tlsf_add_pool
#define tlsf_alloc_overhead diptyx_tlsf_alloc_overhead
#define tlsf_block_size diptyx_tlsf_block_size
#define tlsf_check diptyx_tlsf_check
#define tlsf_check_pool diptyx_tlsf_check_pool
#define tlsf_create diptyx_tlsf_create
#define tlsf_create_with_pool diptyx_tlsf_create_with_pool
#define tlsf_destroy diptyx_tlsf_destroy
#define tlsf_find_containing_block diptyx_tlsf_find_containing_block
#define tlsf_fit_size diptyx_tlsf_fit_size
#define tlsf_free diptyx_tlsf_free
#define tlsf_get_pool diptyx_tlsf_get_pool
#define tlsf_malloc diptyx_tlsf_malloc
#define tlsf_malloc_addr diptyx_tlsf_malloc_addr
#define tlsf_memalign diptyx_tlsf_memalign
#define tlsf_memalign_offs diptyx_tlsf_memalign_offs
#define tlsf_pool_overhead diptyx_tlsf_pool_overhead
#define tlsf_realloc diptyx_tlsf_realloc
#define tlsf_remove_pool diptyx_tlsf_remove_pool
#define tlsf_size diptyx_tlsf_size
#define tlsf_walk_pool diptyx_tlsf_walk_pool
#define block_absorb_post_hook diptyx_tlsf_block_absorb_post_hook
