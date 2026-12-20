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

#include "catalog.h"

// The library's books, kept on the card in the catalog (catalog.h) rather than in memory:
// for a board without PSRAM, which cannot hold every book's record (the Diptyx's 671 books
// took 0.9 MB). Its books are written in batches, a run each, so gathering them holds at
// most a batch's entries; the runs are read merged. For now every run is written again when
// the card's books change; updating them in place, and merging small runs into larger ones,
// come with more books.
#include <functional>

namespace LibraryCatalog {

// The catalog brought up to date with the card's books: each folder read once, as the
// library's listing reads them, and the books found compared with the runs' by path, size,
// and time. When any differ, the runs are written again, a batch of books at a time, each
// book's entry gathered by BookHandler::catalogEntry (its record, or the book read once, as
// the library would read it). progress, when given, is told how far it has got, in books, of
// how many. Returns the books listed, or -1 when the catalog could not be had.
int update(void (*progress)(int done, int of) = nullptr);

// Every book in an order, across the runs, merged by their keys: each with its key in that
// order, until each returns false. Returns whether the runs could all be read.
bool forEach(Catalog::Order order, const std::function<bool(const Catalog::Book &book, const std::string &key)> &each);

}
