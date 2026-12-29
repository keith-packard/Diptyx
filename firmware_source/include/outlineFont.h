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
#include "board.h"
#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "allocation.h"
#include "fixedCache.h"

struct FT_FaceRec_;
struct FT_SizeRec_;
struct hb_font_t;

// A TrueType, OpenType, or Type 1 font rendered by FreeType as monochrome glyphs at one
// pixel size. Glyphs are hinted by the font's own instructions when it has them, and by
// FreeType's auto-hinter when it does not. A bitmap-only OpenType font (.otb) offers only
// its strikes' sizes. Rendered glyphs are cached until the size changes.
class OutlineFont;
// A rendered glyph's place in the order all fonts' glyphs were last used (OutlineFont::trim).
struct UsedGlyph {
    OutlineFont *font;
    int key;
    uint64_t used = 0;   // when, in the order of the cache pool's uses (cachePool.h)
};
// Every font's rendered glyphs, most recently used first (Memory::Kept, as the glyphs are).
using GlyphOrder = std::list<UsedGlyph, Memory::Kept<UsedGlyph>>;

// A font, its glyphs, and FreeType's face are kept from one layout pass to the next, though a
// pass opens it as its text asks: in the kept pool (Memory::kept).
class OutlineFont : public Memory::InPool<Memory::kept> {
public:
    struct Glyph {
        int16_t advance = 0;      // pixels, rounded from the unhinted advance
        int16_t left = 0;         // pixels from the origin to the bitmap's left column
        int16_t top = 0;          // pixels from the baseline up to the bitmap's top row
        uint16_t width = 0;
        uint16_t rows = 0;
        uint16_t pitch = 0;
        uint8_t *bits = nullptr;  // rows of pitch bytes, leftmost pixel in the high bit(s)
        uint8_t depth = 1;        // bits a pixel: 1, inked or not, or 2, a level of ink
        bool failed = false;      // FreeType could not load or render it: drawn as nothing, not kept
        GlyphOrder::iterator used;  // its place in the order of use
        // Without PSRAM, a glyph too large to be kept whole has a band of its rows at a time:
        // bits hold rows bandTop to bandTop + bandRows - 1 (bandRows 0: every row), and
        // rowBits draws the band the row asked for is in, in the same memory, from the font
        // again (OutlineFont::band): any glyph is drawn right in the glyphs' fixed memory, a
        // large one more slowly. Its rows are read through rowBits (or level and pixel) alone.
        mutable uint16_t bandTop = 0;
        uint16_t bandRows = 0;
        OutlineFont *bandFont = nullptr;
        int bandKey = 0;
        // A row's bytes: pitch of them, the leftmost pixel in the high bit(s).
        const uint8_t *rowBits(int row) const
        {
            if (bandRows && (unsigned)(row - bandTop) >= bandRows) bandFont->band(*this, row);
            return bits + (row - bandTop) * pitch;
        }
        bool pixel(int row, int col) const { return level(row, col) != 0; }
        // The pixel's ink, 0 (none) to 3 (black).
        int level(int row, int col) const
        {
            const uint8_t *line = rowBits(row);
            if (depth == 1) return line[col >> 3] & (0x80 >> (col & 7)) ? 3 : 0;
            return (line[col >> 2] >> (6 - 2 * (col & 3))) & 3;
        }
    };
    // A banded glyph's bits made the band row is in (Glyph::rowBits).
    void band(const Glyph &glyph, int row);

    OutlineFont();
    ~OutlineFont();
    // Each font open: its face, source, size, and glyphs, a line each (the console's
    // "faces"). Only from the task that uses the fonts.
    static void report();
    OutlineFont(const OutlineFont &) = delete;
    OutlineFont &operator=(const OutlineFont &) = delete;

    // Open a font file that FreeType reads itself, as glyphs need it, holding the file open.
    bool openFile(const std::string &path);
    // Open a font that stays at the given address, such as one embedded in flash.
    bool openMemory(const uint8_t *data, size_t size);
    // Open a font file read as glyphs need it, through handles shared by every face opened
    // this way, so they hold at most two files open.
    bool openStream(const std::string &path);
    // Close the handles streamed faces read through; they are opened again as needed.
    static void closeStreamFiles();
    // Open the font that source holds at another size. The two share one FreeType face, and
    // so its tables, each with its own size; the face stays open until both are closed.
    bool openShared(const OutlineFont &source);
    bool isScalable() const;
    // This returns a bitmap-only font's strike sizes, in pixels per em.
    std::vector<int> strikeSizes() const;
    void close();
    bool isOpen() const { return face != nullptr || asleep; }
    // Without PSRAM: every font's FreeType face but keep's closed, each font left asleep, to
    // be opened again when it is next drawn with (sleep, in outlineFont.cpp). Whether any was.
    static bool sleepOthers(const OutlineFont *keep);
    bool setPixelSize(int pixels);

    bool hasGlyph(int codepoint);
    // The height of the face's capital letters, in its design units over unitsPerEm: OS/2's
    // sCapHeight, else the top of its H. 0 for a bitmap font.
    int capHeightUnits();
    int unitsPerEm() const;
    // How many glyphs the face has: glyphById's indexes are below it.
    long faceGlyphs() const;
    // This returns the glyph for a code point, or the font's .notdef glyph when it has none.
    // With gray, the glyph is the same hinted outline rendered as coverage, in four levels of
    // ink (frame.h) rather than inked or not; a bitmap font's glyphs are as they are.
    const Glyph &glyph(int codepoint, bool gray = false);
    // The glyph of index in the font, as shaping gives it, cached beside the code points'.
    const Glyph &glyphById(uint32_t index, bool gray = false);

    // One glyph of shaped text: its index in the font, the index in the text of the first
    // character it was made from (its cluster), and its advance and its offset from the pen,
    // in 64ths of a pixel at the font's size, from the font's unhinted metrics as text is
    // measured.
    struct Shaped {
        uint32_t glyph;
        uint32_t cluster;
        int32_t advance;
        int32_t xOffset;
        int32_t yOffset;
    };
    // Shape text[from, to) with HarfBuzz as one run of one script (HarfBuzz's hb_script_t, an
    // ISO 15924 tag), direction, and language (a BCP 47 tag, or null), with text[contextFrom,
    // contextTo), its word, as the context HarfBuzz reads beyond the run's ends (so Arabic
    // letters join across them): only the word, so a run is shaped the same wherever its text
    // block begins (a page's start, the rest of a node carried over). The glyphs come in visual
    // order, left to right, their clusters descending in right-to-left text. False for a font
    // that cannot be shaped (a bitmap font), or when memory runs out. Shaped words are kept,
    // within a budget, and reused.
    bool shape(const std::vector<int> &text, int contextFrom, int contextTo, int from, int to, uint32_t script,
               bool rightToLeft, const char *language, std::vector<Shaped> &glyphs);
    // Forget every shaped word kept, freeing their block: when the book changes, as the
    // words are of its faces.
    static void releaseShaped();
    // Free what FreeType and HarfBuzz make for themselves, once a mode's fonts are closed:
    // the shaping buffer, HarfBuzz's tables made at first use and the language tags it was
    // given, and FreeType's library with its modules. The next mode makes what it uses again.
    static void endMode();
    // Forget every glyph of every font, the cache pool's least share too, and the maps'
    // buckets: when the book changes without PSRAM, so the kept pool's pages, each held by
    // a few glyphs, come back for the next book.
    static void forgetGlyphs();
    // This returns a code point's advance in pixels, as glyph() would give it, but for an
    // outline font without loading the glyph: laying out text needs only advances.
    int advance(int codepoint);

    // These are pixel metrics at the current size.
    int ascender = 0;
    int descender = 0;   // negative, below the baseline
    int lineHeight = 0;
    int xHeight = 0;     // OS/2's sxHeight, else half an em, as CSS takes it

    // A font's kind, as CSS's generic families name them.
    enum Class { SERIF, SANS_SERIF, MONOSPACE };
    // What a face is for, for the font picker's groups: text, or display as a script, a
    // decorative face, or symbols.
    enum Kind { TEXT, CURSIVE, FANTASY, SYMBOL };

    // Read a font file's family and style without opening it for rendering. setsText says
    // whether its Unicode character map has characters beyond the symbol and icon blocks, as
    // text fonts do and icon fonts do not. strikes lists the pixel sizes of a bitmap-only
    // font (empty for a scalable one). fontClass is its Class: monospace when a space, an i,
    // and an M are as wide, otherwise serif or sans serif by the font's own classification,
    // the shape of its capital I, or its name. kind, when asked for, is its Kind: as the font
    // declares it (OS/2's IBM family class, PANOSE's family kind), else, for an upright face,
    // cursive when its glyphs say so (see kindOf), else text. weight, when asked for, is its
    // OS/2 weight class (400 regular, 700 bold), else 700 or 400 by bold. ranges, when asked
    // for, are the four words of OS/2's ulUnicodeRange, the Unicode blocks it declares it
    // covers (all zero when it has no OS/2 table). langs, when asked for, is the set of
    // languages (Orthography) whose letters its character map has, a bit each.
    // How many faces a font file holds: a collection's (.ttc, .otc) several, others one; 0
    // if it cannot be read. A face of a collection is opened as FILE#N, N from 0.
    static int faceCount(const std::string &path);
    static bool describe(const std::string &path, std::string &family, std::string &style,
                         bool &bold, bool &italic, bool &setsText, std::vector<int> &strikes, int &fontClass,
                         int *kind = nullptr, int *weight = nullptr, uint32_t *ranges = nullptr,
                         uint32_t *langs = nullptr);

private:
    void clearCache();
    const Glyph &render(int key, uint32_t index, bool gray, int scaled, int codepoint);
    int loadToDraw(uint32_t index, int flags);   // FreeType's error
    // Asleep: its face closed, the font otherwise as it was (sleep, wake). What its face
    // said of itself as it opened is kept for the while.
    bool asleep = false;
    int unitsEm = 0;
    long glyphsInFace = 0;
    bool sleep();
    void wake();
    hb_font_t *harfbuzzFont();
    // Glyphs asked for by index are cached under their index with this bit, apart from code
    // points (below 2^21) and below the gray bit (2^30).
    static const uint32_t GLYPH_ID_KEY = 1u << 29;
    void forget(int key);
    static void trim(const OutlineFont *keeping, int key);
    friend struct GlyphMember;
    int outlineAdvance(int codepoint);
    void activate();
    // Every font, open or not, linked through itself, for report.
    static OutlineFont *first;
    OutlineFont *next = nullptr, *previous = nullptr;
    FT_FaceRec_ *face = nullptr;
    // This font's size on the face. A face serves several fonts, each at its own size, made
    // current (activate) before anything that depends on it.
    FT_SizeRec_ *size = nullptr;
    bool ownSize = false;          // a size added to a shared face, rather than the face's own
    // Without PSRAM, a scalable size added to a shared face keeps its hinting state (the
    // TrueType interpreter's context, storage, twilight zone, and scaled CVT, about 4 KB) only
    // while it is among the LIVE_SIZES used most recently; otherwise size is null, and
    // activate makes it again, which runs the font's prep program again (limitLiveSizes).
    uint32_t sizeUsed = 0;
    void remakeSize();
    void limitLiveSizes();
    static bool releaseHinting();
    bool ownFirstSize();
    const uint8_t *data = nullptr; // the font data the face reads, wherever it is
    size_t dataSize = 0;
    std::shared_ptr<void> stream;  // the FreeType stream of a face opened by openStream
    Memory::KeptString streamPath;
    Memory::KeptString filePath;   // the file of a face opened by openFile
    const OutlineFont *openOn(const uint8_t *source, const std::string &path) const;
    int pixels = 0;
    hb_font_t *hbFont = nullptr;   // HarfBuzz's font over this face at hbPixels, made when first shaped
    int hbPixels = 0;
    uint32_t hbSerial = 0;         // a number no other HarfBuzz font made has had, for the shaped-word cache
    // Its rendered glyphs, with PSRAM: a map of them, the least recently used of every font's
    // giving way within a budget. Without, they are in the glyph ring (glyphRing.h), found
    // there by glyphSerial, a number no other font has had, taken anew whenever this font's
    // glyphs change (clearCache), so the old ones are found no more; the map stays empty.
    std::unordered_map<int, Glyph, std::hash<int>, std::equal_to<int>, Memory::Kept<std::pair<const int, Glyph>>> cache;
    uint32_t glyphSerial = 0;
    // Each code point's glyph index (0 where the font has none) and, for code points not yet
    // rendered, its advance, kept in a fixed table while the face is open. The table is
    // allocated as the face opens, beside its other allocations: made at its first lookup,
    // a face kept open (the interface's, the book font) left it wherever the heap had room.
    struct CodeInfo {
        uint32_t index;
        int16_t advance;
        uint8_t known; // INDEX_KNOWN, ADVANCE_KNOWN
    };
    static const uint8_t INDEX_KNOWN = 1, ADVANCE_KNOWN = 2;
    // Each code point's glyph index and advance. With PSRAM, each font's own 512; without, one
    // cache of 256 that every font shares, keyed by the font's codesSerial and the code point,
    // where each font's 64 had taken 15 KB, a kilobyte each, of the X3's heap. A size change
    // takes a new codesSerial, as the advances change, and the old entries are taken over by
    // others as they come.
#if BOARD_PSRAM
    FixedCache<CodeInfo, 9> codes;
#else
    uint32_t codesSerial = 0;
    static FixedCache<CodeInfo, 8> &sharedCodes();
#endif
    CodeInfo *findCode(int codepoint);
    CodeInfo *claimCode(int codepoint);
    void reserveCodes();
    void releaseCodes();
    void forgetAdvances();
    uint32_t glyphIndex(int codepoint);
};
