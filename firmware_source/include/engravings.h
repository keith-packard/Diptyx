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

// The engravings shown across both pages, or on one, embedded from src/images and named for their
// prints (see make_splash.py). Each page is 480 by 648 pixels, for Renderer::drawBitmap.
extern const uint8_t conspicilla_left_bin[] asm("_binary_conspicilla_left_bin_start");
extern const uint8_t conspicilla_right_bin[] asm("_binary_conspicilla_right_bin_start");
extern const uint8_t casse_left_bin[] asm("_binary_casse_left_bin_start");
extern const uint8_t casse_right_bin[] asm("_binary_casse_right_bin_start");
extern const uint8_t impressio_left_bin[] asm("_binary_impressio_left_bin_start");
extern const uint8_t impressio_right_bin[] asm("_binary_impressio_right_bin_start");
extern const uint8_t sculptura_left_bin[] asm("_binary_sculptura_left_bin_start");
extern const uint8_t sculptura_right_bin[] asm("_binary_sculptura_right_bin_start");
extern const uint8_t luyken_binder_left_bin[] asm("_binary_luyken_binder_left_bin_start");
extern const uint8_t luyken_binder_right_bin[] asm("_binary_luyken_binder_right_bin_start");
extern const uint8_t luyken_paper_left_bin[] asm("_binary_luyken_paper_left_bin_start");
extern const uint8_t luyken_paper_right_bin[] asm("_binary_luyken_paper_right_bin_start");
extern const uint8_t readers_bin[] asm("_binary_readers_bin_start");
extern const uint8_t compositor_bin[] asm("_binary_compositor_bin_start");
extern const uint8_t pressman_bin[] asm("_binary_pressman_bin_start");
extern const uint8_t apprentice_bin[] asm("_binary_apprentice_bin_start");
// The insets on otherwise empty right pages, a third of the page each way.
static const int INSET_WIDTH = 160, INSET_HEIGHT = 216;

// Where each engraving is shown.
#define ENGRAVING_LIBRARY_LEFT impressio_left_bin          // the boot splash, loading the library
#define ENGRAVING_LIBRARY_RIGHT impressio_right_bin
#define ENGRAVING_QUESTION_LEFT conspicilla_left_bin       // the USB question
#define ENGRAVING_QUESTION_RIGHT conspicilla_right_bin
#define ENGRAVING_TRANSFER_LEFT casse_left_bin             // file transfer and debug storage access
#define ENGRAVING_TRANSFER_RIGHT casse_right_bin
#define ENGRAVING_STANDBY_LEFT impressio_left_bin          // standby, without a picture on the card
#define ENGRAVING_STANDBY_RIGHT impressio_right_bin
#define ENGRAVING_BOOK_LEFT sculptura_left_bin             // opening and indexing a book
#define ENGRAVING_BOOK_RIGHT sculptura_right_bin
#define ENGRAVING_POWER_OFF_LEFT luyken_binder_left_bin    // turning off
#define ENGRAVING_POWER_OFF_RIGHT luyken_binder_right_bin
#define ENGRAVING_ERROR_LEFT luyken_paper_left_bin         // errors: a book that fails, no SD card
#define ENGRAVING_ERROR_RIGHT luyken_paper_right_bin
#define ENGRAVING_MENU_INSET readers_bin                   // the readers, on a menu's empty right page
#define ENGRAVING_LIBRARY_INSET compositor_bin             // the compositor, beside the library and its folders
#define ENGRAVING_SETTINGS_INSET pressman_bin              // the pressman, beside the settings
#define ENGRAVING_NOTICE_INSET apprentice_bin              // the apprentice, beside a notice on the left page
