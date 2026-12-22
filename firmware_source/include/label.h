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

#include <cstdlib>
#include <cstring>
#include <new>
#include "allocation.h"
#include <string>
#include <type_traits>
#include <utility>

// Text an interface element shows: a string literal (N_) where the compiler put it, in flash,
// or, for text made as the firmware runs (a book's title, a folder's name), a copy of its own.
// The menus' items are mostly literals; held as std::string, each name, description, and
// choice was copied to the heap, about 23 KB of them, which a board without PSRAM cannot
// spare. It is a pointer and a flag, where a std::string is 24 bytes and its copy besides.
//
// A character array converts as a literal, unowned: give anything that does not outlive the
// label (a buffer on the stack) as a std::string or a pointer, which are copied.
class Label {
public:
    Label() = default;
    template <size_t N> Label(const char (&literal)[N]) : text(literal) {}
    Label(const std::string &s) { assign(s.c_str(), s.size()); }
    // A pointer (a translation, an attribute) is copied: only an array is taken as a literal.
    template <typename T, typename = std::enable_if_t<std::is_same_v<T, const char *> || std::is_same_v<T, char *>>>
    Label(T s)
    {
        if (s) assign(s, strlen(s));
    }
    // Text that outlives the label, such as a table's names, kept where it is.
    static Label literal(const char *text)
    {
        Label label;
        label.text = text ? text : "";
        return label;
    }
    Label(const Label &other)
    {
        if (other.owned) assign(other.text, strlen(other.text));
        else text = other.text;
    }
    Label(Label &&other) noexcept : text(other.text), owned(other.owned)
    {
        other.text = "";
        other.owned = false;
    }
    Label &operator=(Label other) noexcept
    {
        std::swap(text, other.text);
        std::swap(owned, other.owned);
        return *this;
    }
    ~Label()
    {
        if (owned) memoryFree(const_cast<char *>(text));
    }

    const char *c_str() const { return text; }
    bool empty() const { return !*text; }
    operator std::string() const { return text; }
    bool operator==(const char *s) const { return strcmp(text, s) == 0; }
    bool operator!=(const char *s) const { return strcmp(text, s) != 0; }
    bool operator==(const std::string &s) const { return s == text; }
    bool operator!=(const std::string &s) const { return s != text; }

    friend std::string operator+(const std::string &a, const Label &b) { return a + b.text; }
    friend std::string operator+(const char *a, const Label &b) { return std::string(a) + b.text; }
    friend std::string operator+(const Label &a, const std::string &b) { return a.text + b; }
    friend std::string operator+(const Label &a, const char *b) { return std::string(a.text) + b; }

private:
    void assign(const char *s, size_t n)
    {
        if (!n) return;   // empty, as a default label is, without a copy
        // From the current pool, as a container's blocks (allocation.h): a menu's, kept.
        char *copy = static_cast<char *>(memoryAllocate(n + 1));
        if (!copy) throw std::bad_alloc();
        memcpy(copy, s, n);
        copy[n] = 0;
        text = copy;
        owned = true;
    }
    const char *text = "";
    bool owned = false;
};
