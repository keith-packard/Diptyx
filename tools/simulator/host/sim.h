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
// The simulator's program, shared by its parts.
#pragma once
#include <cstdint>
#include <cstdlib>
#include <new>
#include <string>
#include <vector>

namespace Sim {
extern bool verbose;
// Whether a host drives the simulator through a console (--console): the firmware's log and
// the console's answers go to it, as the device's go to its USB port.
extern bool console;
// Whether notes and text boxes show the soft keyboard, as on a device with no keyboard
// connected (--soft-keyboard), rather than take the computer's.
extern bool softKeyboard;
// Start the program again, with its arguments (esp_restart).
[[noreturn]] void restart();
// The panels as shown: each page upright (board.h), a byte of gray per pixel (0 black, 255 white),
// and a count that grows with each update.
const std::vector<uint8_t> &page(bool left);
uint32_t updates();
// Called by the panel (host/epd.cpp) when a page is shown.
void showPage(bool left, const unsigned char *frame);
// Write both pages, side by side, as a PNG.
bool savePng(const std::string &path);
// While one lives, malloc on this thread is the host's, outside the device's heap (heap.cpp),
// for the simulator's own work; free() takes such memory back as any other.
struct HostMemory {
    HostMemory();
    ~HostMemory();
};
// A task's stack of stack bytes and its control block, taken from the heap and kept, as
// ESP-IDF's FreeRTOS takes them (freertos.cpp).
void takeTaskMemory(uint32_t stack);
// The calling thread marked as the simulator's own (reading commands, watching the panel's
// pins), so the firmware does not take it for its main task: only the main task makes blocks
// in the memory pools, which have no lock, and a thread reading commands that was taken for
// it corrupted them while the main task used them (books crashed one run in thirty).
void hostThread();
// Whether the emulated heap is the device's (--tlsf x3): its regions, and what its drivers
// hold.
extern bool deviceHeap;
// An allocator of the host's memory, for the simulator's own containers (its queue of
// commands), which the device would never hold.
template <typename T> struct HostAllocator {
    using value_type = T;
    HostAllocator() = default;
    template <typename U> HostAllocator(const HostAllocator<U> &) {}
    T *allocate(size_t n)
    {
        HostMemory host;
        if (T *p = static_cast<T *>(malloc(n * sizeof(T)))) return p;
        throw std::bad_alloc();
    }
    void deallocate(T *p, size_t) { free(p); }
    template <typename U> bool operator==(const HostAllocator<U> &) const { return true; }
    template <typename U> bool operator!=(const HostAllocator<U> &) const { return false; }
};
using HostString = std::basic_string<char, std::char_traits<char>, HostAllocator<char>>;
// Whether a note or a text box is open, which the computer's keyboard types into.
bool typing();
// Text a note cut or copied since last asked, for the computer's clipboard; empty if none.
std::string takeCopied();
}
