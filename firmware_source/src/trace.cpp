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

#include "trace.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include <stdio.h>

namespace Trace {

static constexpr uint32_t MAGIC = 0x54524331;   // "TRC1"
static constexpr int ENTRIES = 128;

struct Entry {
    uint32_t ms;      // since its boot began
    uint16_t boot;    // which boot, counted while the record lasts
    uint8_t code;
    uint8_t unused;
    uint32_t a, b;
};

struct Record {
    uint32_t magic;
    uint32_t boot;
    uint32_t next;    // events written, the next's place modulo ENTRIES
    Entry entries[ENTRIES];
};

static RTC_NOINIT_ATTR Record record;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static bool begun = false;

static void begin()
{
    if (record.magic != MAGIC) {
        record.magic = MAGIC;
        record.boot = 0;
        record.next = 0;
    }
    record.boot++;
    begun = true;
}

void note(Code code, uint32_t a, uint32_t b)
{
    taskENTER_CRITICAL(&lock);
    if (!begun) begin();
    Entry &e = record.entries[record.next % ENTRIES];
    e.ms = (uint32_t)(esp_timer_get_time() / 1000);
    e.boot = (uint16_t)record.boot;
    e.code = code;
    e.unused = 0;
    e.a = a;
    e.b = b;
    record.next++;
    taskEXIT_CRITICAL(&lock);
}

static const char *name(uint8_t code)
{
    static const char *const names[] = {"?", "boot", "main loop", "queued", "latched", "acted", "draw owed", "drawn",
                                        "update begun", "update ended", "resting", "standby", "light standby",
                                        "resumed", "deep sleep", "usb", "stuck", "note", "held by"};
    return code < sizeof names / sizeof names[0] ? names[code] : "?";
}

void print()
{
    // Read in place, from the console's task, whose stack has no room for a copy: an event
    // written meanwhile may show in its place, which the boot and time tell.
    taskENTER_CRITICAL(&lock);
    if (!begun) begin();
    uint32_t next = record.next, boot = record.boot;
    taskEXIT_CRITICAL(&lock);
    uint32_t count = next < (uint32_t)ENTRIES ? next : ENTRIES;
    printf("trace: %u events kept of %u, this is boot %u\n", (unsigned)count, (unsigned)next, (unsigned)boot);
    for (uint32_t i = next - count; i != next; i++) {
        Entry e;
        taskENTER_CRITICAL(&lock);
        e = record.entries[i % ENTRIES];
        taskEXIT_CRITICAL(&lock);
        printf("trace: boot %u %8u.%03u s %-13s %08x %08x\n", (unsigned)e.boot, (unsigned)(e.ms / 1000),
               (unsigned)(e.ms % 1000), name(e.code), (unsigned)e.a, (unsigned)e.b);
    }
    printf("trace: end\n");
}

} // namespace Trace
