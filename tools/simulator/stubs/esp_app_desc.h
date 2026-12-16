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

// Host stand-in for the application description: the font index records the firmware's
// ELF SHA-256 prefix, for which the host build gives a fixed one of its own.
#pragma once
#include <stddef.h>
#include <string.h>
static inline int esp_app_get_elf_sha256(char *dst, size_t size)
{
    strncpy(dst, "hosthost", size);
    if (size) dst[size - 1] = 0;
    return (int)strlen(dst);
}

// The firmware's description: its version is the simulator's build's.
typedef struct { char version[32]; char project_name[32]; char date[16]; char time[16]; char idf_ver[32]; } esp_app_desc_t;
const esp_app_desc_t *esp_app_get_description(void);
