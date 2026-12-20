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

#include <ctype.h>
#include <string_view>

// Text taken apart as string streams took it, without them: a stream brings in the C++
// library's locale, about 4 KB of static data that a board without PSRAM gives its heap.

// Each word of text, in order: the runs between the C locale's white space, as a stream's
// operator>> reads them.
template <typename F> void forEachWord(std::string_view text, F &&each)
{
    size_t i = 0, n = text.size();
    while (true) {
        while (i < n && isspace((unsigned char)text[i])) i++;
        if (i >= n) return;
        size_t j = i;
        while (j < n && !isspace((unsigned char)text[j])) j++;
        each(text.substr(i, j - i));
        i = j;
    }
}

// Each field of text between delimiters, in order, as std::getline reads them: empty fields
// between two delimiters count, a delimiter at the end begins none, and empty text has none.
template <typename F> void forEachField(std::string_view text, char delimiter, F &&each)
{
    size_t i = 0, n = text.size();
    while (i < n) {
        size_t j = text.find(delimiter, i);
        if (j == std::string_view::npos) j = n;
        each(text.substr(i, j - i));
        i = j + 1;
    }
}
