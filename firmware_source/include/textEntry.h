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
#include "softKeyboard.h"

// A box for typing text with the device's controls, such as a Wi-Fi password: a panel that
// rises from the bottom of the page over what the page showed, holding the title, the
// prompt, the box with the text, and the soft keyboard (softKeyboard.h), whose Cancel and
// Done end it and whose arrows move the insertion point through the text. Everything is set
// in the menu font and sized from the menu text size.
class TextEntry {
public:
    enum class Outcome { Typing, Done, Cancelled };

    // initial is the text to start from, such as a saved password, to be edited.
    TextEntry(Renderer *renderer, unsigned char *leftPage, unsigned char *rightPage,
              std::string title, std::string prompt, std::string initial = "");
    // Draw the panel over the pages as they are, the first time.
    void show();
    // Start on a key of this kind rather than where the keyboard would.
    void startOn(SoftKeyboard::Kind kind) { keyboard.select(kind); }
    Outcome up();
    Outcome down();
    Outcome left();
    Outcome right();
    // Center: the highlighted key, typed through the input events, as a keyboard's keys
    // are (MenuHandler::textKey and textCharacter); Done and Cancel finish the entry there.
    void press();
    // Typing from a keyboard: text inserted, the character before the insertion point erased,
    // and the insertion point moved.
    void type(const std::string &text);
    void erase();
    void moveInsertion(int step);
    const std::string &text() const { return typed; }
    const std::string &heading() const { return title; }
    const std::string &question() const { return prompt; }
    bool spread() const { return keyboard.spread(); }
    // Draw the changes owed since the last drawing (see owe): with draft, in black and white
    // (Epd::draftPicture), which the main loop finishes in gray after a pause.
    void drawChange(bool draft);

private:
    // The layout, in pixels with y growing up: the top of the keyboard, the framed box above,
    // and the text box in it.
    struct Panel {
        std::vector<std::string> prompt;
        int top, dialogBottom, dialogTop, boxBottom, boxHeight;
    };
    Panel panel();
    void drawGround(const Panel &p);
    void drawText(const Panel &p);
    void redraw(bool text, bool keys);
    void updateText();
    void updateKeys();
    void owe(bool keys);

    Renderer *renderer;
    unsigned char *leftPage, *rightPage;
    std::string title, prompt, typed;
    SoftKeyboard keyboard;
    size_t cursor = 0; // where typing inserts, in bytes of typed
    bool owedKeys = false; // whether the keys changed since they were last drawn
    std::vector<uint8_t> leftUnder, rightUnder; // the pages as they were, under the panel
};
