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

// The styles of the open elements (styleStack.h): without PSRAM, those outside the innermost
// few kept on the card.
#include "styleStack.h"

#if !BOARD_PSRAM
#include "stash.h"
#include <string>

namespace {
// A style on the card: the record outside it and where that ends, its values, and its strings'
// lengths, the strings following.
struct Header {
    uint32_t prev, prevEnd;
    StyleValues values;
    uint32_t lengths[4];
};

std::string *strings(Style &style, int i)
{
    switch (i) {
    case 0: return &style.floatOffset;
    case 1: return &style.snapLength;
    case 2: return &style.shapeOutside;
    default: return &style.shapeMargin;
    }
}

// The record at at: its header, and its style when style is given; false if it cannot be read.
bool readRecord(Stash::File &file, uint32_t at, Header &header, Style *style)
{
    if (!file.read(at, &header, sizeof header)) return false;
    if (!style) return true;
    static_cast<StyleValues &>(*style) = header.values;
    uint32_t place = at + sizeof header;
    for (int i = 0; i < 4; i++) {
        std::string &s = *strings(*style, i);
        s.resize(header.lengths[i]);
        if (!s.empty()) file.read(place, &s[0], header.lengths[i]);
        place += header.lengths[i];
    }
    return true;
}

// The files in use, one a stack and its copies: nested parsers (a box measured, a table's
// columns) each have their own.
uint32_t filesUsed = 0;
}

struct StyleStack::Store {
    Stash::File file;
    int number = -1;
    uint32_t end = 0;   // where the next record goes
    ~Store()
    {
        file.close();
        if (number >= 0) filesUsed &= ~(1u << number);
    }
};

StyleStack &StyleStack::operator=(const StyleStack &other)
{
    if (this != &other) {
        StyleStack copy(other);
        swap(copy);
    }
    return *this;
}

void StyleStack::swap(StyleStack &other) noexcept
{
    top.swap(other.top);
    store.swap(other.store);
    std::swap(head, other.head);
    std::swap(headEnd, other.headEnd);
    std::swap(deep, other.deep);
}

void StyleStack::trim()
{
    if (store && store.use_count() == 1) store->end = head == NONE ? 0 : headEnd;
}

bool StyleStack::spill()
{
    if (!store) {
        int number = 0;
        while (number < 32 && (filesUsed & (1u << number))) number++;
        if (number == 32) return false;
        auto made = std::make_shared<Store>();
        if (!made->file.open("/sdcard/book_data/styles" + std::to_string(number) + ".tmp", true, true)) return false;
        made->number = number;
        filesUsed |= 1u << number;
        store = std::move(made);
    }
    trim();
    Style &style = top.front();
    Header header{head, headEnd, style, {}};
    uint32_t length = sizeof header;
    for (int i = 0; i < 4; i++) length += header.lengths[i] = (uint32_t)strings(style, i)->size();
    uint32_t at = store->end, place = at + sizeof header;
    if (!store->file.write(at, &header, sizeof header)) return false;
    for (int i = 0; i < 4; i++) {
        const std::string &s = *strings(style, i);
        if (!s.empty() && !store->file.write(place, s.data(), (uint32_t)s.size())) return false;
        place += (uint32_t)s.size();
    }
    store->end = at + length;
    head = at;
    headEnd = at + length;
    deep++;
    top.pop_front();
    return true;
}

void StyleStack::refill()
{
    Header header;
    Style style;
    if (!readRecord(store->file, head, header, &style)) {
        header.prev = NONE;
        header.prevEnd = 0;
    }
    top.push_front(std::move(style));
    head = header.prev;
    headEnd = header.prevEnd;
    deep--;
    trim();
}

Style StyleStack::operator[](size_t i) const
{
    if (i >= deep) return top[i - deep];
    uint32_t at = head;
    Header header;
    for (size_t j = deep - 1; j > i; j--) {
        if (!readRecord(store->file, at, header, nullptr)) return Style();
        at = header.prev;
    }
    Style style;
    readRecord(store->file, at, header, &style);
    return style;
}

void StyleStack::push_back(const Style &style)
{
    if (top.size() >= TOP) spill();
    top.push_back(style);
}

Style &StyleStack::emplace_back()
{
    if (top.size() >= TOP) spill();
    return top.emplace_back();
}

void StyleStack::pop_back()
{
    if (!top.empty()) top.pop_back();
    while (top.size() < FLOOR && deep > 0) refill();
}

void StyleStack::resize(size_t n)
{
    if (n == 0) {
        clear();
        return;
    }
    while (size() > n) pop_back();
}

void StyleStack::clear()
{
    top.clear();
    head = NONE;
    headEnd = 0;
    deep = 0;
    trim();
}

void StyleStack::assign(size_t n, const Style &style)
{
    // A copy first: style may be one of the stack's own.
    Style kept(style);
    clear();
    for (size_t i = 0; i < n; i++) push_back(kept);
}

#endif
