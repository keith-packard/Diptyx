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

#include "frame.h"
#include "textEntry.h"
#include <ctype.h>
#include <string.h>
#include <algorithm>
#include "UIElements.h"
#include "device.h"
#include "menuHandler.h"

static const int MARGIN = boardPixels(16);  // pixels around the keys and the text

#include "translation.h"

TextEntry::TextEntry(Renderer *renderer, unsigned char *leftPage, unsigned char *rightPage,
                     std::string title, std::string prompt, std::string initial)
    : renderer(renderer), leftPage(leftPage), rightPage(rightPage), title(std::move(title)), prompt(std::move(prompt)),
      typed(std::move(initial)), keyboard(renderer)
{
    // Text its caller marked only (N_) is translated here; translated text is left as it is.
    this->title = Translation::text(this->title);
    this->prompt = Translation::text(this->prompt);
    cursor = typed.size();
    // Text to start from, such as a saved password, is usually used as it is: start on Done.
    if (!typed.empty()) keyboard.selectLast();
}

// The keys rise from the bottom of the page, next to the buttons that drive them, over
// what the page showed. Above them, centered between them and the page's title, a framed
// box holds the title, the prompt, and the box holding what has been typed. When these do
// not fit, keys and gaps shrink together. y grows up the page.
TextEntry::Panel TextEntry::panel()
{
    MenuMetrics m = menuMetrics(renderer);
    Panel p;
    p.prompt = renderer->wrapUiText(prompt, false, m.pixels, EPD_HEIGHT - 4 * MARGIN);
    p.boxHeight = m.titleAscent + m.titleDescent + 2 * m.pad;
    int dialog = MARGIN + (1 + p.prompt.size()) * m.line + m.pixels / 2 + p.boxHeight + MARGIN;
    p.top = keyboard.fit(EPD_WIDTH - m.statusTop - m.titleHeight - dialog);
    int below = (EPD_WIDTH - m.statusTop - m.titleHeight - p.top - dialog) / 2;
    p.dialogBottom = p.top + std::max(MARGIN / 2, below);
    p.dialogTop = p.dialogBottom + dialog;
    p.boxBottom = p.dialogBottom + MARGIN;
    return p;
}

// The text's framed box, over what each page showed; the keyboard draws its own ground.
void TextEntry::drawGround(const Panel &p)
{
    memcpy(leftPage, leftUnder.data(), leftUnder.size());
    if (keyboard.spread()) memcpy(rightPage, rightUnder.data(), rightUnder.size());
    keyboard.draw(leftPage, rightPage);
    renderer->framebuffer = leftPage;
    int x = MARGIN / 2, width = EPD_HEIGHT - MARGIN;
    renderer->drawRectangle(x - 4, p.dialogBottom - 4, width + 8, p.dialogTop - p.dialogBottom + 8, false);
    renderer->drawRectangle(x, p.dialogBottom, width, p.dialogTop - p.dialogBottom, true);
    renderer->drawRectangle(x + 2, p.dialogBottom + 2, width - 4, p.dialogTop - p.dialogBottom - 4, false);
}

// The title, the prompt, and the box holding what has been typed.
void TextEntry::drawText(const Panel &p)
{
    MenuMetrics m = menuMetrics(renderer);
    int width = EPD_HEIGHT - 4 * MARGIN;
    renderer->framebuffer = leftPage;
    int baseline = p.dialogTop - MARGIN - m.ascent;
    renderer->drawUiText(2 * MARGIN, baseline, renderer->fitUiText(title, true, m.pixels, width), m.pixels, true);
    for (const std::string &line : p.prompt) {
        baseline -= m.line;
        renderer->drawUiText(2 * MARGIN, baseline, line, m.pixels, false);
    }
    // The box shows the end of the text when all of it does not fit.
    renderer->drawRectangle(2 * MARGIN, p.boxBottom, width, p.boxHeight, true);
    renderer->drawRectangle(2 * MARGIN + 2, p.boxBottom + 2, width - 4, p.boxHeight - 4, false);
    // The text shown starts early enough to keep the insertion point in the box, and the
    // insertion point is a bar between characters.
    int room = width - 2 * m.pad - 8;
    size_t start = 0;
    while (start < cursor && renderer->uiTextWidth(typed.substr(start, cursor - start), false, m.titlePixels) > room) start++;
    std::string shown = typed.substr(start);
    while (!shown.empty() && renderer->uiTextWidth(shown, false, m.titlePixels) > room) shown.pop_back();
    int x = 2 * MARGIN + m.pad + 4;
    baseline = p.boxBottom + m.pad + m.titleDescent;
    renderer->drawUiText(x, baseline, shown, m.titlePixels, false);
    int bar = x + renderer->uiTextWidth(typed.substr(start, cursor - start), false, m.titlePixels);
    renderer->drawRectangle(bar - 1, baseline - m.titleDescent, 2, m.titleAscent + m.titleDescent, true);
}

// Draw the panel over what the pages showed, and send the pages that changed: the left
// page holds the text and the keyboard, and the right page, when spread, half the keys.
// These are partial updates, however many, with no full refresh, as for an open picker.
void TextEntry::redraw(bool text, bool keys)
{
    Panel p = panel();
    drawGround(p);
    drawText(p);
    renderer->framebuffer = leftPage;
    renderer->epd.deferFullRefresh = true;
    renderer->epd.DisplayPicturePartial(true, leftPage, 0, 0, EPD_HEIGHT, EPD_WIDTH);
    if (keys && keyboard.spread()) renderer->epd.DisplayPicturePartial(false, rightPage, 0, 0, EPD_HEIGHT, EPD_WIDTH);
    renderer->epd.deferFullRefresh = false;
}

// The panel rises over the page as it is, keeping a copy of the page to draw it on.
void TextEntry::show()
{
    leftUnder.assign(leftPage, leftPage + FRAME_BYTES);
    rightUnder.assign(rightPage, rightPage + FRAME_BYTES);
    redraw(true, true);
}

// A change is owed to the menus' drawing (MenuHandler::drawEntry), which draws it once no
// press waits, so presses made during an update are all shown by the next.
void TextEntry::owe(bool keys)
{
    owedKeys |= keys;
    Device::getInstance().menuHandler->drawEntry();
}

void TextEntry::updateText()
{
    owe(false);
}

void TextEntry::updateKeys()
{
    owe(true);
}

void TextEntry::drawChange(bool draft)
{
    bool keys = owedKeys;
    owedKeys = false;
    if (!draft) { redraw(true, keys); return; }
    Panel p = panel();
    drawGround(p);
    drawText(p);
    renderer->epd.draftPicture(true, leftPage);
    if (keys && keyboard.spread()) renderer->epd.draftPicture(false, rightPage);
}

TextEntry::Outcome TextEntry::up() { keyboard.up(); updateKeys(); return Outcome::Typing; }
TextEntry::Outcome TextEntry::down() { keyboard.down(); updateKeys(); return Outcome::Typing; }
TextEntry::Outcome TextEntry::left() { keyboard.left(); updateKeys(); return Outcome::Typing; }
TextEntry::Outcome TextEntry::right() { keyboard.right(); updateKeys(); return Outcome::Typing; }

void TextEntry::type(const std::string &text)
{
    typed.insert(cursor, text);
    cursor += text.size();
    updateText();
}

void TextEntry::erase()
{
    if (cursor > 0) typed.erase(--cursor, 1);
    updateText();
}

void TextEntry::moveInsertion(int step)
{
    if (step < 0 && cursor > 0) cursor--;
    if (step > 0 && cursor < typed.size()) cursor++;
    updateText();
}

void TextEntry::press()
{
    SoftKeyboard::Pressed pressed = keyboard.press();
    bool typing = pressed.kind == SoftKeyboard::Kind::Character || pressed.kind == SoftKeyboard::Kind::Space;
    // Done and Cancel finish the entry, deleting it, so nothing of it is touched after.
    if (!SoftKeyboard::deliver(pressed, 0x29)) updateKeys();   // Shift or Layout: the keys change
    else if (typing) updateKeys();   // a letter typed after Shift lowers the keys again
}
