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

// The pictures, drawn at build time by art/logos.5c (make_art.py) in four grays: the logo's,
// from art/logo.5c, and the vignettes, from art/vignettes.5c. Each is embedded as a width and
// a height, two bytes each, least significant first, then runs of pixels, rows from the top,
// a byte a run, its ink in the top two bits (0 white, left as the page has it, to 3 black)
// and its length less one in the rest. Renderer::drawPicture draws one; on a board of one
// plane, the display list draws it again for each of its grays.
namespace Art {

enum Picture : uint8_t {
    LOGO_NAME,     // the dormouse asleep on its name: starting, and the firmware's version
    LOGO_LINE_SMALL, // the name, the dormouse after it, 212 pixels wide: the main menu's title
    LOGO_LINE,     // the same, 318 pixels wide, for larger menu text
    // Each spread's pages, the Diptyx's 480 by 648 pixels, and the page of a board of one
    // page (the X3's 528 pixels across), the band's page above the band.
    TRANSFER_LEFT, TRANSFER_RIGHT, TRANSFER_X3,  // the badger carrying books into its sett, the squirrel's tree
    OPENING_LEFT, OPENING_RIGHT, OPENING_X3,     // the hedgehog reading, the wren by the candle
    INDEXING_LEFT, INDEXING_RIGHT, INDEXING_X3,  // the mole typesetting, the squirrel reading the proof
    STANDBY_LEFT, STANDBY_RIGHT, STANDBY_X3,     // the dormouse asleep on its book above the name, the moon and stars
    OFF_LEFT, OFF_RIGHT, OFF_X3,                 // powered off: night, fir trees, the dormouse asleep under the moon
    ERROR_LEFT, ERROR_RIGHT, ERROR_X3,           // the hedgehog, sheets blown off the line
    // The insets, 160 by 216, on the Diptyx's empty right pages: the squirrel reading, the
    // rabbit librarian, the badger at its press, the wren with a letter, the hedgehog reading
    // at its stump, the mole at its type case
    MENU_INSET, LIBRARY_INSET, SETTINGS_INSET, NOTICE_INSET, HEDGEHOG_INSET, MOLE_INSET,
    // The menus' titles' creatures, this board's (title): each creature, facing the word
    // before it, then mirrored, facing the word after it, each small, at the default menu
    // text, then large; their bottom rows are their feet, on the title's baseline.
    TITLES,
    PICTURES = TITLES + 6 * 2 * 2
};

// The creatures standing beside the menus' titles, in TITLES' order.
enum Creature : uint8_t { SQUIRREL, HEDGEHOG, BADGER, MOLE, RABBIT, WREN };
inline Picture title(Creature creature, bool mirrored, bool large)
{
    return Picture(TITLES + (creature * 2 + mirrored) * 2 + large);
}

// Its embedded data: the header, then the runs, to end.
const uint8_t *data(Picture picture, const uint8_t **end);
int width(Picture picture);
int height(Picture picture);

}
