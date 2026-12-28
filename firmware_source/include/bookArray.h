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


// An open book's arrays that grow with its chapters and its table of contents (Book's
// chapterPageCounts, chapterEstimated, chapterSides, chapterLastPages, and tocPages).
//
// With PSRAM, vectors in the view's pool. Without, each keeps its first HEAD elements in a block
// of the view's pool, made as the first is added, and the rest in a scratch file on the card
// (book_data/arrays.tmp), read and written through the stash (stash.h): in extents each twice the
// last, whose places the block keeps, so an array costs a pointer and a count until it is used,
// and its block alone however long it grows. A book of 1,000 chapters held about 17 KB in these
// arrays; most books have fewer than HEAD chapters and never touch the card. The file is shared by
// every array, its space taken in turn and taken again from its start once no array is left
// (as the book's view closes); what it holds is the book's record's, which writes it out.
//
// The elements are read and written by value: an element is a proxy (Ref) to assign through,
// and iteration gives copies.
#pragma once
#include "allocation.h"
#include "board.h"
#include <cstddef>
#include <iterator>
#include <stdint.h>
#include <string.h>
#include <type_traits>
#include <utility>
#include <vector>

#if BOARD_PSRAM

template <typename T, uint32_t = 32>
using BookArray = std::vector<T, Memory::View<T>>;

#else

namespace BookArrays {
// A scratch file and the arrays in it, each begun afresh once its arrays are gone: the book's
// (arrays.tmp), a paragraph's resolving by the bidirectional algorithm (bidi.tmp), the
// floats waiting for a page past those kept in memory (floats.tmp), and the characters of a
// line drawn as it ends (line.tmp), whose arrays come and go with each layout.
struct Arena;
extern Arena book, bidi, floats, line;
// Space for bytes in an arena's file, at at; false if the file cannot be had.
bool take(Arena &arena, uint32_t bytes, uint32_t &at);
// Bytes read from or written to it; a read that fails gives zeros.
void read(Arena &arena, uint32_t at, void *out, uint32_t length);
void write(Arena &arena, uint32_t at, const void *in, uint32_t length);
// A block for an array (the view's, Memory::View, for the book's, else the current
// pool's), counted, and given back: the last of an arena's given back closes its file, so the
// next is made afresh.
void *made(Arena &arena, size_t bytes);
void given(Arena &arena, void *block);
} // namespace BookArrays

// HEAD elements are kept in the block; more, for an array most often longer than 32 (a
// paragraph's classes), keeps those in memory.
template <typename T, uint32_t HEAD = 32>
class BookArray {
    static_assert(std::is_trivially_copyable<T>::value, "kept as bytes");
    static constexpr uint32_t EXTENTS = 16, NONE = UINT32_MAX;
    struct Block {
        T held[HEAD];
        uint32_t extents[EXTENTS];   // extent k: HEAD << k elements, at this place in the file
    };
    Block *block = nullptr;
    uint32_t count = 0;
    BookArrays::Arena *arena = &BookArrays::book;

    // Element i's place in the file (i at least HEAD), its extent made if make.
    bool place(uint32_t i, bool make, uint32_t &at)
    {
        uint32_t j = i - HEAD, k = 0;
        while (k < EXTENTS && j >= (HEAD << k)) j -= HEAD << k, k++;
        if (k == EXTENTS) return false;
        if (block->extents[k] == NONE) {
            if (!make || !BookArrays::take(*arena, (HEAD << k) * sizeof(T), block->extents[k])) return false;
        }
        at = block->extents[k] + j * sizeof(T);
        return true;
    }
    bool place(uint32_t i, uint32_t &at) const { return const_cast<BookArray *>(this)->place(i, false, at); }
    void made()
    {
        if (block) return;
        block = static_cast<Block *>(BookArrays::made(*arena, sizeof(Block)));
        for (uint32_t &e : block->extents) e = NONE;
    }

public:
    using value_type = T;
    BookArray() = default;
    // An array in another arena than the book's.
    explicit BookArray(BookArrays::Arena &in) : arena(&in) {}
    ~BookArray() { BookArrays::given(*arena, block); }
    BookArray(const BookArray &other) : arena(other.arena) { *this = other; }
    BookArray(BookArray &&other) noexcept { swap(other); }
    BookArray &operator=(const BookArray &other)
    {
        if (this == &other) return *this;
        clear();
        for (uint32_t i = 0; i < other.count; i++) push_back(other.get(i));
        return *this;
    }
    BookArray &operator=(BookArray &&other) noexcept
    {
        swap(other);
        return *this;
    }
    void swap(BookArray &other) noexcept
    {
        std::swap(block, other.block);
        std::swap(count, other.count);
        std::swap(arena, other.arena);
    }

    size_t size() const { return count; }
    bool empty() const { return count == 0; }
    // Emptied, its block and extents kept for what is added next.
    void clear() { count = 0; }

    T get(uint32_t i) const
    {
        if (i < HEAD) return block->held[i];
        T v{};
        uint32_t at;
        if (place(i, at)) BookArrays::read(*arena, at, &v, sizeof v);
        return v;
    }
    void set(uint32_t i, const T &v)
    {
        if (i < HEAD) {
            block->held[i] = v;
            return;
        }
        uint32_t at;
        if (place(i, true, at)) BookArrays::write(*arena, at, &v, sizeof v);
    }
    void push_back(const T &v)
    {
        made();
        set(count++, v);
    }
    void pop_back()
    {
        if (count) count--;
    }
    T back() const { return get(count - 1); }
    void resize(size_t n, const T &v = T())
    {
        if (n < count) count = (uint32_t)n;
        while (count < n) push_back(v);
    }
    void assign(size_t n, const T &v)
    {
        clear();
        resize(n, v);
    }
    template <typename It, typename = decltype(*std::declval<It>())>
    void assign(It first, It last)
    {
        clear();
        for (; first != last; ++first) push_back(*first);
    }

    // An element, read as a T and assigned through.
    class Ref {
    public:
        // Not copied, so one passed through a printf's "..." is refused at compiling (it would
        // be read as its bytes, a pointer and an index): cast it to T there.
        Ref(const Ref &) = delete;
        operator T() const { return array.get(i); }
        Ref &operator=(const T &v)
        {
            array.set(i, v);
            return *this;
        }
        Ref &operator=(const Ref &other) { return *this = (T)other; }
        Ref &operator+=(const T &v) { return *this = (T)(array.get(i) + v); }
        Ref &operator-=(const T &v) { return *this = (T)(array.get(i) - v); }
    private:
        friend class BookArray;
        Ref(BookArray &array, uint32_t i) : array(array), i(i) {}
        BookArray &array;
        uint32_t i;
    };
    Ref operator[](size_t i) { return Ref(*this, (uint32_t)i); }
    T operator[](size_t i) const { return get((uint32_t)i); }

    class const_iterator {
    public:
        using iterator_category = std::input_iterator_tag;
        using value_type = T;
        using difference_type = std::ptrdiff_t;
        using pointer = void;
        using reference = T;
        T operator*() const { return array->get(i); }
        const_iterator &operator++()
        {
            i++;
            return *this;
        }
        bool operator!=(const const_iterator &other) const { return i != other.i; }
        bool operator==(const const_iterator &other) const { return i == other.i; }
    private:
        friend class BookArray;
        const_iterator(const BookArray *array, uint32_t i) : array(array), i(i) {}
        const BookArray *array;
        uint32_t i;
    };
    const_iterator begin() const { return const_iterator(this, 0); }
    const_iterator end() const { return const_iterator(this, count); }
};

#endif
