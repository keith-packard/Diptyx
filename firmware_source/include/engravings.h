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
#include "art.h"

// The engravings shown across both pages, or on one, embedded from src/images and named for their
// prints (see make_splash.py): each a grayscale PNG in four levels, a page of 480 by 648 pixels
// for Renderer::drawBitmap, or an inset for Renderer::drawInset.
// Or, with picture set, one of the logo's pictures (art.h), which marks the screens where
// using the device begins and ends: starting, standby, and powering off.
struct Engraving {
    const uint8_t *start, *end;
    int picture = -1;
};
// (ESP-IDF names each embedded file NAME_png as well, so the engravings are engraving_NAME.)
#define EMBEDDED_ENGRAVING(name) \
    extern const uint8_t name##_png_start[] asm("_binary_" #name "_png_start"); \
    extern const uint8_t name##_png_end[] asm("_binary_" #name "_png_end"); \
    inline const Engraving engraving_##name = {name##_png_start, name##_png_end};
EMBEDDED_ENGRAVING(casse_left)
EMBEDDED_ENGRAVING(casse_right)
EMBEDDED_ENGRAVING(sculptura_left)
EMBEDDED_ENGRAVING(sculptura_right)
EMBEDDED_ENGRAVING(luyken_paper_left)
EMBEDDED_ENGRAVING(luyken_paper_right)
EMBEDDED_ENGRAVING(readers)
EMBEDDED_ENGRAVING(compositor)
EMBEDDED_ENGRAVING(pressman)
EMBEDDED_ENGRAVING(apprentice)
inline const Engraving logo_name = {nullptr, nullptr, Art::LOGO_NAME};
inline const Engraving logo_book = {nullptr, nullptr, Art::LOGO_BOOK};
inline const Engraving logo_dormouse = {nullptr, nullptr, Art::LOGO_DORMOUSE};
inline const Engraving logo_word = {nullptr, nullptr, Art::LOGO_WORD};
// The insets on otherwise empty right pages, a third of the page each way.
static const int INSET_WIDTH = 160, INSET_HEIGHT = 216;

// Where each engraving is shown.
#define ENGRAVING_LIBRARY_LEFT &logo_name                         // the boot splash, loading the library
#define ENGRAVING_LIBRARY_RIGHT nullptr
#define ENGRAVING_TRANSFER_LEFT &engraving_casse_left             // file transfer and debug storage access
#define ENGRAVING_TRANSFER_RIGHT &engraving_casse_right
#define ENGRAVING_STANDBY_LEFT &logo_dormouse                     // standby, without a picture on the card
#define ENGRAVING_STANDBY_RIGHT &logo_word
#define ENGRAVING_BOOK_LEFT &engraving_sculptura_left             // opening and indexing a book
#define ENGRAVING_BOOK_RIGHT &engraving_sculptura_right
#define ENGRAVING_POWER_OFF_LEFT &logo_book                       // turning off
#define ENGRAVING_POWER_OFF_RIGHT nullptr
#define ENGRAVING_ERROR_LEFT &engraving_luyken_paper_left         // errors: a book that fails, no SD card
#define ENGRAVING_ERROR_RIGHT &engraving_luyken_paper_right
#define ENGRAVING_MENU_INSET &engraving_readers                   // the readers, on a menu's empty right page
#define ENGRAVING_LIBRARY_INSET &engraving_compositor             // the compositor, beside the library and its folders
#define ENGRAVING_SETTINGS_INSET &engraving_pressman              // the pressman, beside the settings
#define ENGRAVING_NOTICE_INSET &engraving_apprentice              // the apprentice, beside a notice on the left page
