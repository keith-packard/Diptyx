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

// FreeType's point store (its ftpstore.h): the points of the glyph being loaded, hinted, and
// drawn, kept in fixed memory however many the font gives the glyph. Each point has three
// positions (as it is now, as it was scaled, as the font gives it) and a tag, 25 bytes; the
// first BOARD_GLYPH_POINTS are in memory here, with the first BOARD_GLYPH_CONTOURS contours'
// ends, and any beyond are read and written through stash files on the card (stash.h), a
// point's record or a contour's end at a time through the stash's blocks. A glyph that fits
// never reaches the card; a larger one is hinted and drawn exactly as it would be from
// arrays, more slowly. A font may declare any number of points (maxp), so nothing here is
// sized by the font.
//
// The main task's alone, as loading glyphs is. FreeType calls these from C: nothing is
// thrown back into it, and a point that cannot be kept or read back (the card failed) marks
// the store failed, which fails the glyph (ttgload.c, OutlineFont::render).

#include "allocation.h"
#include "board.h"
#include "pointStore.h"
#include "stash.h"
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <freetype/internal/ftpstore.h>

#if FT_STORED_POINTS

namespace {

const uint32_t POINTS = BOARD_GLYPH_POINTS, CONTOURS = BOARD_GLYPH_CONTOURS;

struct Position {
    int32_t x, y;
};
Position positions[3][POINTS];   // by FT_PSTORE_CUR, FT_PSTORE_ORG, FT_PSTORE_ORUS
uint8_t tags[POINTS];
uint16_t contours[CONTOURS];

// The points read last, each good until FT_PSTORE_COPIES - 1 more are read.
FT_Vector copies[FT_PSTORE_COPIES];
unsigned nextCopy = 0;

// How far every current position is moved (ft_pstore_translate): added as one is read, taken
// off as one is written.
FT_Pos moveX = 0, moveY = 0;
// And what each is multiplied by as it is read, once moved (ft_pstore_scale): 1, but while an
// outline is drawn oversampled, when nothing is written.
FT_Pos drawScale = 1;

bool storeFailed = false;

// The points past those in memory: a record each, its three positions and its tag.
const uint32_t RECORD = 3 * sizeof(Position) + 1;
Stash::File morePoints, moreContours;

// The stash file, opened when a glyph first reaches past memory and kept open.
bool reach(Stash::File &file, const char *path)
{
    if (file.isOpen() && !file.failed()) return true;
    if (storeFailed) return false;
    mkdir("/sdcard/book_data", 0777);   // a new card's first
    // By the path the file already keeps (PointStore::prepare), which takes no block: a path
    // made here would be one, in whatever pool this glyph's page is drawn from, and the
    // file's copy of it would hold a page of that pool for good.
    bool opened = Memory::guarded("point store", false, [&] {
        if (file.path().empty()) return file.open(path, true, true);
        return file.open(file.path(), true, true);
    });
    if (!opened) storeFailed = true;
    return opened;
}

void readMore(Stash::File &file, const char *path, uint32_t at, void *out, uint32_t length)
{
    memset(out, 0, length);
    if (!reach(file, path)) return;
    // Past the file's end is what was never written: zeros, as an array's would be.
    bool read = Memory::guarded("point store", false, [&] { return file.read(at, out, length); });
    if (!read && file.failed()) storeFailed = true;
}

void writeMore(Stash::File &file, const char *path, uint32_t at, const void *in, uint32_t length)
{
    if (!reach(file, path)) return;
    if (!Memory::guarded("point store", false, [&] { return file.write(at, in, length); })) storeFailed = true;
}

const char POINTS_PATH[] = "/sdcard/book_data/glyph-points.tmp";
const char CONTOURS_PATH[] = "/sdcard/book_data/glyph-contours.tmp";

uint32_t recordAt(FT_UInt index, FT_UInt which) { return (index - POINTS) * RECORD + which * sizeof(Position); }

Position position(FT_UInt which, FT_UInt index)
{
    if (index < POINTS) return positions[which][index];
    Position p;
    readMore(morePoints, POINTS_PATH, recordAt(index, which), &p, sizeof p);
    return p;
}

// A coordinate as the store keeps it; one too large for it fails the glyph.
int32_t kept(FT_Pos v)
{
    if (v != (FT_Pos)(int32_t)v) storeFailed = true;
    return (int32_t)v;
}

void keep(FT_UInt which, FT_UInt index, Position p)
{
    if (index < POINTS) positions[which][index] = p;
    else writeMore(morePoints, POINTS_PATH, recordAt(index, which), &p, sizeof p);
}

// The word store's file, and its own failure, which outlasts a glyph as its contents do.
const char WORDS_PATH[] = "/sdcard/book_data/glyph-hints.tmp";
Stash::File moreWords;
bool wordsFailed = false;

void readWords(FT_ULong index, int32_t *out, uint32_t count)
{
    memset(out, 0, count * sizeof *out);
    if (wordsFailed) return;
    bool was = storeFailed;
    storeFailed = false;
    readMore(moreWords, WORDS_PATH, index * sizeof *out, out, count * sizeof *out);
    if (storeFailed) wordsFailed = true;
    storeFailed = was;
}

void writeWords(FT_ULong index, const int32_t *in, uint32_t count)
{
    if (wordsFailed) return;
    bool was = storeFailed;
    storeFailed = false;
    writeMore(moreWords, WORDS_PATH, index * sizeof *in, in, count * sizeof *in);
    if (storeFailed) wordsFailed = true;
    storeFailed = was;
}

// The style store's file (ftpstore.h): the faces' entries one face's after another's, from
// stylesNext on for the next face. A face's are had again by the next only when it was the
// last to take any; when no face has any, the file is emptied and they start over.
const char STYLES_PATH[] = "/sdcard/book_data/glyph-styles.tmp";
const uint32_t STYLES_MOST = 1024 * 1024;   // entries: 2 MB of card, far past any open faces
Stash::File moreStyles;
bool stylesFailed = false;
uint32_t stylesNext = 0, stylesTaken = 0;

// A word as the store keeps it; one too large for it (a 64-bit build's) fails the store.
int32_t keptWord(FT_Long v)
{
    if (v != (FT_Long)(int32_t)v) wordsFailed = true;
    return (int32_t)v;
}

}   // namespace

extern "C" {

const FT_Vector *ft_pstore_point(FT_UInt which, FT_UInt index)
{
    Position p = position(which, index);
    FT_Vector &copy = copies[nextCopy];
    nextCopy = (nextCopy + 1) % FT_PSTORE_COPIES;
    copy.x = p.x;
    copy.y = p.y;
    if (which == FT_PSTORE_CUR) {
        copy.x = (copy.x + moveX) * drawScale;
        copy.y = (copy.y + moveY) * drawScale;
    }
    return &copy;
}

void ft_pstore_set(FT_UInt which, FT_UInt index, FT_Pos x, FT_Pos y)
{
    if (which == FT_PSTORE_CUR) {
        x -= moveX;
        y -= moveY;
    }
    keep(which, index, {kept(x), kept(y)});
}

void ft_pstore_set_x(FT_UInt which, FT_UInt index, FT_Pos x)
{
    if (which == FT_PSTORE_CUR) x -= moveX;
    if (index < POINTS) {
        positions[which][index].x = kept(x);
        return;
    }
    int32_t value = kept(x);
    writeMore(morePoints, POINTS_PATH, recordAt(index, which), &value, sizeof value);
}

void ft_pstore_set_y(FT_UInt which, FT_UInt index, FT_Pos y)
{
    if (which == FT_PSTORE_CUR) y -= moveY;
    if (index < POINTS) {
        positions[which][index].y = kept(y);
        return;
    }
    int32_t value = kept(y);
    writeMore(morePoints, POINTS_PATH, recordAt(index, which) + sizeof value, &value, sizeof value);
}

FT_Byte ft_pstore_tag(FT_UInt index)
{
    if (index < POINTS) return tags[index];
    FT_Byte tag;
    readMore(morePoints, POINTS_PATH, recordAt(index, 3), &tag, 1);
    return tag;
}

void ft_pstore_set_tag(FT_UInt index, FT_Byte tag)
{
    if (index < POINTS) tags[index] = tag;
    else writeMore(morePoints, POINTS_PATH, recordAt(index, 3), &tag, 1);
}

FT_UShort ft_pstore_contour(FT_UInt index)
{
    if (index < CONTOURS) return contours[index];
    uint16_t end;
    readMore(moreContours, CONTOURS_PATH, (index - CONTOURS) * sizeof end, &end, sizeof end);
    return end;
}

void ft_pstore_set_contour(FT_UInt index, FT_UShort end)
{
    if (index < CONTOURS) contours[index] = end;
    else writeMore(moreContours, CONTOURS_PATH, (index - CONTOURS) * sizeof end, &end, sizeof end);
}

void ft_pstore_translate(FT_Pos x, FT_Pos y)
{
    moveX += x;
    moveY += y;
}

void ft_pstore_scale(FT_Int scale)
{
    drawScale = scale;
}

void ft_pstore_reset(void)
{
    // The last glyph's points on the card are done with: its blocks are given up unwritten,
    // so a glyph whose points past memory stayed in the stash's blocks never wrote the card.
    morePoints.discard();
    moreContours.discard();
    moveX = moveY = 0;
    drawScale = 1;
    storeFailed = false;
}

FT_Bool ft_pstore_failed(void)
{
    return storeFailed;
}

// The points' memory, lent to a glyph that has none (an embedded bitmap, ftpstore.h).
FT_Byte *ft_pstore_scratch(FT_ULong *size)
{
    *size = sizeof positions;
    return (FT_Byte *)positions;
}

// The word store (ftpstore.h): the hinting state a font sizes beyond the memory set aside
// for it, a word at an index, in a stash file of its own. Unlike a glyph's points it lasts
// from one glyph to the next, until the interpreter discards it with the size's state.
FT_Long ft_wstore_get(FT_ULong index)
{
    int32_t word;
    readWords(index, &word, 1);
    return word;
}

void ft_wstore_set(FT_ULong index, FT_Long value)
{
    int32_t word = keptWord(value);
    writeWords(index, &word, 1);
}

void ft_wstore_read(FT_ULong index, FT_Long *words, FT_ULong count)
{
    for (FT_ULong i = 0; i < count; i++) words[i] = ft_wstore_get(index + i);
}

void ft_wstore_write(FT_ULong index, const FT_Long *words, FT_ULong count)
{
    for (FT_ULong i = 0; i < count; i++) ft_wstore_set(index + i, words[i]);
}

void ft_wstore_discard(void)
{
    moreWords.discard();
    wordsFailed = false;
}

FT_Bool ft_wstore_failed(void)
{
    return wordsFailed;
}

FT_ULong ft_sstore_take(FT_ULong count)
{
    if (stylesFailed || count > STYLES_MOST - stylesNext) return ~(FT_ULong)0;
    FT_ULong at = stylesNext;
    stylesNext += count;
    stylesTaken++;
    return at;
}

void ft_sstore_give(FT_ULong at, FT_ULong count)
{
    if (at + count == stylesNext) stylesNext = at;
    if (stylesTaken && --stylesTaken == 0) {
        stylesNext = 0;
        moreStyles.discard();
        stylesFailed = false;
    }
}

FT_UShort ft_sstore_get(FT_ULong index)
{
    uint16_t style = 0;
    if (stylesFailed) return style;
    bool was = storeFailed;
    storeFailed = false;
    readMore(moreStyles, STYLES_PATH, index * sizeof style, &style, sizeof style);
    if (storeFailed) stylesFailed = true;
    storeFailed = was;
    return style;
}

void ft_sstore_set(FT_ULong index, FT_UShort value)
{
    if (stylesFailed) return;
    uint16_t style = value;
    bool was = storeFailed;
    storeFailed = false;
    writeMore(moreStyles, STYLES_PATH, index * sizeof style, &style, sizeof style);
    if (storeFailed) stylesFailed = true;
    storeFailed = was;
}

FT_Bool ft_sstore_failed(void)
{
    return stylesFailed;
}

}   // extern "C"

void PointStore::prepare()
{
    // An open for reading alone keeps the path and makes no file; closed again (or never
    // opened, the file not being there), the path stays, and an open of the same path
    // later has the room for it.
    morePoints.open(POINTS_PATH);
    morePoints.close();
    moreContours.open(CONTOURS_PATH);
    moreContours.close();
    moreWords.open(WORDS_PATH);
    moreWords.close();
    moreStyles.open(STYLES_PATH);
    moreStyles.close();
}

#else   // !FT_STORED_POINTS

void PointStore::prepare() {}

#endif   // FT_STORED_POINTS
