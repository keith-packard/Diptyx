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
#include "art.h"
#include "board.h"

// The pictures behind the notices and beside the menus, each one of the pictures of art.h
// for Renderer::drawBitmap (a page, or the logo centered on one) or Renderer::drawInset:
// the logo where using the device begins and ends (starting, standby, powering off), and
// between, the vignettes of its neighbors at their work with books. (The name is the
// engravings', which these replaced.)
struct Engraving {
    Art::Picture picture;
};
#define PICTURE(name, art) inline const Engraving name = {Art::art};
PICTURE(logo_name, LOGO_NAME)
PICTURE(transfer_left, TRANSFER_LEFT)
PICTURE(transfer_right, TRANSFER_RIGHT)
PICTURE(transfer_page, TRANSFER_X3)
PICTURE(reading_left, OPENING_LEFT)
PICTURE(reading_right, OPENING_RIGHT)
PICTURE(reading_page, OPENING_X3)
PICTURE(typesetting_left, INDEXING_LEFT)
PICTURE(typesetting_right, INDEXING_RIGHT)
PICTURE(typesetting_page, INDEXING_X3)
PICTURE(sleep_left, STANDBY_LEFT)
PICTURE(sleep_right, STANDBY_RIGHT)
PICTURE(sleep_page, STANDBY_X3)
PICTURE(night_left, OFF_LEFT)
PICTURE(night_right, OFF_RIGHT)
PICTURE(night_page, OFF_X3)
PICTURE(error_left, ERROR_LEFT)
PICTURE(error_right, ERROR_RIGHT)
PICTURE(error_page, ERROR_X3)
PICTURE(menu_inset, MENU_INSET)
PICTURE(library_inset, LIBRARY_INSET)
PICTURE(settings_inset, SETTINGS_INSET)
PICTURE(notice_inset, NOTICE_INSET)
PICTURE(hedgehog_inset, HEDGEHOG_INSET)
PICTURE(mole_inset, MOLE_INSET)
#undef PICTURE
// The insets on otherwise empty right pages, a third of the page each way.
static const int INSET_WIDTH = 160, INSET_HEIGHT = 216;

// Where each is shown. A spread is two pages; a board of one page shows the page that holds
// the notice's band, drawn for its width (art/logos.5c), with the band below it.
#if BOARD_PAGES > 1
#define SPREAD_LEFT(name) &name##_left
#define SPREAD_RIGHT(name) &name##_right
#else
#define SPREAD_LEFT(name) &name##_page
#define SPREAD_RIGHT(name) nullptr
#endif
#define ENGRAVING_LIBRARY_LEFT &logo_name                        // the boot splash, loading the library
#define ENGRAVING_LIBRARY_RIGHT nullptr
#define ENGRAVING_TRANSFER_LEFT SPREAD_LEFT(transfer)            // file transfer and debug storage access: the badger's sett, the squirrel's tree
#define ENGRAVING_TRANSFER_RIGHT SPREAD_RIGHT(transfer)
#define ENGRAVING_STANDBY_LEFT SPREAD_LEFT(sleep)                // standby, without a picture on the card: asleep on its book, the band below
#define ENGRAVING_STANDBY_RIGHT SPREAD_RIGHT(sleep)              // the moon and stars
#define ENGRAVING_READING_LEFT SPREAD_LEFT(reading)              // loading a book: the hedgehog reading
#define ENGRAVING_READING_RIGHT SPREAD_RIGHT(reading)
#define ENGRAVING_TYPESETTING_LEFT SPREAD_LEFT(typesetting)      // opening a book, laid out as it goes: the mole typesetting
#define ENGRAVING_TYPESETTING_RIGHT SPREAD_RIGHT(typesetting)
#define ENGRAVING_POWER_OFF_LEFT SPREAD_LEFT(night)              // turning off: night, the dormouse asleep under the moon
#define ENGRAVING_POWER_OFF_RIGHT SPREAD_RIGHT(night)
#define ENGRAVING_ERROR_LEFT SPREAD_LEFT(error)                  // errors: the hedgehog, and sheets blown off the line
#define ENGRAVING_ERROR_RIGHT SPREAD_RIGHT(error)
#define ENGRAVING_MENU_INSET &menu_inset                         // on a menu's empty right page
#define ENGRAVING_LIBRARY_INSET &library_inset                   // beside the library and its folders
#define ENGRAVING_SETTINGS_INSET &settings_inset                 // beside the settings
#define ENGRAVING_NOTICE_INSET &notice_inset                     // beside a notice on the left page
