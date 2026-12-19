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

#include "response.h"
#include "cacheStats.h"
#include "profile.h"
#include "esp_log.h"
#include "esp_timer.h"

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>

namespace Response {

static Card noCard() { return {}; }
Card (*cardTotals)() = noCard;
static Kinds noKinds(bool) { return {}; }
Kinds (*cardKinds)(bool) = noKinds;

#ifdef DIPTYX_PROFILE

namespace {

// The file calls on the card, as cardFs counts them: calls, bytes, and microseconds.
struct Calls {
    uint32_t opens = 0, reads = 0, seeks = 0, writes = 0, stats = 0, folders = 0, other = 0;
    uint64_t readBytes = 0, writeBytes = 0, us = 0;
};

Calls callTotals()
{
    Calls c;
    for (CacheStats::Counter *k = CacheStats::Counter::head(); k; k = k->next) {
        if (strncmp(k->name, "card ", 5) != 0) continue;
        const char *what = k->name + 5;
        uint32_t n = k->misses;
        c.us += k->micros;
        if (!strcmp(what, "open")) c.opens += n;
        else if (!strcmp(what, "read")) { c.reads += n; c.readBytes += k->missBytes; }
        else if (!strcmp(what, "seek")) c.seeks += n;
        else if (!strcmp(what, "write")) { c.writes += n; c.writeBytes += k->missBytes; }
        else if (!strcmp(what, "stat") || !strcmp(what, "fstat") || !strcmp(what, "access")) c.stats += n;
        else if (!strncmp(what, "folder", 6)) c.folders += n;
        else c.other += n;
    }
    return c;
}

std::mutex lock;
bool open = false;
unsigned first = 0, presses = 0;
int64_t queued = 0, latchedAt = 0, waitedUs = 0, idleUs = 0;
int64_t firstStart = 0, firstEnd = 0, lastEnd = 0;
int updates = 0;
int64_t spiTotal = 0, busyTotal = 0;
Card cardBefore;
Calls callsBefore;
Kinds kindsBefore;
int64_t spansBefore[PROFILE_COUNT];   // the profile's components' own times (profile.h)

}

void latched(unsigned number, int64_t queuedAt)
{
    std::lock_guard<std::mutex> g(lock);
    presses++;
    if (open) return;   // a press taken before the last one's ready: one account for both
    open = true;
    first = number;
    presses = 1;
    queued = queuedAt;
    latchedAt = esp_timer_get_time();
    waitedUs = idleUs = 0;
    firstStart = firstEnd = lastEnd = 0;
    updates = 0;
    spiTotal = busyTotal = 0;
    cardBefore = cardTotals();
    callsBefore = callTotals();
    kindsBefore = cardKinds(true);
    memcpy(spansBefore, profileSelfUs, sizeof spansBefore);
}

void panelWait(int64_t from)
{
    std::lock_guard<std::mutex> g(lock);
    if (open) waitedUs += esp_timer_get_time() - from;
}

void idle(int64_t from)
{
    std::lock_guard<std::mutex> g(lock);
    if (open) idleUs += esp_timer_get_time() - from;
}

void update(int64_t start, int64_t end, int64_t spiUs, int64_t busyUs, bool refreshed)
{
    std::lock_guard<std::mutex> g(lock);
    if (!open || end < latchedAt) return;
    spiTotal += spiUs;
    busyTotal += busyUs;
    if (!refreshed) return;
    if (!updates++) {
        firstStart = start;
        firstEnd = end;
    }
    lastEnd = end;
}

void ready(unsigned number)
{
    std::lock_guard<std::mutex> g(lock);
    if (!open || number < first) return;
    open = false;
    int64_t now = esp_timer_get_time();
    Card card = cardTotals();
    Calls calls = callTotals();
    int64_t cardUs = (int64_t)(calls.us - callsBefore.us);
    int64_t wall = now - latchedAt;
    int64_t cpu = wall - cardUs - waitedUs - idleUs;
    auto ms = [](int64_t us) { return (long long)((us + 500) / 1000); };
    auto from = [&](int64_t t) { return t ? ms(t - queued) : -1LL; };
    ESP_LOGI("response",
             "account #%u (%u presses): latched %lld, starts %lld, shown %lld, last update %lld, ready %lld ms; "
             "main %lld ms: cpu %lld, card %lld, panel waits %lld, idle %lld; "
             "card calls: %u opens, %u reads of %llu bytes, %u seeks, %u writes of %llu bytes, %u stats, %u folder, %u other; "
             "sectors: %u reads of %u in %lld ms, %u writes of %u in %lld ms; "
             "updates: %d, spi %lld ms, busy %lld ms",
             first, presses, ms(latchedAt - queued), from(firstStart), from(firstEnd), from(lastEnd), ms(now - queued),
             ms(wall), ms(cpu), ms(cardUs), ms(waitedUs), ms(idleUs),
             calls.opens - callsBefore.opens, calls.reads - callsBefore.reads,
             (unsigned long long)(calls.readBytes - callsBefore.readBytes), calls.seeks - callsBefore.seeks,
             calls.writes - callsBefore.writes, (unsigned long long)(calls.writeBytes - callsBefore.writeBytes),
             calls.stats - callsBefore.stats, calls.folders - callsBefore.folders, calls.other - callsBefore.other,
             card.reads - cardBefore.reads, card.readSectors - cardBefore.readSectors, ms(card.readUs - cardBefore.readUs),
             card.writes - cardBefore.writes, card.writeSectors - cardBefore.writeSectors,
             ms(card.writeUs - cardBefore.writeUs), updates, ms(spiTotal), ms(busyTotal));
    // The file calls by kind: calls, KB, and ms each, and the most files open at once.
    static const char *const names[KINDS] = {"book", "font", "record", "index", "other"};
    Kinds kinds = cardKinds(false);
    char line[256];
    int at = 0;
    for (int k = 0; k < KINDS; k++)
        at += snprintf(line + at, sizeof line - at, " %s %u/%lluK/%lldms", names[k], (unsigned)(kinds.calls[k] - kindsBefore.calls[k]),
                       (unsigned long long)((kinds.bytes[k] - kindsBefore.bytes[k]) / 1024),
                       ms((int64_t)(kinds.us[k] - kindsBefore.us[k])));
    ESP_LOGI("response", "account #%u files:%s; open at most %d", first, line, kinds.peakOpen);
    // The profile's components' own times in the press, in ms (those over 0.5 ms), each
    // component less the components within it; with the card's and the waits' time, the rest
    // of the main task's is computing the profile has no component for.
    char spans[400];
    int n = 0;
    spans[0] = 0;
    for (int k = 0; k < PROFILE_COUNT; k++) {
        int64_t us = profileSelfUs[k] - spansBefore[k];
        if (us >= 500) n += snprintf(spans + n, sizeof spans - n, " %s=%lld", profileNames[k], (long long)((us + 500) / 1000));
    }
    ESP_LOGI("response", "account #%u spans:%s", first, spans);
}

#endif

}
