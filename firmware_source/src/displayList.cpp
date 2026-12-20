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

// The display list of a board of one plane (displayList.h).
#include "displayList.h"
#include "board.h"
#include "frame.h"
#include "outlineFont.h"
#include "renderer.h"
#include "esp_log.h"
#include <algorithm>
#include <string.h>

namespace DisplayList {
namespace {

#if BOARD_ONE_PLANE
const char *TAG = "displayList";

// An operation in eight bytes. A glyph: its kind and flags, its face's slot and scale, its
// code point or id. A rectangle or raw area: its corner and width, its height in the EXTRA
// that follows. A glyph whose code point passes 16 bits has its high bits in an EXTRA first.
enum Kind : uint8_t { GLYPH, RECT, RAW, MOVE, EXTRA, DOG_EAR, PICTURE };
enum : uint8_t { BY_ID = 1, GRAY = 2, OVERSTRIKE = 4, SLANTED = 8, COLOR = 16 };
struct Op {
    uint8_t kind;    // Kind in the low three bits, flags above
    uint8_t aux;     // a glyph's face slot (five bits) and scale less one (three)
    uint16_t key;
    int16_t x, y;
};
// A page of text is about 1,500 glyphs; a list that runs out is spoiled, the frame shown in
// black and white.
const int OPS = 2048;
Op ops[OPS];
int count = 0;
const int FACES = 32;
OutlineFont *faces[FACES];
int faceCount = 0;
// Raw areas, which replay leaves alone.
struct Area {
    int16_t x, y, width, height;
};
const int AREAS = 8;
Area areas[AREAS];
int areaCount = 0;
bool isSpoiled = false, grays = false, inReplay = false;

bool add(const Op &op)
{
    if (isSpoiled) return false;
    if (count >= OPS) {
        spoil("full");
        return false;
    }
    ops[count++] = op;
    return true;
}

int faceSlot(OutlineFont *face)
{
    for (int i = 0; i < faceCount; i++)
        if (faces[i] == face) return i;
    if (faceCount >= FACES) return -1;
    faces[faceCount] = face;
    return faceCount++;
}

// The frame's byte and bit for page pixel x, y (Renderer::drawPixel's layout).
inline unsigned char *column(unsigned char *frame, int x) { return frame + ((EPD_HEIGHT - 1) - x) * (EPD_WIDTH / 8); }

// The frame white, but for the raw areas.
void clearAround(unsigned char *frame)
{
    if (!areaCount) {
        memset(frame, 0, FRAME_BYTES);
        return;
    }
    const int rowBytes = EPD_WIDTH / 8;
    unsigned char keep[EPD_WIDTH / 8];
    for (int x = 0; x < EPD_HEIGHT; x++) {
        bool any = false;
        for (int a = 0; a < areaCount; a++) any |= x >= areas[a].x && x < areas[a].x + areas[a].width;
        unsigned char *col = column(frame, x);
        if (!any) {
            memset(col, 0, rowBytes);
            continue;
        }
        memset(keep, 0, sizeof keep);
        for (int a = 0; a < areaCount; a++) {
            const Area &area = areas[a];
            if (x < area.x || x >= area.x + area.width) continue;
            for (int y = std::max<int>(0, area.y); y < std::min<int>(EPD_WIDTH, area.y + area.height); y++) {
                int f = (EPD_WIDTH - 1) - y;
                keep[f >> 3] |= 1 << (7 - (f & 7));
            }
        }
        for (int b = 0; b < rowBytes; b++) col[b] &= keep[b];
    }
}
#endif

} // namespace

#if BOARD_ONE_PLANE
bool recording(const unsigned char *frame)
{
    return !inReplay && frame && frame == boardFrame();
}

void clear()
{
    count = faceCount = areaCount = 0;
    isSpoiled = grays = false;
}

void spoil(const char *why)
{
    if (isSpoiled) return;
    ESP_LOGW(TAG, "spoiled (%s) after %d operations: the frame shows in black and white", why, count);
    isSpoiled = true;
}

bool spoiled() { return isSpoiled; }

void glyph(OutlineFont *face, uint32_t key, bool byId, bool gray, int x, int baseline, bool overstrike, bool slanted,
           int scale, bool color)
{
    if (isSpoiled) return;
    int slot = faceSlot(face);
    if (slot < 0) {
        spoil("faces");
        return;
    }
    if (key > 0xFFFF && !add({EXTRA, 0, (uint16_t)(key >> 16), 0, 0})) return;
    uint8_t flags = (byId ? BY_ID : 0) | (gray ? GRAY : 0) | (overstrike ? OVERSTRIKE : 0) | (slanted ? SLANTED : 0) |
                    (color ? COLOR : 0);
    int s = std::clamp(scale, 1, 8) - 1;
    add({(uint8_t)(GLYPH | flags << 3), (uint8_t)(slot | s << 5), (uint16_t)key, (int16_t)x, (int16_t)baseline});
    grays |= gray;
}

void rect(int x, int y, int width, int height, bool ink)
{
    if (isSpoiled || width <= 0 || height <= 0) return;
    // A row of pixels drawn one at a time (the battery) as one rectangle.
    if (count >= 2 && height == 1) {
        Op &r = ops[count - 2], &e = ops[count - 1];
        if ((r.kind & 7) == RECT && e.kind == EXTRA && e.key == 1 && r.y == y && r.x + r.key == x &&
            ((r.kind >> 3) & COLOR) == (ink ? COLOR : 0)) {
            r.key += width;
            return;
        }
    }
    if (add({(uint8_t)(RECT | (ink ? COLOR : 0) << 3), 0, (uint16_t)width, (int16_t)x, (int16_t)y}))
        add({EXTRA, 0, (uint16_t)height, 0, 0});
}

void raw(int x, int y, int width, int height)
{
    if (isSpoiled || width <= 0 || height <= 0) return;
    if (areaCount >= AREAS) {
        spoil("areas");
        return;
    }
    areas[areaCount++] = {(int16_t)x, (int16_t)y, (int16_t)width, (int16_t)height};
}

void moveRows(int from, int to, int rows)
{
    if (isSpoiled) return;
    // Raw areas would move twice, as drawn and again in each replay.
    if (areaCount) {
        spoil("rows moved over a picture");
        return;
    }
    add({MOVE, 0, (uint16_t)rows, (int16_t)from, (int16_t)to});
}

void dogEar()
{
    if (add({DOG_EAR, 0, 0, 0, 0})) grays = true;
}

void picture(int picture, int x, int top)
{
    if (add({PICTURE, 0, (uint16_t)picture, (int16_t)x, (int16_t)top})) grays = true;
}

bool hasGrays() { return grays && !isSpoiled; }

void forgetFace(const OutlineFont *face)
{
    for (int i = 0; i < faceCount; i++)
        if (faces[i] == face) {
            spoil("a face closed");
            return;
        }
}

bool names(const OutlineFont *face)
{
    for (int i = 0; i < faceCount && !isSpoiled; i++)
        if (faces[i] == face) return true;
    return false;
}

bool replaying() { return inReplay; }

void replay(Renderer &renderer, unsigned char *frame, int threshold)
{
    if (isSpoiled || !frame) return;
    inReplay = true;
    unsigned char *was = renderer.framebuffer;
    int wasThreshold = renderer.threshold;
    renderer.framebuffer = frame;
    renderer.threshold = threshold;
    clearAround(frame);
    uint32_t high = 0;
    for (int i = 0; i < count; i++) {
        const Op &op = ops[i];
        uint8_t kind = op.kind & 7, flags = op.kind >> 3;
        switch (kind) {
        case EXTRA:
            high = op.key;
            break;
        case GLYPH: {
            OutlineFont *face = faces[op.aux & 31];
            uint32_t key = high << 16 | op.key;
            high = 0;
            const OutlineFont::Glyph &g = flags & BY_ID ? face->glyphById(key, flags & GRAY) : face->glyph((int)key, flags & GRAY);
            renderer.drawOutlineGlyph(op.x, op.y, g, flags & OVERSTRIKE, flags & SLANTED, (op.aux >> 5) + 1, flags & COLOR);
            break;
        }
        case RECT:
            renderer.drawRectangle(op.x, op.y, op.key, ops[i + 1].key, flags & COLOR);
            i++;
            break;
        case MOVE:
            renderer.moveRowsDown(op.x, op.y, op.key);
            break;
        case DOG_EAR:
            renderer.drawDogEar();
            break;
        case PICTURE:
            renderer.paintPicture((Art::Picture)op.key, op.x, op.y);
            break;
        default:
            break;
        }
    }
    renderer.framebuffer = was;
    renderer.threshold = wasThreshold;
    inReplay = false;
}

int mark() { return isSpoiled ? -1 : count; }

bool rewind(int at)
{
    if (isSpoiled || at < 0 || at > count) return false;
    count = at;
    return true;
}

int used() { return count; }
int capacity() { return OPS; }
#else
int mark() { return -1; }
bool rewind(int) { return false; }
bool recording(const unsigned char *) { return false; }
void clear() {}
void spoil(const char *) {}
bool spoiled() { return false; }
void glyph(OutlineFont *, uint32_t, bool, bool, int, int, bool, bool, int, bool) {}
void rect(int, int, int, int, bool) {}
void raw(int, int, int, int) {}
void moveRows(int, int, int) {}
void dogEar() {}
void picture(int, int, int) {}
bool hasGrays() { return false; }
void forgetFace(const OutlineFont *) {}
bool names(const OutlineFont *) { return false; }
bool replaying() { return false; }
void replay(Renderer &, unsigned char *, int) {}
int used() { return 0; }
int capacity() { return 0; }
#endif
}
