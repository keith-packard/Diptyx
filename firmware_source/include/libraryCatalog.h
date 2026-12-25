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
// took 0.9 MB). New books are written in batches, a run each, so gathering them holds at most
// a batch's entries; a book gone is flagged removed in its run; runs past a few are merged
// into larger ones, leaving the removed out; and the runs are read merged.
#include <functional>

namespace LibraryCatalog {

// The catalog brought up to date with the card's books: the card walked folder by folder,
// each read once, in the path order, beside the runs read in that order, a book at a time,
// so neither is held. A book only on the card is added, its entry gathered by
// BookHandler::catalogEntry (its record, or the book read once, as the library would read
// it); one only in the catalog, or whose file's size or time changed, is flagged removed (and
// the changed one added). With nothing changed, nothing is written. progress, when given, is
// told the books found so far, and how many the catalog held. Returns the books on the card,
// or -1 when the catalog could not be had.
int update(void (*progress)(int done, int of) = nullptr);
// The card's books may have changed (a host wrote to it, a book was added or removed): the
// next update looks at the card again. Until then, once it has looked since the firmware
// started, update reads the catalog as it is, without walking the card (2.3 s for the X3's
// 85 books), as only the firmware changes the card while it runs.
void cardChanged();
// Whether update would read the catalog as it is, without walking the card.
bool current();
// Raised whenever update walks the card, so what was made from the catalog before is made
// again.
uint32_t generation();

// Every book in an order from the first whose key is not below from, across the runs, merged
// by their keys: each with its key in that order, until each returns false. Returns whether
// the runs could all be read.
bool forEach(Catalog::Order order, const std::function<bool(const Catalog::Book &book, const std::string &key)> &each,
             const std::string &from = std::string());
// The same, giving only each book's key, its strings not read.
bool forEachKey(Catalog::Order order, const std::function<bool(const std::string &key)> &each,
                const std::string &from = std::string());
// Each author in one of the author orders, from the first whose part is not below from: its
// part (its keys up to their NUL), its name (its first book's author, as groupName gives it),
// and how many books it has, until each returns false. Only an author's first book's strings
// are read. Returns whether the runs could all be read.
bool forEachGroup(Catalog::Order order,
                  const std::function<bool(const std::string &part, const std::string &name, int books)> &each,
                  const std::string &from = std::string());
// The books of the group whose keys begin with part and a NUL, as a list shows them
// (Run::listing): begin is told how many there are, then each is given with its index in the
// order, in the order they lie in their runs (one removed too, flagged Catalog::REMOVED). Read in the order's own, as another order than
// the one the runs number them by (the author's, by title) puts them, they took a block from
// the card for nearly every book. Only their places (8 bytes a book) are held. Returns whether
// they could all be read.
bool groupBooks(Catalog::Order order, const std::string &part, const std::function<void(size_t count)> &begin,
                const std::function<void(size_t index, const Catalog::Book &book)> &each);
// The name of the group whose keys begin with part and a NUL (an author's name, a folder's),
// as the run holding its first book names it; empty if there is none.
std::string groupName(Catalog::Order order, const std::string &part);

}
