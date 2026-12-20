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
#include "choiceBar.h"
#include <string.h>
#include "UIElements.h"
#include "device.h"
#include "menuHandler.h"

static const int MARGIN = boardPixels(16); // pixels around the message and the buttons, as for the keyboard

#include "translation.h"

ChoiceBar::ChoiceBar(Renderer *renderer, unsigned char *leftPage, std::string message, std::vector<std::string> choices,
                     int selected)
    : renderer(renderer), leftPage(leftPage), message(std::move(message)), choices(std::move(choices)), selected(selected)
{
    // Text its caller marked only (N_) is translated here; translated text is left as it is.
    this->message = Translation::text(this->message);
    for (std::string &choice : this->choices) choice = Translation::text(choice);
}

// The buttons are as tall as the keyboard's keys, 2.5 em, and share the width, half an em
// apart; the message is above them, under a rule.
void ChoiceBar::draw(bool draft)
{
    MenuMetrics m = menuMetrics(renderer);
    int key = m.pixels * 5 / 2, gap = m.pixels / 2, width = EPD_HEIGHT - 2 * MARGIN;
    std::vector<std::string> lines = renderer->wrapUiText(message, false, m.pixels, width);
    int top = MARGIN + key + gap + lines.size() * m.line + MARGIN / 2;
    memcpy(leftPage, under.data(), under.size());
    if (DisplayList::recording(leftPage)) DisplayList::spoil("the choice bar's page copied back");
    renderer->framebuffer = leftPage;
    renderer->drawRectangle(0, 0, EPD_HEIGHT, top, false);
    renderer->drawRectangle(0, top, EPD_HEIGHT, 2, true);
    int baseline = top - MARGIN / 2 - m.ascent;
    for (const std::string &line : lines) {
        renderer->drawUiText(MARGIN, baseline, line, m.pixels, false);
        baseline -= m.line;
    }
    int count = choices.size(), buttonWidth = (width - (count - 1) * gap) / count;
    for (int i = 0; i < count; i++) {
        int x = MARGIN + i * (buttonWidth + gap);
        renderer->drawRectangle(x, MARGIN, buttonWidth, key, true);
        if (i != selected) renderer->drawRectangle(x + 2, MARGIN + 2, buttonWidth - 4, key - 4, false);
        std::string label = renderer->fitUiText(choices[i], false, m.pixels, buttonWidth - 6);
        int labelWidth = renderer->uiTextWidth(label, false, m.pixels);
        renderer->drawUiText(x + (buttonWidth - labelWidth) / 2, MARGIN + (key - m.ascent) / 2, label, m.pixels, false,
                             i != selected);
    }
    if (draft) { renderer->epd.draftPicture(true, leftPage); return; }
    renderer->epd.deferFullRefresh = true;
    renderer->epd.DisplayPicturePartial(true, leftPage, 0, 0, EPD_HEIGHT, EPD_WIDTH);
    renderer->epd.deferFullRefresh = false;
}

void ChoiceBar::show()
{
    under.assign(leftPage, leftPage + FRAME_BYTES);
    draw();
}

void ChoiceBar::left()
{
    selected = (selected + choices.size() - 1) % choices.size();
    Device::getInstance().menuHandler->drawEntry();
}

void ChoiceBar::right()
{
    selected = (selected + 1) % choices.size();
    Device::getInstance().menuHandler->drawEntry();
}
