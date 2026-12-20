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

class OutlineFont;
class Renderer;

// What drew the frame of a board of one plane (BOARD_ONE_PLANE), kept to draw it again.
//
// Such a frame holds one bit a pixel, any ink, as it is drawn. The panel's grays need three
// planes, each a threshold of a pixel's level of ink (0 white to 3 black): any ink, dark gray
// or black, and black. A threshold of the darker of two levels is either's threshold, so
// each plane can be drawn alone, glyph over glyph, as the frame of two planes was drawn
// together. The list holds the glyphs and rectangles drawn since the frame was cleared, and
// replay draws them again at a threshold into the frame, once for each plane the panel
// takes, and last at any ink, leaving the frame as it was.
//
// Pictures are not kept: their pixels, dithered to black and white, are left in the frame as
// drawn (raw areas), the same in every plane. When the frame changes in a way the list
// cannot follow (copied over, a face it names closed, the list full), it is spoiled until the
// frame is next cleared, and the frame shows in black and white.
namespace DisplayList {

// Whether drawing into frame is recorded: the board's one frame, while no replay runs.
bool recording(const unsigned char *frame);
// The frame was cleared: nothing drawn.
void clear();
// The frame changed in a way the list cannot follow: why, for the log.
void spoil(const char *why);
bool spoiled();

// A glyph of face, by code point or by glyph id, as Renderer::drawOutlineGlyph drew it.
void glyph(OutlineFont *face, uint32_t key, bool byId, bool gray, int x, int baseline, bool overstrike, bool slanted,
           int scale, bool color);
void rect(int x, int y, int width, int height, bool ink);
// Pixels drawn into the frame that the list does not hold, kept as drawn.
void raw(int x, int y, int width, int height);
// Renderer::moveRowsDown.
void moveRows(int from, int to, int rows);
// Renderer::drawDogEar, a bookmarked page's dog-ear.
void dogEar();
// Renderer::drawPicture, one of the logo's pictures (art.h).
void picture(int picture, int x, int top);

// Whether anything drawn has grays: without, the panel's gray pass is skipped.
bool hasGrays();
// A face closing: a list that names it is spoiled.
void forgetFace(const OutlineFont *face);
// Whether the list draws with face.
bool names(const OutlineFont *face);
// Whether a replay runs (faces must not close under it).
bool replaying();

// Draws frame again from the list at threshold (1 any ink, 2 dark gray or black, 3 black);
// raw areas are left as they are. A spoiled list leaves the frame as it is.
void replay(Renderer &renderer, unsigned char *frame, int threshold);

// Where the list has got to, to come back to (-1 if spoiled); rewind forgets what was
// recorded after it, so replaying draws the frame as it was there: the page under the
// in-book menu, drawn again under each of the menu's changes rather than kept in a second
// frame. False, and nothing changed, if the mark cannot be come back to.
int mark();
bool rewind(int mark);

// The list's use, for the log.
int used();
int capacity();
}
