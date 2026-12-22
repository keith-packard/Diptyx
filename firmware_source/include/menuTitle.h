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

#include <string>
#include "art.h"

class Renderer;

// A titled menu's heading (MenuElement::title), set in the titles' face (Twin Sans SemiBold,
// FontHandler::TITLE_FAMILY) once and kept on the card as a picture of four levels of ink,
// so that drawing a menu again opens no face: the face's tables and glyphs took the X3's heap
// that a chapter's layout needed. A picture is made when one is missing, for its text (as
// translated), its size, and the room it has, so a change of language or menu text size
// makes new ones; it is held (Renderer::holdPicture) while a page shows it.
struct MenuTitle {
    Art::Picture picture;
    int width;      // the text's own width, which the picture's margins pass on either side
    int margin;     // the picture's columns before the text begins
    int ascent;     // its rows above the baseline
};

// The heading text at pixels if it fits room, else at smaller pixels, shortened if it still
// does not; false if no picture could be had, when the heading is drawn as text.
bool menuTitle(Renderer &renderer, const std::string &text, int pixels, int smaller, int room, MenuTitle &title);
