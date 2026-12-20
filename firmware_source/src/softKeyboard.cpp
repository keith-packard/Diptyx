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

#include "softKeyboard.h"
#include <ctype.h>
#include <algorithm>
#include "UIElements.h"
#include "device.h"

static const int MARGIN = boardPixels(16);  // pixels around the keys

SoftKeyboard::SoftKeyboard(Renderer *renderer, std::string cancel, std::string done)
    : renderer(renderer), cancelLabel(std::move(cancel)), doneLabel(std::move(done))
{
}

// A row of character keys, each width wide, after an indent.
static SoftKeyboard::Row characters(const char *keys, int width = 10, int indent = 0)
{
    SoftKeyboard::Row row{indent, {}, 5};
    for (const char *k = keys; *k; k++) row.keys.push_back({std::string(1, *k), SoftKeyboard::Kind::Character, width, 0});
    return row;
}

// The iPhone's layouts. Its letters have rows of ten, nine, and seven keys, the last
// between Shift and Delete; "123" has digits and common symbols, and "#+=" the rest, with
// the backquote where iOS has currency signs and a bullet, so that every printable ASCII
// character can be typed.
std::vector<SoftKeyboard::Row> SoftKeyboard::rows() const
{
    std::vector<Row> rows;
    Key del{"delete", Kind::Delete, 15, 0};
    if (layout == LETTERS) {
        bool upper = shift != LOWER;
        auto letters = [&](const char *keys, int indent) {
            Row row = characters(keys, 10, indent);
            if (upper) for (Key &key : row.keys) key.label[0] = toupper((unsigned char)key.label[0]);
            return row;
        };
        rows.push_back(letters("qwertyuiop", 0));
        rows.push_back(letters("asdfghjkl", 5));
        Row third = letters("zxcvbnm", 0);
        third.keys.insert(third.keys.begin(), {shift == LOCKED ? "CAPS" : upper ? "SHIFT" : "shift", Kind::Shift, 15, 0});
        third.keys.push_back(del);
        third.split = 4;
        rows.push_back(third);
    }
    else {
        rows.push_back(characters(layout == NUMBERS ? "1234567890" : "[]{}#%^*+="));
        rows.push_back(layout == NUMBERS ? characters("-/:;()$&@\"") : characters("_\\|~<>`", 10, 15));
        if (layout == SYMBOLS) rows.back().split = 3;
        Row third = characters(".,?!'", 14);
        third.keys.insert(third.keys.begin(), {layout == NUMBERS ? "#+=" : "123", Kind::Layout, 15, layout == NUMBERS ? SYMBOLS : NUMBERS});
        third.keys.push_back(del);
        third.split = 3;
        rows.push_back(third);
    }
    rows.push_back({0, {{layout == LETTERS ? "123" : "ABC", Kind::Layout, 15, layout == LETTERS ? NUMBERS : LETTERS},
                        {cancelLabel, Kind::Cancel, 15, 0},
                        {"←", Kind::Back, 10, 0},
                        {"space", Kind::Space, 30, 0},
                        {"→", Kind::Forward, 10, 0},
                        {doneLabel, Kind::Done, 20, 0}}, 3});
    return rows;
}

// Keys are square, 2.5 em on a side where an em is the menu text size, half an em apart.
static SoftKeyboard::KeySize keySize(const MenuMetrics &m)
{
    return {m.pixels * 5 / 2, m.pixels / 2};
}

// A row of ten keys, the widest, fits on the left page unless the menu text is large. A board
// of one page has only it.
bool SoftKeyboard::spread() const
{
    MenuMetrics m = menuMetrics(renderer);
    return BOARD_PAGES > 1 && keySize(m).width(100) > EPD_HEIGHT - 2 * MARGIN;
}

int SoftKeyboard::fit(int room)
{
    MenuMetrics m = menuMetrics(renderer);
    size = keySize(m);
    int rowCount = rows().size();
    int needed = rowCount * (size.key + size.gap) - size.gap;
    int available = room - 2 * MARGIN;
    if (needed > available && available > 0) size = {size.key * available / needed, size.gap * available / needed};
    keysTop = MARGIN + rowCount * (size.key + size.gap) - size.gap;
    groundTop = keysTop + MARGIN;
    return groundTop;
}

void SoftKeyboard::selectLast()
{
    std::vector<Row> keyRows = rows();
    row = keyRows.size() - 1;
    column = keyRows[row].keys.size() - 1;
}

bool SoftKeyboard::select(Kind kind)
{
    std::vector<Row> keyRows = rows();
    for (int r = 0; r < (int)keyRows.size(); r++)
        for (int c = 0; c < (int)keyRows[r].keys.size(); c++)
            if (keyRows[r].keys[c].kind == kind) {
                row = r;
                column = c;
                return true;
            }
    return false;
}

// Where each key is drawn: on the left page, centered, or across both pages, each row
// split at the hinge with its halves against it.
std::vector<std::vector<SoftKeyboard::Place>> SoftKeyboard::places(const std::vector<Row> &keyRows) const
{
    int rowCount = keyRows.size();
    bool both = spread();
    std::vector<std::vector<Place>> placed(rowCount);
    for (int r = 0; r < rowCount; r++) {
        const Row &row = keyRows[r];
        int y = keysTop - (r + 1) * size.key - r * size.gap;
        if (!both) {
            int x = (EPD_HEIGHT - size.width(100)) / 2 + row.indent * (size.key + size.gap) / 10;
            for (const Key &key : row.keys) {
                placed[r].push_back({false, x, y, size.width(key.width), size.key});
                x += size.width(key.width) + size.gap;
            }
            continue;
        }
        // The left half ends at the left page's inner margin, and the right half begins at
        // the right page's.
        int leftWidth = -size.gap;
        for (int k = 0; k < row.split; k++) leftWidth += size.width(row.keys[k].width) + size.gap;
        int x = EPD_HEIGHT - MARGIN - leftWidth;
        for (int k = 0; k < (int)row.keys.size(); k++) {
            if (k == row.split) x = MARGIN;
            int width = size.width(row.keys[k].width);
            placed[r].push_back({k >= row.split, x, y, width, size.key});
            x += width + size.gap;
        }
    }
    return placed;
}

// The ground, white under a rule, and the keys, each a box with its label centered, the
// highlighted one inverted.
void SoftKeyboard::draw(unsigned char *leftPage, unsigned char *rightPage)
{
    for (unsigned char *page : {leftPage, rightPage}) {
        if (page == rightPage && !spread()) break;
        renderer->framebuffer = page;
        renderer->drawRectangle(0, 0, EPD_HEIGHT, groundTop, false);
        renderer->drawRectangle(0, groundTop, EPD_HEIGHT, 2, true);
    }
    MenuMetrics m = menuMetrics(renderer);
    std::vector<Row> keyRows = rows();
    auto placed = places(keyRows);
    for (int r = 0; r < (int)keyRows.size(); r++) {
        for (int c = 0; c < (int)keyRows[r].keys.size(); c++) {
            const Key &key = keyRows[r].keys[c];
            const Place &p = placed[r][c];
            renderer->framebuffer = p.right ? rightPage : leftPage;
            bool selected = r == row && c == column;
            renderer->drawRectangle(p.x, p.y, p.width, p.height, true);
            if (!selected) renderer->drawRectangle(p.x + 2, p.y + 2, p.width - 4, p.height - 4, false);
            bool character = key.kind == Kind::Character;
            int pixels = character ? m.titlePixels : m.pixels;
            int ascent = character ? m.titleAscent : m.ascent;
            std::string label = renderer->fitUiText(key.label, character, pixels, p.width - 6);
            int labelWidth = renderer->uiTextWidth(label, character, pixels);
            renderer->drawUiText(p.x + (p.width - labelWidth) / 2, p.y + (p.height - ascent) / 2, label, pixels,
                                 character, !selected);
        }
    }
    renderer->framebuffer = leftPage;
}

// Move the highlight, wrapping around the row or the rows. Moving to another row selects
// the key nearest the middle of the highlighted one, across both pages. A held button
// repeats, and along a row skips up to three keys a step as the repeat goes on.
void SoftKeyboard::move(int rowStep, int columnStep)
{
    static const int KEYS = 40; // about as many as a layout has
    int steps = std::min(3, Device::getInstance().listSteps(KEYS));
    columnStep *= steps;
    std::vector<Row> keyRows = rows();
    if (rowStep) {
        auto placed = places(keyRows);
        auto middle = [](const Place &p) { return (p.right ? EPD_HEIGHT : 0) + p.x + p.width / 2; };
        int from = middle(placed[row][column]);
        row = (row + rowStep + (int)keyRows.size()) % (int)keyRows.size();
        int best = 0;
        for (int c = 1; c < (int)placed[row].size(); c++)
            if (abs(middle(placed[row][c]) - from) < abs(middle(placed[row][best]) - from)) best = c;
        column = best;
    }
    int count = keyRows[row].keys.size();
    column = (column + columnStep + count) % count;
}

void SoftKeyboard::up() { move(-1, 0); }
void SoftKeyboard::down() { move(1, 0); }
void SoftKeyboard::left() { move(0, -1); }
void SoftKeyboard::right() { move(0, 1); }

SoftKeyboard::Pressed SoftKeyboard::press()
{
    const Key key = rows()[row].keys[column];
    switch (key.kind) {
    case Kind::Character:
        // As on the iPhone, Shift capitalizes one letter unless it is locked.
        if (shift == ONCE) shift = LOWER;
        return {Kind::Character, key.label};
    case Kind::Shift:
        shift = shift == LOWER ? ONCE : shift == ONCE ? LOCKED : LOWER;
        return {Kind::Shift, ""};
    case Kind::Layout:
        layout = (Layout)key.layout;
        column = std::min(column, (int)rows()[row].keys.size() - 1);
        return {Kind::Layout, ""};
    case Kind::Space:
        return {Kind::Space, " "};
    default:
        return {key.kind, ""};
    }
}

bool SoftKeyboard::deliver(const Pressed &pressed, uint16_t cancelUsage, uint8_t cancelModifiers)
{
    Device &device = Device::getInstance();
    if (!device.keyDispatcher) return true;
    auto key = [&](uint16_t usage, uint8_t modifiers) {
        for (bool down : {true, false}) {
            Device::ButtonEvent e = {};
            e.time = esp_timer_get_time();
            e.key = true;
            e.page = 7;
            e.usage = usage;
            e.modifiers = down ? modifiers : 0;
            e.down = down;
            device.keyDispatcher(e);
        }
    };
    switch (pressed.kind) {
    case Kind::Character:
    case Kind::Space:
        for (int c : utf8ToCodePoints(pressed.text)) {
            Device::ButtonEvent e = {};
            e.time = esp_timer_get_time();
            e.text = true;
            e.character = c;
            device.keyDispatcher(e);
        }
        return true;
    case Kind::Delete: key(0x2A, 0); return true;    // Backspace
    case Kind::Back: key(0x50, 0); return true;      // Left
    case Kind::Forward: key(0x4F, 0); return true;   // Right
    case Kind::Done: key(0x28, 0); return true;      // Enter
    case Kind::Cancel: key(cancelUsage, cancelModifiers); return true;
    default: return false;
    }
}
