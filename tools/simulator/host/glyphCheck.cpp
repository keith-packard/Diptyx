/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */
// "glyphs FONT PIXELS [gray] [held] [sleepy] [from FIRST] [to LAST]": every glyph of a font (a built-in face,
// "builtin:Vera.ttf", read in place, or a file, FONT#N for a face of a collection, read as
// glyphs need it), by its index, loaded and drawn as the firmware draws it (OutlineFont, at
// PIXELS to the em; with gray, the hinted outline as four levels
// of ink), and a line printed: the font, the size, the mode, the glyphs drawn, a hash of
// every glyph's metrics and bitmap, those FreeType could not load, and those that ran short
// of memory twice (once more after everything that gives way was let go). The same line from
// a simulator with no bounds on its memory (the Diptyx's, or the X3's reference board) and
// from the X3's under its heap model says the X3 draws every glyph of the font as FreeType
// unbounded does. $DUODECIMO_GLYPH_TRACE: a line for each glyph too, to find which differs.
// The glyphs are loaded within a no-allocation scope ("glyphs"), so the blocks each takes
// are counted by site ($DUODECIMO_NO_ALLOCATION_DUMP).
#include "allocation.h"
#include "device.h"
#include "renderer.h"
#include "outlineFont.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <sstream>
#include <string>

namespace {

struct Hash {
    uint64_t value = 1469598103934665603ull;   // FNV-1a
    void add(const void *bytes, size_t count)
    {
        const unsigned char *b = static_cast<const unsigned char *>(bytes);
        for (size_t i = 0; i < count; i++) value = (value ^ b[i]) * 1099511628211ull;
    }
    void add(long n) { int64_t wide = n; add(&wide, sizeof wide); }
};

// A glyph's metrics and each pixel's level of ink, whatever its rows' padding holds.
void addGlyph(Hash &hash, const OutlineFont::Glyph &glyph)
{
    hash.add(glyph.advance);
    hash.add(glyph.left);
    hash.add(glyph.top);
    hash.add(glyph.width);
    hash.add(glyph.rows);
    hash.add(glyph.depth);
    hash.add(glyph.failed);
    if (!glyph.bits) return;
    for (int row = 0; row < glyph.rows; row++)
        for (int column = 0; column < glyph.width; column++) {
            unsigned char level = (unsigned char)glyph.level(row, column);
            hash.add(&level, 1);
        }
}

}

void glyphCheck(const std::string &arguments)
{
    std::istringstream in(arguments);
    std::string path, word;
    int pixels = 0;
    long from = 0, to = -1;
    bool gray = false, hold = false, sleepy = false;
    in >> path >> pixels;
    while (in >> word) {
        if (word == "gray") gray = true;
        else if (word == "held") hold = true;
        else if (word == "sleepy") sleepy = true;
        else if (word == "from") in >> from;
        else if (word == "to") in >> to;
    }
    static const bool trace = getenv("DUODECIMO_GLYPH_TRACE") != nullptr;
    std::unique_ptr<OutlineFont> font(new OutlineFont());
    bool opened = false, shortage = false;
    try {
        opened = pixels > 0 && Device::getInstance().renderer->fontHandler.openFontPath(*font, path) && font->setPixelSize(pixels);
    } catch (const std::bad_alloc &) {
        shortage = true;   // a face that cannot open for want of memory
    }
    if (!opened) {
        printf("glyphs: %s %d: not opened%s\n", path.c_str(), pixels, shortage ? ", short of memory" : "");
        fflush(stdout);
        return;
    }
    // "held": the font left open as the command ends, so "pools dump" after it shows what an
    // open face holds.
    struct Held {
        std::unique_ptr<OutlineFont> &font;
        bool keep;
        ~Held() { if (keep) (void)font.release(); }
    } held{font, hold};
    long count = font->faceGlyphs();
    if (to < 0 || to >= count) to = count - 1;
    Hash all;
    long drawn = 0, failed = 0, shortages = 0;
    for (long index = from; index <= to; index++) {
        Hash one;
        const char *state = "ok";
        // "sleepy": every font's face closed before every third glyph (as a board without
        // PSRAM closes them when one cannot be opened), so this font's is opened again for
        // it: the glyphs must be what they are from a face never closed.
        if (sleepy && index % 3 == 0) OutlineFont::sleepOthers(nullptr);
        try {
            Memory::NoAllocation scope("glyphs");
            try {
                addGlyph(one, font->glyphById((uint32_t)index, gray));
            } catch (const std::bad_alloc &) {
                // As the reader's recovery does: what gives way let go, and once more.
                for (int passes = 0; passes < 64 && Memory::release(); passes++) {}
                addGlyph(one, font->glyphById((uint32_t)index, gray));
            }
            const OutlineFont::Glyph &glyph = font->glyphById((uint32_t)index, gray);
            if (glyph.failed) failed++, state = "failed";
            else drawn++;
        } catch (const std::bad_alloc &) {
            shortages++;
            state = "short";
        }
        all.add(&one.value, sizeof one.value);
        // $DUODECIMO_GLYPH_METRICS: the glyph's metrics and its rows, to see how two builds differ.
        if (getenv("DUODECIMO_GLYPH_METRICS")) {
            try {
                const OutlineFont::Glyph &glyph = font->glyphById((uint32_t)index, gray);
                printf("metrics: %ld advance %d left %d top %d width %d rows %d\n", index, glyph.advance, glyph.left, glyph.top,
                       glyph.width, glyph.rows);
                for (int row = 0; glyph.bits && row < glyph.rows; row++) {
                    for (int column = 0; column < glyph.width; column++) putchar(" .+#"[glyph.level(row, column) & 3]);
                    putchar('\n');
                }
            } catch (const std::bad_alloc &) {
            }
        }
        if (trace) printf("glyph: %s %d %s %ld %016llx %s\n", path.c_str(), pixels, gray ? "gray" : "mono", index,
                          (unsigned long long)one.value, state);
    }
    printf("glyphs: %s %d %s %ld of %ld drawn, hash %016llx, %ld failed, %ld short\n", path.c_str(), pixels,
           gray ? "gray" : "mono", drawn, count, (unsigned long long)all.value, failed, shortages);
    fflush(stdout);
}
