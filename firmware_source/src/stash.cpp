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

// The stash's blocks and files (stash.h).
#include "stash.h"
#include "board.h"
#include "cacheStats.h"
#include "esp_log.h"
#include <algorithm>
#include <string.h>

namespace Stash {

static const char *TAG = "stash";
static CacheStats::Counter stats("stash blocks");

// Without PSRAM, as many as the style sheets on the card read through before the stash was
// theirs (4 KB); with it, more, as they cost little there.
static constexpr uint32_t COUNT = BOARD_PSRAM ? 32 : 8;

struct Slot {
    File *owner = nullptr;
    uint32_t number = 0;   // its block's number in the file
    uint32_t length = 0;   // of its bytes, the file's
    uint64_t used = 0;     // when last pinned, for the least recently used
    uint16_t pins = 0;
    bool changed = false;
    uint8_t bytes[BLOCK];
};

// In the heap, not static RAM the board lacks: one array, made as the firmware starts (made
// later, the X3's larger allocations found holes left through the middle of the heap).
static Slot *slots = nullptr;
static uint64_t useClock = 0;

static Slot *table()
{
    if (!slots) slots = new Slot[COUNT];
    return slots;
}

void prepare() { table(); }
uint32_t blocks() { return COUNT; }

// What the blocks do to their files.
struct Access {
    static void writeBack(Slot &s);
    static int claim(File &file, uint32_t number);
};

// A changed block's bytes back in its file.
void Access::writeBack(Slot &s)
{
    if (!s.changed || !s.owner) return;
    s.changed = false;
    File &f = *s.owner;
    if (!f.file || f.broken) return;
    if (fseek(f.file, (long)s.number * BLOCK, SEEK_SET) != 0 || fwrite(s.bytes, 1, s.length, f.file) != s.length) {
        ESP_LOGW(TAG, "%s: block %u not written", f.name.c_str(), (unsigned)s.number);
        f.broken = true;
    }
}

// Block number of file, pinned: found where it is, else read into the slot least recently
// used of those not pinned, written back first if it was changed. -1 if every slot is pinned
// or the read failed.
int Access::claim(File &file, uint32_t number)
{
    Slot *t = table();
    for (uint32_t i = 0; i < COUNT; i++)
        if (t[i].owner == &file && t[i].number == number) {
            stats.hit();
            t[i].pins++;
            t[i].used = ++useClock;
            return (int)i;
        }
    int victim = -1;
    for (uint32_t i = 0; i < COUNT; i++) {
        if (t[i].pins) continue;
        if (victim < 0 || (t[i].owner == nullptr) > (t[victim].owner == nullptr) ||
            ((t[i].owner == nullptr) == (t[victim].owner == nullptr) && t[i].used < t[victim].used))
            victim = (int)i;
    }
    if (victim < 0) {
        ESP_LOGW(TAG, "%s: every block pinned", file.name.c_str());
        return -1;
    }
    Slot &s = t[victim];
    writeBack(s);
    s.owner = nullptr;
    stats.miss(BLOCK);
    uint32_t start = number * BLOCK;
    s.length = start < file.length ? std::min(BLOCK, file.length - start) : 0;
    // A block within the file's length may be past its end on the card, where a later block
    // was written back before it ever was: what was never written there reads as zeros.
    uint32_t got = 0;
    if (s.length) {
        clearerr(file.file);
        if (fseek(file.file, (long)start, SEEK_SET) != 0) {
            file.broken = true;
            return -1;
        }
        got = (uint32_t)fread(s.bytes, 1, s.length, file.file);
        if (got < s.length && ferror(file.file)) {
            file.broken = true;
            return -1;
        }
    }
    memset(s.bytes + got, 0, BLOCK - got);
    s.owner = &file;
    s.number = number;
    s.pins = 1;
    s.changed = false;
    s.used = ++useClock;
    return victim;
}

File::~File() { close(); }

bool File::open(const std::string &path, bool forWriting, bool create)
{
    close();
    name = path;
    writable = forWriting;
    broken = false;
    file = fopen(path.c_str(), writable ? "r+b" : "rb");
    if (!file && writable && create) file = fopen(path.c_str(), "w+b");
    if (!file) return false;
    length = 0;
    if (fseek(file, 0, SEEK_END) == 0) {
        long end = ftell(file);
        if (end > 0) length = (uint32_t)end;
    }
    return true;
}

bool File::flush()
{
    if (!file) return false;
    Slot *t = table();
    for (uint32_t i = 0; i < COUNT; i++)
        if (t[i].owner == this) Access::writeBack(t[i]);
    if (writable && fflush(file) != 0) broken = true;
    return !broken;
}

void File::discard()
{
    if (!file) return;
    Slot *t = table();
    for (uint32_t i = 0; i < COUNT; i++)
        if (t[i].owner == this && !t[i].pins) {
            t[i].owner = nullptr;
            t[i].changed = false;
        }
    length = 0;
}

void File::close()
{
    if (!file) return;
    flush();
    Slot *t = table();
    for (uint32_t i = 0; i < COUNT; i++)
        if (t[i].owner == this) {
            if (t[i].pins) ESP_LOGE(TAG, "%s: block %u closed while pinned", name.c_str(), (unsigned)t[i].number);
            t[i].owner = nullptr;
            t[i].pins = 0;
        }
    fclose(file);
    file = nullptr;
}

bool File::read(uint32_t at, void *out, uint32_t count)
{
    uint8_t *to = static_cast<uint8_t *>(out);
    while (count) {
        Pin pin(*this, at / BLOCK);
        if (!pin.ok()) return false;
        uint32_t offset = at % BLOCK;
        if (offset >= pin.length()) return false;   // past the end
        uint32_t n = std::min(count, pin.length() - offset);
        memcpy(to, pin.bytes() + offset, n);
        to += n;
        at += n;
        count -= n;
    }
    return true;
}

bool File::write(uint32_t at, const void *in, uint32_t count)
{
    const uint8_t *from = static_cast<const uint8_t *>(in);
    while (count) {
        Pin pin(*this, at / BLOCK, Pin::WRITE);
        if (!pin.ok()) return false;
        uint32_t offset = at % BLOCK;
        uint32_t n = std::min(count, BLOCK - offset);
        memcpy(pin.bytes() + offset, from, n);
        pin.wrote(offset + n);
        from += n;
        at += n;
        count -= n;
    }
    return true;
}

Pin::Pin(File &f, uint32_t number, Mode mode) : file(f)
{
    if (!file.file || file.broken || (mode == WRITE && !file.writable)) return;
    slot = Access::claim(file, number);
}

Pin::~Pin()
{
    if (slot >= 0) table()[slot].pins--;
}

uint8_t *Pin::bytes() { return table()[slot].bytes; }
uint32_t Pin::length() const { return table()[slot].length; }

void Pin::wrote(uint32_t end)
{
    Slot &s = table()[slot];
    s.changed = true;
    if (end > s.length) s.length = std::min(end, BLOCK);
    file.length = std::max(file.length, s.number * BLOCK + s.length);
}

} // namespace Stash
