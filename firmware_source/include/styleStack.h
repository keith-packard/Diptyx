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

// The styles of the elements open around the one being laid out (HtmlParser::styleHierarchy),
// outermost first.
//
// With PSRAM, a deque. Without, the innermost TOP are kept in memory, and those outside them on
// the card (book_data/stylesN.tmp, through the stash), so the stack costs TOP styles of memory
// however deep the elements nest (TokenBound::DEPTH_MOST, 64, is about 22 KB of styles). A style
// on the card is a record that never changes, its values and strings and the place of the one
// outside it, so a copy of the stack (HtmlParser::save, before measuring) shares the records
// below it and copies only the styles in memory; what a copy adds is written past every record,
// and the file is cut back to the stack's own records whenever no copy shares them.
//
// Only the innermost styles are in memory: back() is a reference that lasts until the stack
// grows TOP deeper or shrinks past it, and one further out is read by value.
#pragma once
#include "board.h"
#include "styleHandler.h"
#include <deque>
#include <memory>
#include <stdint.h>

#if BOARD_PSRAM

using StyleStack = std::deque<Style>;

#else

class StyleStack {
public:
    // The styles kept in memory at most; at least FLOOR of them are, while there are that many,
    // so a parent's style is read from memory.
    static constexpr size_t TOP = 8, FLOOR = 2;

    StyleStack() = default;
    StyleStack(const StyleStack &other) = default;
    StyleStack(StyleStack &&other) noexcept { swap(other); }
    StyleStack &operator=(const StyleStack &other);
    // Swapped, so putting a saved stack back allocates nothing (HtmlParser::restore).
    StyleStack &operator=(StyleStack &&other) noexcept
    {
        swap(other);
        return *this;
    }
    void swap(StyleStack &other) noexcept;

    size_t size() const { return deep + top.size(); }
    bool empty() const { return size() == 0; }
    Style &back() { return top.back(); }
    const Style &back() const { return top.back(); }
    // Style i, from the outermost.
    Style operator[](size_t i) const;
    void push_back(const Style &style);
    Style &emplace_back();
    void pop_back();
    // Shortened to n styles (never lengthened).
    void resize(size_t n);
    void assign(size_t n, const Style &style);
    void clear();

private:
    // The styles in memory: a ring of TOP, used at both ends as a deque was, which freed and
    // made a chunk of styles again each time the stack's depth crossed one (256,000 blocks
    // over the corpora). Each slot's style is made as the ring first reaches it and kept as
    // styles come and go, its strings keeping their room; each its own block, so the parser
    // holding the stack is small (held in place, the ring took 2.8 KB of the parser, which the
    // X3's broken-up book pool could not give whole).
    class Ring {
    public:
        Ring() = default;
        Ring(const Ring &other) { *this = other; }
        Ring &operator=(const Ring &other)
        {
            if (this == &other) return *this;
            clear();
            for (size_t i = 0; i < other.count; i++) push_back(other[i]);
            return *this;
        }
        size_t size() const { return count; }
        bool empty() const { return count == 0; }
        Style &operator[](size_t i) { return *slots[(first + i) % TOP]; }
        const Style &operator[](size_t i) const { return *slots[(first + i) % TOP]; }
        Style &front() { return (*this)[0]; }
        Style &back() { return (*this)[count - 1]; }
        const Style &back() const { return (*this)[count - 1]; }
        void push_back(const Style &style) { slot((first + count) % TOP) = style; count++; }
        Style &emplace_back()
        {
            Style &made = slot((first + count) % TOP);
            made = Style();
            count++;
            return made;
        }
        void pop_back() { count--; }
        void pop_front()
        {
            first = (first + 1) % TOP;
            count--;
        }
        void push_front(Style &&style)
        {
            size_t at = (first + TOP - 1) % TOP;
            slot(at) = std::move(style);
            first = at;
            count++;
        }
        void clear() { first = count = 0; }
        void swap(Ring &other) noexcept
        {
            for (size_t i = 0; i < TOP; i++) slots[i].swap(other.slots[i]);
            std::swap(first, other.first);
            std::swap(count, other.count);
        }

    private:
        // Made before the count counts it, so a style that cannot be made leaves the ring as
        // it was.
        Style &slot(size_t i)
        {
            if (!slots[i]) slots[i] = std::make_unique<Style>();
            return *slots[i];
        }
        std::unique_ptr<Style> slots[TOP];
        size_t first = 0, count = 0;
    };
    struct Store;
    static constexpr uint32_t NONE = UINT32_MAX;
    Ring top;
    std::shared_ptr<Store> store;
    uint32_t head = NONE;  // the record of the innermost style on the card
    uint32_t headEnd = 0;  // where that record ends
    uint32_t deep = 0;     // the styles on the card
    // The outermost in memory written to the card, or the innermost on the card read back.
    bool spill();
    void refill();
    // The file cut back to the stack's records, when no copy shares them.
    void trim();
};

#endif
