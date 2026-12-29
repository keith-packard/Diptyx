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

#include "glyphRing.h"
#include "board.h"
#include <string.h>

#if !BOARD_PSRAM

namespace {

// A glyph in the ring: this, then its bitmap, the whole a multiple of four bytes.
struct Entry {
    uint32_t serial;
    int32_t key;
    int16_t advance, left, top;
    uint16_t width, rows, pitch;
    uint8_t depth;
    uint8_t place;    // where in the table of places it was put
    uint16_t size;    // of the entry, bitmap and all
    uint16_t bandTop, bandRows;   // the rows its bitmap holds, of a glyph kept a band at a time
};

const uint32_t RING = BOARD_GLYPH_RING;
static_assert(RING % 4 == 0 && RING <= 0x10000, "the ring's offsets are 16 bits, its entries aligned");
alignas(4) uint8_t ring[RING];

// The entries kept lie from tail to head: one run, or once the ring has come round, two,
// from tail to limit (where the last entry before the turn ended) and from the start to head.
uint32_t head = 0, tail = 0, limit = 0;
bool turned = false;
size_t count = 0;

// Where each glyph is, by a hash of its serial and key: an entry's offset in fours, plus
// one; 0 for none. A glyph has two places it may be in, and takes an empty one, or the first.
const unsigned PLACES = 256;
uint16_t places[PLACES];

// The glyphs given out, each good until this many more have been.
OutlineFont::Glyph given[4];
unsigned nextGiven = 0;

Entry *entryAt(uint32_t at) { return reinterpret_cast<Entry *>(ring + at); }

void placesOf(uint32_t serial, int key, unsigned &first, unsigned &second)
{
    uint32_t h = (serial * 2654435761u) ^ ((uint32_t)key * 40503u);
    h ^= h >> 15;
    first = h % PLACES;
    second = (h >> 8) % PLACES;
}

// The oldest entry given up.
void dropOldest()
{
    Entry *e = entryAt(tail);
    if (places[e->place] == tail / 4 + 1) places[e->place] = 0;
    tail += e->size;
    count--;
    if (turned && tail >= limit) {
        tail = 0;
        turned = false;
    }
}

OutlineFont::Glyph *give(Entry *e)
{
    OutlineFont::Glyph &g = given[nextGiven];
    nextGiven = (nextGiven + 1) % (sizeof given / sizeof given[0]);
    g = OutlineFont::Glyph();
    g.advance = e->advance;
    g.left = e->left;
    g.top = e->top;
    g.width = e->width;
    g.rows = e->rows;
    g.pitch = e->pitch;
    g.depth = e->depth;
    g.bandTop = e->bandTop;
    g.bandRows = e->bandRows;
    g.bits = e->size > sizeof(Entry) ? reinterpret_cast<uint8_t *>(e + 1) : nullptr;
    return &g;
}

}   // namespace

OutlineFont::Glyph *GlyphRing::find(uint32_t serial, int key)
{
    unsigned place[2];
    placesOf(serial, key, place[0], place[1]);
    for (unsigned p : place) {
        if (!places[p]) continue;
        Entry *e = entryAt((places[p] - 1) * 4u);
        if (e->serial == serial && e->key == key) return give(e);
    }
    return nullptr;
}

OutlineFont::Glyph *GlyphRing::add(uint32_t serial, int key, const OutlineFont::Glyph &metrics, size_t bytes)
{
    size_t size = (sizeof(Entry) + bytes + 3) & ~(size_t)3;
    if (size > RING) return nullptr;
    if (head + size > RING) {
        // The ring comes round: what lay above the head from the turn before is older than
        // all below it, and is given up; what is kept now ends where the head was.
        while (turned) dropOldest();
        limit = head;
        head = 0;
        turned = tail < limit;
        if (!turned) tail = 0;
    }
    // The oldest overwritten, as far as the new entry reaches.
    while (turned && tail < head + size) dropOldest();
    Entry *e = entryAt(head);
    e->serial = serial;
    e->key = key;
    e->advance = metrics.advance;
    e->left = metrics.left;
    e->top = metrics.top;
    e->width = metrics.width;
    e->rows = metrics.rows;
    e->pitch = metrics.pitch;
    e->depth = metrics.depth;
    e->bandTop = 0;
    e->bandRows = metrics.bandRows;
    e->size = (uint16_t)size;
    memset(e + 1, 0, size - sizeof(Entry));
    unsigned first, second;
    placesOf(serial, key, first, second);
    unsigned place = !places[first] ? first : !places[second] ? second : first;
    e->place = (uint8_t)place;
    places[place] = (uint16_t)(head / 4 + 1);
    head += size;
    count++;
    return give(e);
}

void GlyphRing::dropLast()
{
    // The newest is the one that ends at the head: found from the oldest on, as entries
    // are only as long as they say. Few, and rare (a glyph that could not be drawn).
    if (!count) return;
    uint32_t at = turned ? 0 : tail;
    while (at + entryAt(at)->size < head) at += entryAt(at)->size;
    Entry *e = entryAt(at);
    if (places[e->place] == at / 4 + 1) places[e->place] = 0;
    head = at;
    count--;
}

void GlyphRing::banded(const OutlineFont::Glyph &glyph, unsigned top)
{
    // Its entry is just before its bits.
    Entry *e = reinterpret_cast<Entry *>(glyph.bits) - 1;
    e->bandTop = (uint16_t)top;
}

void GlyphRing::clear()
{
    head = tail = limit = 0;
    turned = false;
    count = 0;
    memset(places, 0, sizeof places);
}

void GlyphRing::held(size_t &glyphs, size_t &bytes)
{
    glyphs = count;
    bytes = turned ? (limit - tail) + head : head - tail;
}

#endif   // !BOARD_PSRAM
