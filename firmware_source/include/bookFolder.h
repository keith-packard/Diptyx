/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */
#pragma once

// A book's own folder on the card (/sdcard/book_data/compiled/HASH, where its compiled
// chapters were kept before chapters were laid out in a single pass), for what is made from
// the book and kept for it: its pictures' masters. The folder holds only what was made from
// one version of the book: a book.id names it (the book's path, size, and time), and another
// version's folder is emptied as it is first used.

#include <string>

namespace BookFolder {

// The folder made ready for the book at bookPath (made, or emptied if another version of
// the book, or an older firmware's compiled chapters, filled it): whether it can be used.
bool prepare(const std::string &bookPath);
// The book's folder, and the master of its picture at imagePath (normalised), or with alpha,
// of its alpha (a shape-outside's, Image::alphaOnly).
std::string folder(const std::string &bookPath);
std::string pictureFile(const std::string &bookPath, const std::string &imagePath, bool alpha = false);
// The book checked last forgotten as the book's mode ends (Memory::enterMode), so the next
// opening checks its folder again.
void endMode();

}   // namespace BookFolder
