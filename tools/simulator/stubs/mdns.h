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
// The simulator's mDNS: not yet (host networking to come); searches find nothing.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
typedef struct mdns_search_once_s mdns_search_once_t;
typedef enum { MDNS_TYPE_A = 1, MDNS_TYPE_PTR = 12, MDNS_TYPE_TXT = 16, MDNS_TYPE_AAAA = 28, MDNS_TYPE_SRV = 33, MDNS_TYPE_ANY = 255 } mdns_type_t;
typedef struct { const char *key; const char *value; } mdns_txt_item_t;
typedef struct esp_ip4_addr { uint32_t addr; } esp_ip4_addr_t;
typedef struct { union { esp_ip4_addr_t ip4; } u_addr; uint8_t type; } esp_ip_addr_t;
#define ESP_IPADDR_TYPE_V4 0
typedef struct mdns_ip_addr_s { esp_ip_addr_t addr; struct mdns_ip_addr_s *next; } mdns_ip_addr_t;
typedef struct mdns_result_s { struct mdns_result_s *next; char *instance_name; char *hostname; uint16_t port; mdns_txt_item_t *txt; uint8_t *txt_value_len; size_t txt_count; mdns_ip_addr_t *addr; } mdns_result_t;
static inline mdns_search_once_t *mdns_query_async_new(const char *, const char *, const char *, uint16_t, uint32_t, size_t, void *) { return nullptr; }
static inline bool mdns_query_async_get_results(mdns_search_once_t *, uint32_t, mdns_result_t **results, uint8_t *count) { *results = nullptr; *count = 0; return true; }
static inline void mdns_query_async_delete(mdns_search_once_t *) {}
static inline void mdns_query_results_free(mdns_result_t *) {}
#define IPSTR "%d.%d.%d.%d"
#define IP2STR(a) (int)((a)->addr & 0xff), (int)(((a)->addr >> 8) & 0xff), (int)(((a)->addr >> 16) & 0xff), (int)(((a)->addr >> 24) & 0xff)
