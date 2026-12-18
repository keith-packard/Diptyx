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

// The simulator's LittleFS: /littlefs and /assets are host folders (host/paths.cpp), so
// mounting them does nothing.
#pragma once
#include <stddef.h>
#include <stdbool.h>
#include "esp_err.h"
#ifndef RTC_NOINIT_ATTR
#define RTC_NOINIT_ATTR
#endif
typedef struct { const char *base_path; const char *partition_label; bool format_if_mount_failed; bool read_only; bool dont_mount; bool grow_on_mount; } esp_vfs_littlefs_conf_t;
static inline esp_err_t esp_vfs_littlefs_register(const esp_vfs_littlefs_conf_t *) { return ESP_OK; }
static inline esp_err_t esp_vfs_littlefs_unregister(const char *) { return ESP_OK; }
static inline esp_err_t esp_littlefs_info(const char *, size_t *total, size_t *used) { *total = 3 << 20; *used = 0; return ESP_OK; }
static inline esp_err_t esp_littlefs_format(const char *) { return ESP_OK; }
