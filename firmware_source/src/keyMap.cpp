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
// What a keyboard's keys mean, apart from the radio that brings them (bluetooth.cpp), so the
// simulator's keyboard means the same: the characters they type, and the buttons they stand
// for.
#include "bluetooth.h"

int Bluetooth::character(const KeyEvent &e)
{
    if (e.page != 7 || (e.modifiers & (CTRL | ALT | GUI))) return 0;
    bool shift = e.modifiers & SHIFT;
    uint16_t u = e.usage;
    if (u >= 0x04 && u <= 0x1D) return (shift ? 'A' : 'a') + u - 0x04;
    static const char digits[] = "1234567890", shifted[] = "!@#$%^&*()";
    if (u >= 0x1E && u <= 0x27) return (shift ? shifted : digits)[u - 0x1E];
    static const struct { uint16_t usage; char plain, shifted; } keys[] = {
        {0x2C, ' ', ' '}, {0x2D, '-', '_'}, {0x2E, '=', '+'}, {0x2F, '[', '{'}, {0x30, ']', '}'}, {0x31, '\\', '|'},
        {0x33, ';', ':'}, {0x34, '\'', '"'}, {0x35, '`', '~'}, {0x36, ',', '<'}, {0x37, '.', '>'}, {0x38, '/', '?'},
        {0x54, '/', '/'}, {0x55, '*', '*'}, {0x56, '-', '-'}, {0x57, '+', '+'},
    };
    for (const auto &k : keys)
        if (k.usage == u) return shift ? k.shifted : k.plain;
    if (u >= 0x59 && u <= 0x61) return '1' + u - 0x59;  // the keypad's digits
    if (u == 0x62) return '0';
    return 0;
}

// The button a usage stands for: arrows, Enter, and the keys and remote buttons that turn
// pages (Page Up and Down, Space and Backspace, volume, and next and previous track).
bool Bluetooth::keyFor(const KeyEvent &event, Key &key)
{
    uint32_t usage = (uint32_t)event.page << 16 | event.usage;
    // A media remote (track keys and volume both, as its report map says) turns pages with
    // its track keys and moves through menus with volume, Play/Pause as Center; a remote with
    // volume alone (a camera shutter, a page-turner clicker) turns pages with volume, below.
    static const struct { uint32_t usage; Key key; } media[] = {
        {0x0C00B6, Key::PageLeft}, {0x0C00B5, Key::PageRight}, {0x0C00E9, Key::Up}, {0x0C00EA, Key::Down}, {0x0C00CD, Key::Middle},
    };
    if (mediaRemote())
        for (const auto &k : media)
            if (k.usage == usage) { key = k.key; return true; }
    // Escape is Back, and so is ` (0x35), which compact keyboards put on Escape's key, some
    // sending Escape only with Fn and Shift; text boxes and notes, which are given keys
    // first, still type it. The consumer page's AC Home and AC Back (0x223, 0x224) are Back
    // too: one such keyboard sends AC Home for Fn and Escape.
    static const struct { uint32_t usage; Key key; } keys[] = {
        {0x07004F, Key::Right}, {0x070050, Key::Left}, {0x070051, Key::Down}, {0x070052, Key::Up},
        {0x070028, Key::Middle}, {0x070058, Key::Middle}, {0x070029, Key::Back}, {0x070035, Key::Back}, {0x0C0223, Key::Back}, {0x0C0224, Key::Back},
        {0x07004B, Key::PageUp}, {0x07004E, Key::PageDown}, {0x07002A, Key::PageLeft}, {0x07002C, Key::PageRight},
        {0x0C00E9, Key::PageLeft}, {0x0C00EA, Key::PageRight}, {0x0C00B6, Key::PageLeft}, {0x0C00B5, Key::PageRight},
        // A touch-screen remote's gestures, as a finger on a phone turns pages: a swipe to
        // the left brings the next page, to the right the last, a swipe down moves up (the
        // list follows the finger), and a tap is Center.
        {(uint32_t)GESTURE_PAGE << 16 | SWIPE_LEFT, Key::PageRight}, {(uint32_t)GESTURE_PAGE << 16 | SWIPE_RIGHT, Key::PageLeft},
        {(uint32_t)GESTURE_PAGE << 16 | SWIPE_UP, Key::Down}, {(uint32_t)GESTURE_PAGE << 16 | SWIPE_DOWN, Key::Up},
        {(uint32_t)GESTURE_PAGE << 16 | TAP, Key::Middle},
    };
    for (const auto &k : keys)
        if (k.usage == usage) { key = k.key; return true; }
    return false;
}
