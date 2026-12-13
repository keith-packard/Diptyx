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
#include <stdint.h>
#include <string>
#include <vector>
#include "renderer.h"

// A bar that rises from the bottom of the left page over what it showed, next to the
// buttons that drive it: a message, then a row of buttons drawn as the keyboard's keys.
// The page buttons move between them, and the middle button chooses one.
class ChoiceBar {
public:
    ChoiceBar(Renderer *renderer, unsigned char *leftPage, std::string message, std::vector<std::string> choices,
              int selected = 0);
    void show();
    void left();
    void right();
    int chosen() const { return selected; }
    // Draw the bar: with draft, in black and white (Epd::draftPicture), which the main loop
    // finishes in gray after a pause. A move is owed to the menus' drawing
    // (MenuHandler::drawEntry), which calls this once no press waits.
    void draw(bool draft = false);

private:
    Renderer *renderer;
    unsigned char *leftPage;
    std::string message;
    std::vector<std::string> choices;
    int selected;
    std::vector<uint8_t> under; // the page as it was, under the bar
};
