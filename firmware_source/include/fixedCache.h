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

#pragma once

#include <cstdint>
#include <cstdlib>
#include <new>

// A lookup cache of a fixed number of slots, each holding one key and its value, found by a
// hash of the key: a new key takes its slot from whatever held it, so a miss falls back to
// looking the answer up again. The slots are one allocation, made when the first is claimed
// (or by reserve), never resized, so a cache that fills scatters nothing through the heap;
// a hash map allocated a node for every key, small blocks left wherever the heap had room,
// which kept the space around them from joining again when their neighbors were freed. If
// the slots cannot be allocated, nothing is kept and every lookup misses.
template <typename Value, unsigned Bits>
class FixedCache {
public:
    static constexpr size_t SLOTS = size_t(1) << Bits;
    FixedCache() = default;
    FixedCache(const FixedCache &) = delete;
    FixedCache &operator=(const FixedCache &) = delete;
    ~FixedCache() { release(); }

    // The value kept for key, or null.
    Value *find(uint64_t key)
    {
        if (!slots) return nullptr;
        Slot &s = slots[slotOf(key)];
        return s.key == key ? &s.value : nullptr;
    }
    // The slot for key, holding its value if kept, else a new Value{} replacing what the
    // slot held; null when the slots cannot be allocated.
    Value *claim(uint64_t key)
    {
        if (!reserve()) return nullptr;
        Slot &s = slots[slotOf(key)];
        if (s.key != key) {
            s.key = key;
            s.value = Value{};
        }
        return &s.value;
    }
    void put(uint64_t key, const Value &value)
    {
        if (Value *v = claim(key)) *v = value;
    }
    // Allocate the slots now, so they are placed where the heap is when this is called (at
    // startup, for a cache kept as long as the firmware runs).
    bool reserve()
    {
        if (slots) return true;
        slots = static_cast<Slot *>(malloc(sizeof(Slot) * SLOTS));
        if (!slots) return false;
        clear();
        return true;
    }
    // Forget every key, keeping the slots.
    void clear()
    {
        if (!slots) return;
        for (size_t i = 0; i < SLOTS; i++) new (&slots[i]) Slot{EMPTY, Value{}};
    }
    // Forget every key and free the slots.
    void release()
    {
        free(slots);
        slots = nullptr;
    }
    // Call f(value) for every value kept.
    template <typename F> void forEach(F &&f)
    {
        if (!slots) return;
        for (size_t i = 0; i < SLOTS; i++)
            if (slots[i].key != EMPTY) f(slots[i].value);
    }
    bool allocated() const { return slots != nullptr; }

private:
    static constexpr uint64_t EMPTY = ~uint64_t(0);
    struct Slot {
        uint64_t key;
        Value value;
    };
    static size_t slotOf(uint64_t key) { return (size_t)((key * 0x9E3779B97F4A7C15ull) >> (64 - Bits)); }
    Slot *slots = nullptr;
};
