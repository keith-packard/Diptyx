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

// The board the firmware is built for, chosen when it is built: the Diptyx unless
// DIPTYX_BOARD_X3 is defined, for the Xteink X3.
//
// A page is held as the panels take it, turned: EPD_WIDTH is a page's height, which is the
// length of a frame's rows, and EPD_HEIGHT is its width, the number of rows. So a page is
// EPD_HEIGHT pixels across and EPD_WIDTH down, as it is read.

#if defined(DIPTYX_BOARD_X3)

// The X3's own hardware (its buttons' ladders, fuel gauge, and power), which the simulator's X3
// stands in for with the simulated board's.
#if !defined(DIPTYX_SIMULATOR)
#define DIPTYX_X3_HARDWARE 1
#endif

// One page of 528 by 792 on a 3.7 inch panel (UC8279d), 259 pixels to the inch. It is held
// closer than the Diptyx, so sizes are reckoned at a lower, nominal resolution, as phones'
// are: text is smaller to the hand than its size in points says, and reads as large. At 180,
// the menus' text fits the narrower page at its default size, as it does on the Diptyx.
#ifndef BOARD_DPI
#define BOARD_DPI    180.0
#endif
#define BOARD_NAME   "Xteink X3"
#define BOARD_PAGES  1
// The menus' title sizes, pixels an em, that the creatures beside titles are drawn for: the
// default menu text's, and a larger (art/vignettes.5c's title_sizes).
#define BOARD_TITLE_EM_SMALL 30
#define BOARD_TITLE_EM_LARGE 45
// An ESP32-C3: about 250 KB of RAM in all, and no PSRAM, so caches of content keep little or
// nothing. (The simulator's reference board, DIPTYX_X3_REFERENCE, is the X3's page, fonts, and
// shaping laid out with PSRAM's ways and memory, nothing bounded: what the X3 is to show,
// computed without its bounds, for comparing with it. Its memory settings are below.)
#if defined(DIPTYX_X3_REFERENCE)
#define BOARD_PSRAM  1
#else
#define BOARD_PSRAM  0
#endif
// Fonts from the card and from books are for later (decided 2026-12-19): the built-in Vera
// faces alone, read in place from flash.
// (A simulator built with DIPTYX_X3_BOOK_FONTS too has them, to see how books set in their
// own fonts fare within this board's memory.)
#if defined(DIPTYX_X3_BOOK_FONTS)
#define BOARD_CARD_FONTS 1
#else
#define BOARD_CARD_FONTS 0
#endif
// And so are fonts in formats other than TrueType (CFF, Type 1): their drivers and the
// PostScript hinter are left out of FreeType (diptyx_ftmodule.h). A simulator built with
// DIPTYX_X3_FORMATS has them, so that drawing such fonts within this board's memory can be
// checked before the board is given them.
#if defined(DIPTYX_X3_FORMATS)
#define BOARD_FONT_FORMATS 1
#else
#define BOARD_FONT_FORMATS 0
#endif
// No shaping (decided 2026-12-27): HarfBuzz reads a face's GSUB and GPOS only whole, in
// memory, and they are as large as the font makes them (EB Garamond's GPOS is 86 KB). Text in
// the scripts that need it is set a character at a time, as Latin is, until HarfBuzz reads
// its tables through a fixed cache.
#define BOARD_SHAPING 0
// The caches of content share this (cachePool.h), each up to its own cap, the glyphs keeping
// a page's.
#define BOARD_CACHE_POOL (10 * 1024)
// A glyph's points and contours kept in memory as it is loaded, hinted, and drawn
// (pointStore.cpp): 25 bytes a point, 3.6 KB, in memory of its own; a glyph's points and
// contours beyond them are kept on the card. Every glyph of the built-in faces fits: the
// Vera faces' have 91 points at most, Didymus's 136, and each four phantom points more.
#define BOARD_GLYPH_POINTS 144
#define BOARD_GLYPH_CONTOURS 32
// The rendered glyphs of every font, in memory of their own, the oldest overwritten by the
// newest (glyphRing.h): a page of Latin text's are about 4 KB. (With the point store and
// FreeType's hint slot, 16 KB the heap no longer has for pages: sized so that 15 pages are
// left, which the pools' caps come to, allocation.cpp's POOL_CAPS.)
#define BOARD_GLYPH_RING (5 * 1024)
// The heap the main task's pages leave for the other tasks and the C library (Memory's
// pages, allocation.h). (The simulator may set it past the heap, for no pages, to see every
// block in its heap's dumps.)
#ifndef BOARD_PAGE_RESERVE
#define BOARD_PAGE_RESERVE (48 * 1024)
#endif
// The stacks of the console's task and the main task, from the heap as app_main makes them
// (the simulator takes them from its emulated heap likewise). Layout recurses with the book's
// elements: the Diptyx's main task has 54 KB; here, as much as the C3 can spare, its use
// logged as the book opens (24 KB overflowed laying out a page of text).
#define BOARD_CONSOLE_STACK 4096
#define BOARD_MAIN_STACK (30 * 1024)
// Each pool's most pages, the caches' and FreeType's among them, are the budget table in
// allocation.cpp (POOL_CAPS).
// The frame is one plane, any ink, and what drew its grays is kept in a display list,
// drawn again for each plane the panel takes (displayList.h): two planes were 104 KB of the
// heap. (The simulator may set it 0, to compare.)
// No notes: they are written with a Bluetooth keyboard, and the X3 has no Bluetooth (decided
// 2026-12-20; a BLE stack would take a third of the memory free with a book open).
#define BOARD_NOTES 0
// The menus are set in the book's family, so the two share their faces; there is no Menu
// font setting (decided 2026-12-20).
#define BOARD_MENU_FONT 0
// No radios for now (Wi-Fi, Bluetooth, and what uses them: the web page, Calibre, catalogs),
// no USB drive mode (the C3 has no USB OTG), and no assets partition (the built-in manual).
#define BOARD_RADIOS 0
#define BOARD_USB_DRIVE 0
#define BOARD_ASSETS 0
#ifndef BOARD_ONE_PLANE
#define BOARD_ONE_PLANE 1
#endif
#define EPD_WIDTH    792
#define EPD_HEIGHT   528
// The reference board's memory: the Diptyx's caches, no pages, both planes kept.
#if defined(DIPTYX_X3_REFERENCE)
#undef BOARD_CACHE_POOL
#define BOARD_CACHE_POOL ((1024 + 256 + 3 * 1024 + 1024) * 1024)
#undef BOARD_PAGE_RESERVE
#define BOARD_PAGE_RESERVE 0
#undef BOARD_ONE_PLANE
#define BOARD_ONE_PLANE 0
#endif

#else

// Two pages of 480 by 648, each 5.83 inches across its diagonal (UC8179).
#define BOARD_NAME   "Diptyx"
#define BOARD_PAGES  2
#define BOARD_TITLE_EM_SMALL 22   // the menus' title sizes the title creatures are drawn for
#define BOARD_TITLE_EM_LARGE 32
// An ESP32-S3 with 8 MB of PSRAM.
#define BOARD_PSRAM  1
// Fonts from the card's fonts folder, and books' own.
#define BOARD_CARD_FONTS 1
// In every format FreeType is built for here: TrueType, CFF, and Type 1.
#define BOARD_FONT_FORMATS 1
// The scripts that need it shaped by HarfBuzz (textSetter.cpp).
#define BOARD_SHAPING 1
// The caches of content share this (cachePool.h): their caps together (chapters 1 MB, items
// 256 KB, dithered pictures 3 MB, glyphs 1 MB), so none takes from another.
#define BOARD_CACHE_POOL ((1024 + 256 + 3 * 1024 + 1024) * 1024)
// PSRAM's heap stays whole enough without pages (Memory's pages, allocation.h): none are taken.
#define BOARD_PAGE_RESERVE 0
#define BOARD_ONE_PLANE 0
// Notes, written with a Bluetooth keyboard (noteEditor.h).
#define BOARD_NOTES 1
// The menus' family chosen apart from the book's (Device settings' Menu font).
#define BOARD_MENU_FONT 1
// Wi-Fi and Bluetooth, USB drive mode, and the assets partition with the built-in manual.
#define BOARD_RADIOS 1
#define BOARD_USB_DRIVE 1
#define BOARD_ASSETS 1
#define EPD_WIDTH    648
#define EPD_HEIGHT   480
#define BOARD_DPI    138.3

#endif

// Where content goes (pages, glyphs, books' text): PSRAM on a board with it, which leaves
// internal RAM for the radios; else the one heap. A use of it includes esp_heap_caps.h.
#if BOARD_PSRAM
#define MALLOC_CAP_CONTENT MALLOC_CAP_SPIRAM
#else
#define MALLOC_CAP_CONTENT MALLOC_CAP_8BIT
#endif

// A page's pixels: one plane of a frame (frame.h).
#define PAGE_PIXELS  (EPD_WIDTH * EPD_HEIGHT)

#ifdef __cplusplus
// A spread is the pages shown at once, BOARD_PAGES of them, beginning on a multiple of it: on
// the Diptyx an even page, a left and a right; on a board of one page, every page.
constexpr int spreadOf(int page)
{
    return page & ~(BOARD_PAGES - 1);
}

// The interface's lengths are drawn for the Diptyx's 138.3 dpi: this gives a length of its
// pixels as this board's, the same size to the eye. On the Diptyx it is the length itself.
constexpr int boardPixels(int diptyxPixels)
{
    return (int)(diptyxPixels * (BOARD_DPI / 138.3) + 0.5);
}
#endif
