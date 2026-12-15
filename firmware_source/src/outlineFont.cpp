#include "cacheStats.h"
#include "allocation.h"
#include "profile.h"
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

#include "outlineFont.h"
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_ADVANCES_H
#include FT_DRIVER_H
#include FT_MODULE_H
#include FT_SIZES_H
#include FT_TRUETYPE_TABLES_H
#include FT_OUTLINE_H
#include <algorithm>
#include <sys/stat.h>

static const char *TAG = "outlineFont";

// FreeType's allocations go to PSRAM, keeping faces and the bytecode interpreter out of
// the scarce internal RAM. Through Memory, so that when PSRAM is short the open book's
// cached chapters and pictures give way, as they do for operator new: a large font's
// tables (Noto Sans CJK JP's regular and bold take about 1 MB) otherwise failed to load
// while the caches held the room.
static void *psramAlloc(FT_Memory, long size)
{
    void *block = Memory::allocate(size, MALLOC_CAP_SPIRAM);
    return block ? block : Memory::allocate(size);
}
static void psramFree(FT_Memory, void *block)
{
    free(block);
}
static void *psramRealloc(FT_Memory, long, long newSize, void *block)
{
    void *moved = heap_caps_realloc(block, newSize, MALLOC_CAP_SPIRAM);
    return moved ? moved : Memory::reallocate(block, newSize);
}

static FT_Library library()
{
    static FT_MemoryRec_ memory = { nullptr, psramAlloc, psramFree, psramRealloc };
    static FT_Library ftLibrary = nullptr;
    if (ftLibrary) return ftLibrary;
    if (FT_New_Library(&memory, &ftLibrary) != 0)
    {
        ESP_LOGE(TAG, "FreeType failed to start");
        return nullptr;
    }
    FT_Add_Default_Modules(ftLibrary);
    FT_Set_Default_Properties(ftLibrary);
    // Select engines that apply all of a font's hints for monochrome output: the classic
    // v35 TrueType interpreter, and FreeType's own CFF and Type 1 engines. Adobe's engines
    // fit only vertical positions and leave stem widths to the pixel grid.
    FT_UInt interpreter = TT_INTERPRETER_VERSION_35;
    FT_Property_Set(ftLibrary, "truetype", "interpreter-version", &interpreter);
    FT_UInt engine = FT_HINTING_FREETYPE;
    FT_Property_Set(ftLibrary, "cff", "hinting-engine", &engine);
    FT_Property_Set(ftLibrary, "type1", "hinting-engine", &engine);
    return ftLibrary;
}

// These are the blocks where icon and symbol fonts put their glyphs: arrows, technical
// symbols, enclosed alphanumerics through dingbats, supplemental arrows and symbols, the
// Private Use Area, and the emoji and symbol planes. A text font maps plenty of characters
// elsewhere.
static bool isSymbolBlock(FT_ULong c)
{
    return c <= 0x20 || (c >= 0x2190 && c <= 0x21FF) || (c >= 0x2300 && c <= 0x23FF) ||
           (c >= 0x2460 && c <= 0x27BF) || (c >= 0x2900 && c <= 0x2BFF) ||
           (c >= 0xE000 && c <= 0xF8FF) || (c >= 0x1F000 && c <= 0x1FAFF) || c >= 0xF0000;
}
static const int TEXT_CHARACTERS = 20;

OutlineFont::~OutlineFont()
{
    close();
}

bool OutlineFont::openFile(const std::string &path)
{
    close();
    if (!library()) return false;
    if (FT_New_Face(library(), path.c_str(), 0, &face) == 0) {
        size = face->size;
        return true;
    }
    ESP_LOGE(TAG, "Could not open %s", path.c_str());
    face = nullptr;
    return false;
}

bool OutlineFont::openMemory(const uint8_t *data, size_t size)
{
    close();
    if (!library()) return false;
    if (FT_New_Memory_Face(library(), data, size, 0, &face) == 0)
    {
        this->data = data;
        dataSize = size;
        this->size = face->size;
        return true;
    }
    ESP_LOGE(TAG, "Could not open an embedded font");
    face = nullptr;
    return false;
}

// Faces opened by openStream read their files through two shared handles. A read from a
// file neither handle has open closes the one used less recently and opens the file in its
// place, so any number of streamed faces hold at most two files open.
struct StreamHandle {
    std::string path;
    FILE *file = nullptr;
    uint32_t used = 0;
};
static StreamHandle streamHandles[2];
static uint32_t streamUse = 0;

struct StreamSource {
    FT_StreamRec rec;
    std::string path;
};

static FILE *streamFile(const std::string &path)
{
    StreamHandle *oldest = &streamHandles[0];
    for (auto &handle : streamHandles) {
        if (handle.file && handle.path == path) {
            handle.used = ++streamUse;
            return handle.file;
        }
        if (handle.used < oldest->used) oldest = &handle;
    }
    if (oldest->file) fclose(oldest->file);
    oldest->file = fopen(path.c_str(), "rb");
    oldest->path = path;
    oldest->used = ++streamUse;
    if (!oldest->file) ESP_LOGE(TAG, "Could not open %s", path.c_str());
    return oldest->file;
}

// FreeType's stream read: a count of 0 is a seek, which returns 0 on success; otherwise it
// returns the number of bytes read.
static unsigned long streamReadBody(FT_Stream stream, unsigned long offset, unsigned char *buffer, unsigned long count);
// Called from C, so nothing may be thrown back into it.
static unsigned long streamRead(FT_Stream stream, unsigned long offset, unsigned char *buffer, unsigned long count) noexcept
{
    return Memory::guarded("streamRead", (unsigned long)(0), [&] { return streamReadBody(stream, offset, buffer, count); });
}

static unsigned long streamReadBody(FT_Stream stream, unsigned long offset, unsigned char *buffer, unsigned long count)
{
    ProfileSpan span(PROFILE_FONT_READ);
    FILE *file = streamFile(static_cast<StreamSource *>(stream->descriptor.pointer)->path);
    if (!file || fseek(file, offset, SEEK_SET) != 0) return count ? 0 : 1;
    return count ? fread(buffer, 1, count, file) : 0;
}

static void streamCloseBody(FT_Stream stream);
// Called from C, so nothing may be thrown back into it.
static void streamClose(FT_Stream stream) noexcept
{
    Memory::guarded("streamClose", [&] { streamCloseBody(stream); });
}

static void streamCloseBody(FT_Stream stream)
{
}

void OutlineFont::closeStreamFiles()
{
    for (auto &handle : streamHandles) {
        if (handle.file) fclose(handle.file);
        handle = StreamHandle();
    }
}

bool OutlineFont::openStream(const std::string &path)
{
    close();
    if (!library()) return false;
    struct stat st;
    if (stat(path.c_str(), &st) != 0) {
        ESP_LOGE(TAG, "Could not open %s", path.c_str());
        return false;
    }
    StreamSource *source = new StreamSource();
    source->path = path;
    source->rec.size = st.st_size;
    source->rec.descriptor.pointer = source;
    source->rec.read = streamRead;
    source->rec.close = streamClose;
    FT_Open_Args args = {};
    args.flags = FT_OPEN_STREAM;
    args.stream = &source->rec;
    if (FT_Open_Face(library(), &args, 0, &face) != 0) {
        ESP_LOGE(TAG, "Could not open %s", path.c_str());
        face = nullptr;
        delete source;
        return false;
    }
    size = face->size;
    stream = std::shared_ptr<void>(source, [](void *p) { delete static_cast<StreamSource *>(p); });
    streamPath = path;
    return true;
}

// Each size of a font once opened a face of its own, parsing the font's tables again: about
// 27 KB a size, kept for every size any book had used, which over a library took megabytes
// of PSRAM. A size added to the source's face shares its tables, and the face is referenced,
// so it stays open, with the stream it reads, however the two are closed.
bool OutlineFont::openShared(const OutlineFont &source)
{
    close();
    if (!source.face || FT_Reference_Face(source.face) != 0) return false;
    face = source.face;
    if (FT_New_Size(face, &size) != 0) {
        FT_Done_Face(face);
        face = nullptr;
        size = nullptr;
        return false;
    }
    ownSize = true;
    stream = source.stream;
    streamPath = source.streamPath;
    data = source.data;
    dataSize = source.dataSize;
    return true;
}

// Make this font's size the face's current one.
void OutlineFont::activate()
{
    if (face && size && face->size != size) FT_Activate_Size(size);
}

bool OutlineFont::isScalable() const
{
    return face && FT_IS_SCALABLE(face);
}

std::vector<int> OutlineFont::strikeSizes() const
{
    std::vector<int> sizes;
    for (int i = 0; face && i < face->num_fixed_sizes; i++) sizes.push_back((face->available_sizes[i].y_ppem + 32) >> 6);
    return sizes;
}

void OutlineFont::close()
{
    clearCache();
    if (face) {
        // A shared face's own size may be current; another font's is then made current
        // when it is next used.
        if (ownSize) FT_Done_Size(size);
        FT_Done_Face(face); // a shared face closes when its last font does
    }
    face = nullptr;
    size = nullptr;
    ownSize = false;
    indexes.clear();
    stream.reset();
    streamPath.clear();
    data = nullptr;
    dataSize = 0;
    pixels = 0;
}

// Every face's glyphs, rendered (with the bytes of their bitmaps), their advances measured
// without rendering, and their glyph indexes, looked up in the character map.
// Rendered glyphs are kept for every font, the interface's and the fallbacks' (which stay
// open from book to book) as well as the book's, within one budget: the least recently used
// glyphs of any font give way to a new one. Counted are the bitmaps and, for each glyph, about
// what its entry in the font's map and in the order of use take. 1 MB holds the 4,100
// characters of 紅樓夢 (Gutenberg 24264) in Unifont, about 525 KB, or in a CJK outline font
// at book size, about twice the bitmaps; a Latin book uses a few hundred glyphs. Without a budget, every CJK book opened added its
// characters to the fallback's cache for as long as the device ran.
static CacheStats::Counter glyphStats("glyphs", 1024 * 1024), advanceStats("advances"), indexStats("glyph indexes");
static size_t glyphBytes, glyphCount;
static const size_t GLYPH_ENTRY_BYTES = 96;
static std::list<UsedGlyph> glyphsUsed;   // most recently used first

static size_t glyphsHeld() { return glyphBytes + glyphCount * GLYPH_ENTRY_BYTES; }

// FreeType's cache of CFF subroutines read from streamed fonts (cffload.c), which counts in C.
extern "C" unsigned long diptyx_cff_subr_counts[6];
static struct CffSubrStats : CacheStats::Counter {
    CffSubrStats() : Counter("cff subroutines", 128 * 1024)   // its CFF_SUBR_CACHE_SIZE
    {
        sync = [](Counter &c, bool reset) {
            unsigned long *n = diptyx_cff_subr_counts;
            if (reset) n[0] = n[1] = n[2] = n[3] = 0;
            c.hits = n[0];
            c.misses = n[1];
            c.evictions = n[2];
            c.missBytes = n[3];
            c.holds(n[4], n[5]);
        };
    }
} cffSubrStats;

void OutlineFont::clearCache()
{
    if (!cache.empty()) glyphStats.dropped();
    for (auto &entry : cache) {
        if (entry.second.bits) glyphBytes -= (size_t)entry.second.pitch * entry.second.rows;
        free(entry.second.bits);
        glyphsUsed.erase(entry.second.used);
    }
    glyphCount -= cache.size();
    glyphStats.holds(glyphBytes, glyphCount);
    cache.clear();
    advances.clear();
}

bool OutlineFont::setPixelSize(int size)
{
    if (!face) return false;
    if (size == pixels) return true;
    clearCache();
    activate();
    if (FT_IS_SCALABLE(face))
    {
        if (FT_Set_Pixel_Sizes(face, 0, size) != 0) return false;
    }
    else
    {
        // For a bitmap-only font, select the strike of exactly that size.
        int strike = -1;
        for (int i = 0; i < face->num_fixed_sizes; i++)
            if ((face->available_sizes[i].y_ppem + 32) >> 6 == size) strike = i;
        if (strike < 0 || FT_Select_Size(face, strike) != 0) return false;
    }
    pixels = size;
    ascender = (face->size->metrics.ascender + 63) >> 6;
    descender = -((-face->size->metrics.descender + 63) >> 6);
    lineHeight = (face->size->metrics.height + 63) >> 6;
    if (lineHeight < ascender - descender) lineHeight = ascender - descender;
    return true;
}

// A code point's glyph index, kept for the face's life, as text asks for the same characters
// again and again and the character map is searched afresh each time.
uint32_t OutlineFont::glyphIndex(int codepoint)
{
    auto found = indexes.find(codepoint);
    if (found != indexes.end()) {
        indexStats.hit();
        return found->second;
    }
    indexStats.miss();
    uint32_t index = face ? FT_Get_Char_Index(face, codepoint) : 0;
    indexes[codepoint] = index;
    return index;
}

int OutlineFont::unitsPerEm() const
{
    return face ? face->units_per_EM : 0;
}

int OutlineFont::capHeightUnits()
{
    if (!face || !FT_IS_SCALABLE(face)) return 0;
    if (const TT_OS2 *os2 = (const TT_OS2 *)FT_Get_Sfnt_Table(face, FT_SFNT_OS2))
        if (os2->version >= 2 && os2->sCapHeight > 0) return os2->sCapHeight;
    activate();
    FT_UInt index = FT_Get_Char_Index(face, 'H');
    if (!index || FT_Load_Glyph(face, index, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING) != 0 ||
        face->glyph->format != FT_GLYPH_FORMAT_OUTLINE)
        return 0;
    FT_BBox box;
    FT_Outline_Get_CBox(&face->glyph->outline, &box);
    return box.yMax > 0 ? (int)box.yMax : 0;
}

bool OutlineFont::hasGlyph(int codepoint)
{
    return face && glyphIndex(codepoint) != 0;
}

// An outline's advance is its unhinted one, read from the font's horizontal metrics
// (hmtx) and scaled as FreeType scales linearHoriAdvance, then rounded. Reading it does not
// load the glyph's outline, let alone hint and render it, so laying out a book, which
// measures every character, costs no rendering; and glyph() takes its advance from here,
// so a page is drawn exactly as it was laid out.
int OutlineFont::outlineAdvance(int codepoint)
{
    FT_Fixed linear = 0;
    activate();
    if (FT_Get_Advance(face, glyphIndex(codepoint), FT_LOAD_NO_HINTING, &linear) != 0) return 0;
    return (linear + 0x8000) >> 16;
}

int OutlineFont::advance(int codepoint)
{
    auto found = cache.find(codepoint);
    if (found != cache.end()) return found->second.advance;
    if (!face) return 0;
    // A bitmap strike's advance comes with its glyph.
    if (!FT_IS_SCALABLE(face)) return glyph(codepoint).advance;
    auto known = advances.find(codepoint);
    if (known != advances.end()) {
        advanceStats.hit();
        return known->second;
    }
    advanceStats.miss();
    int pixels = outlineAdvance(codepoint);
    advances[codepoint] = pixels;
    return pixels;
}

// A glyph let go: its bitmap, its place in the order of use, and its entry.
void OutlineFont::forget(int key)
{
    auto found = cache.find(key);
    if (found == cache.end()) return;
    Glyph &glyph = found->second;
    if (glyph.bits) glyphBytes -= (size_t)glyph.pitch * glyph.rows;
    free(glyph.bits);
    glyphsUsed.erase(glyph.used);
    cache.erase(found);
    glyphStats.holds(glyphBytes, --glyphCount);
}

// The least recently used glyphs, of whatever font, give way until those kept fit the
// budget, all but the one just made (keeping, key). Callers use each glyph before asking for
// the next, so the least recently used are none that a caller still holds.
void OutlineFont::trim(const OutlineFont *keeping, int key)
{
    size_t budget = glyphStats.budget;
    while (glyphsHeld() > budget && glyphsUsed.size() > 1) {
        UsedGlyph oldest = glyphsUsed.back();
        if (oldest.font == keeping && oldest.key == key) break;
        oldest.font->forget(oldest.key);
        glyphStats.evicted();
    }
}

const OutlineFont::Glyph &OutlineFont::glyph(int codepoint, bool gray)
{
    gray = gray && face && FT_IS_SCALABLE(face);
    int key = gray ? codepoint | (1 << 30) : codepoint;   // code points are below 2^21
    auto found = cache.find(key);
    if (found != cache.end()) {
        glyphStats.hit();
        glyphsUsed.splice(glyphsUsed.begin(), glyphsUsed, found->second.used);
        return found->second;
    }
    glyphStats.miss();
    int scaled = face && FT_IS_SCALABLE(face) ? advance(codepoint) : 0;
    trim(this, key);
    Glyph &glyph = cache[key];
    glyphsUsed.push_front({this, key});
    glyph.used = glyphsUsed.begin();
    glyphStats.holds(glyphBytes, ++glyphCount);
    if (!face) return glyph;
    ProfileSpan span(PROFILE_GLYPH);
    // The target mode lets FreeType choose the font's hints, or the auto-hinter for a
    // TrueType font without hinting instructions. Gray glyphs keep the same hints: the
    // outline hinted for black and white, rendered as coverage.
    activate();
    // A glyph that cannot be loaded (its font's file unreadable for the moment, say) is not
    // kept, so it is tried again when next drawn: kept, it was blank, and of no width, until
    // the face was closed, and the font picker saved names drawn without it.
    auto failure = [&](FT_Error error) -> const Glyph & {
        ESP_LOGW(TAG, "Glyph U+%04X of %s not loaded: FreeType error %d", codepoint,
                 face->family_name ? face->family_name : "?", error);
        forget(key);
        static Glyph failed;
        failed = Glyph();
        failed.advance = scaled;
        failed.failed = true;
        return failed;
    };
    if (FT_Error error = FT_Load_Glyph(face, glyphIndex(codepoint), gray ? FT_LOAD_TARGET_MONO : FT_LOAD_RENDER | FT_LOAD_TARGET_MONO))
        return failure(error);
    FT_GlyphSlot slot = face->glyph;
    if (gray) if (FT_Error error = FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL)) return failure(error);
    if (gray && slot->bitmap.pixel_mode == FT_PIXEL_MODE_GRAY)
    {
        // Each pixel's coverage, 0 to 255, to the nearest of four levels of ink.
        glyph.advance = scaled;
        glyph.left = slot->bitmap_left;
        glyph.top = slot->bitmap_top;
        glyph.width = slot->bitmap.width;
        glyph.rows = slot->bitmap.rows;
        glyph.depth = 2;
        glyph.pitch = (glyph.width + 3) / 4;
        size_t bytes = (size_t)glyph.pitch * glyph.rows;
        if (bytes) glyph.bits = (uint8_t *)heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM);
        if (!glyph.bits) { glyph.width = glyph.rows = 0; return glyph; }
        glyphBytes += bytes;
        glyphStats.holds(glyphBytes, glyphCount);
        int stride = slot->bitmap.pitch > 0 ? slot->bitmap.pitch : -slot->bitmap.pitch;
        for (int r = 0; r < glyph.rows; r++)
            for (int c = 0; c < glyph.width; c++) {
                int level = (slot->bitmap.buffer[r * stride + c] * 3 + 127) / 255;
                glyph.bits[r * glyph.pitch + c / 4] |= level << (6 - 2 * (c & 3));
            }
        return glyph;
    }
    // A bitmap strike's advance is its own; an outline's is outlineAdvance's.
    glyph.advance = FT_IS_SCALABLE(face) ? scaled : (slot->advance.x + 32) >> 6;
    glyph.left = slot->bitmap_left;
    glyph.top = slot->bitmap_top;
    glyph.width = slot->bitmap.width;
    glyph.rows = slot->bitmap.rows;
    glyph.pitch = slot->bitmap.pitch > 0 ? slot->bitmap.pitch : -slot->bitmap.pitch;
    size_t bytes = (size_t)glyph.pitch * glyph.rows;
    if (bytes && slot->bitmap.pixel_mode == FT_PIXEL_MODE_MONO)
    {
        glyph.bits = (uint8_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
        if (glyph.bits) {
            memcpy(glyph.bits, slot->bitmap.buffer, bytes);
            glyphBytes += bytes;
            glyphStats.holds(glyphBytes, glyphCount);
        }
    }
    if (!glyph.bits) glyph.width = glyph.rows = 0;
    return glyph;
}

// This returns a face's Class. A face is monospaced if a space, an i, and an M advance
// alike. Otherwise it is serif or sans serif by its OS/2 table's IBM family class, then its
// PANOSE serif style, then the shape of its capital H (or I), then its name.
static int classify(FT_Face face, const std::string &family)
{
    if (!FT_IS_SCALABLE(face) && face->num_fixed_sizes > 0) FT_Select_Size(face, 0);
    FT_Int32 flags = FT_IS_SCALABLE(face) ? FT_LOAD_NO_SCALE : FT_LOAD_DEFAULT;
    FT_Fixed advances[3];
    const FT_ULong probes[3] = {' ', 'i', 'M'};
    bool measured = true;
    for (int i = 0; i < 3; i++) {
        FT_UInt index = FT_Get_Char_Index(face, probes[i]);
        if (!index || FT_Get_Advance(face, index, flags, &advances[i]) != 0) measured = false;
    }
    // Or so declared: post's isFixedPitch, or PANOSE's proportion 9.
    if (FT_IS_FIXED_WIDTH(face)) return OutlineFont::MONOSPACE;
    if (const TT_OS2 *os2 = (const TT_OS2 *)FT_Get_Sfnt_Table(face, FT_SFNT_OS2))
        if (os2->panose[3] == 9) return OutlineFont::MONOSPACE;
    if (measured && advances[0] == advances[1] && advances[1] == advances[2]) return OutlineFont::MONOSPACE;
    if (const TT_OS2 *os2 = (const TT_OS2 *)FT_Get_Sfnt_Table(face, FT_SFNT_OS2)) {
        int ibm = os2->sFamilyClass >> 8;
        if (ibm == 8) return OutlineFont::SANS_SERIF;
        if (ibm >= 1 && ibm <= 7) return OutlineFont::SERIF;
        int serifStyle = os2->panose[1];
        if (serifStyle >= 11 && serifStyle <= 13) return OutlineFont::SANS_SERIF;
        if (serifStyle >= 2 && serifStyle <= 10) return OutlineFont::SERIF;
    }
    // A sans serif's capital H is two bars and a crossbar, twelve points (up to fourteen are
    // allowed); a serif's has serifs. The H, rather than the I: some sans serifs give their I
    // serifs to tell it from l (Atkinson Hyperlegible), and of 229 families of the user's that
    // declare their class, the H agreed with 214, the I with 206 (2026-12-11). The I serves
    // a font without an H: a bar of four points, up to six.
    if (FT_IS_SCALABLE(face))
        for (auto [letter, most] : {std::make_pair('H', 14), std::make_pair('I', 6)}) {
            FT_UInt capital = FT_Get_Char_Index(face, letter);
            if (capital && FT_Load_Glyph(face, capital, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING) == 0 &&
                face->glyph->format == FT_GLYPH_FORMAT_OUTLINE && face->glyph->outline.n_points > 0)
                return face->glyph->outline.n_points <= most ? OutlineFont::SANS_SERIF : OutlineFont::SERIF;
        }
    std::string name = family;
    std::transform(name.begin(), name.end(), name.begin(), ::tolower);
    return name.find("sans") != std::string::npos ? OutlineFont::SANS_SERIF : OutlineFont::SERIF;
}

// A face's Kind. Declared by its OS/2 table when it says (IBM class 10, scripts, or PANOSE
// kind 3, hand written; 9 or 4, decorative; 12 or 5, symbols; 1 to 8 or 2, text). Otherwise,
// an upright face is taken to be a script when its glyphs say so, as measured on a library of
// 602 families (tools/font-classes.py in the notes; 25 of 28 scripts found, 3 of 268 text faces
// mistaken): it slants (post's italicAngle), or most of its lowercase letters reach both side
// bearings (joined), or its l n H E have almost no straight axis-aligned segments and a
// quarter of its letters join. A face found wrongly is still listed, under another heading.
static int kindOf(FT_Face face, bool italic)
{
    if (const TT_OS2 *os2 = (const TT_OS2 *)FT_Get_Sfnt_Table(face, FT_SFNT_OS2)) {
        int ibm = os2->sFamilyClass >> 8, panose = os2->panose[0];
        if (ibm == 10 || panose == 3) return OutlineFont::CURSIVE;
        if (ibm == 9 || panose == 4) return OutlineFont::FANTASY;
        if (ibm == 12 || panose == 5) return OutlineFont::SYMBOL;
        if ((ibm >= 1 && ibm <= 8) || panose == 2) return OutlineFont::TEXT;
    }
    if (italic || !FT_IS_SCALABLE(face)) return OutlineFont::TEXT;
    if (const TT_Postscript *post = (const TT_Postscript *)FT_Get_Sfnt_Table(face, FT_SFNT_POST))
        if (post->italicAngle > 0x10000 || post->italicAngle < -0x10000) return OutlineFont::CURSIVE;
    auto load = [&](char c) {
        FT_UInt index = FT_Get_Char_Index(face, c);
        return index && FT_Load_Glyph(face, index, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING) == 0 &&
               face->glyph->format == FT_GLYPH_FORMAT_OUTLINE;
    };
    int joined = 0, letters = 0;
    for (char c : std::string("acdehilmnotu")) {
        if (!load(c)) continue;
        letters++;
        FT_BBox box;
        FT_Outline_Get_CBox(&face->glyph->outline, &box);
        FT_Pos advance = face->glyph->metrics.horiAdvance;
        if (box.xMin <= advance / 50 && box.xMax >= advance - advance / 50) joined++;
    }
    if (letters < 6) return OutlineFont::TEXT;
    if (joined * 2 >= letters) return OutlineFont::CURSIVE;
    int straight = 0, segments = 0, tolerance = std::max(1, face->units_per_EM / 500);
    for (char c : std::string("lnHE")) {
        if (!load(c)) continue;
        const FT_Outline &outline = face->glyph->outline;
        for (int contour = 0, first = 0; contour < outline.n_contours; first = outline.contours[contour++] + 1) {
            int last = outline.contours[contour];
            for (int i = first; i <= last; i++) {
                if (FT_CURVE_TAG(outline.tags[i]) != FT_CURVE_TAG_ON) continue;
                segments++;
                int next = i == last ? first : i + 1;
                if (FT_CURVE_TAG(outline.tags[next]) != FT_CURVE_TAG_ON) continue;   // a curve
                FT_Vector a = outline.points[i], b = outline.points[next];
                if (std::abs(a.x - b.x) < tolerance || std::abs(a.y - b.y) < tolerance) straight++;
            }
        }
    }
    if (segments && straight * 100 < segments * 3 && joined * 4 >= letters) return OutlineFont::CURSIVE;
    return OutlineFont::TEXT;
}

bool OutlineFont::describe(const std::string &path, std::string &family, std::string &style,
                           bool &bold, bool &italic, bool &setsText, std::vector<int> &strikes, int &fontClass,
                           int *kind, int *weight)
{
    FT_Face probe;
    if (!library() || FT_New_Face(library(), path.c_str(), 0, &probe) != 0) return false;
    family = probe->family_name ? probe->family_name : "";
    style = probe->style_name ? probe->style_name : "";
    // Bold and italic come from the style bits, then the weight and the style's name, since
    // some fonts leave the bits unset on their bold or italic faces (URW's Demi faces, Libre
    // Baskerville's italic).
    bold = probe->style_flags & FT_STYLE_FLAG_BOLD;
    italic = probe->style_flags & FT_STYLE_FLAG_ITALIC;
    std::string lower = style;
    for (char &c : lower) c = tolower((unsigned char)c);
    int weightClass = 0;
    if (const TT_OS2 *os2 = (const TT_OS2 *)FT_Get_Sfnt_Table(probe, FT_SFNT_OS2))
    {
        // Some old fonts give the weight in ninths (1 to 9) rather than hundreds.
        weightClass = os2->usWeightClass < 10 ? os2->usWeightClass * 100 : os2->usWeightClass;
        bold |= weightClass >= 600;
    }
    for (const char *word : {"bold", "demi", "heavy", "black"})
        bold |= lower.find(word) != std::string::npos;
    if (weight) *weight = weightClass > 0 ? weightClass : bold ? 700 : 400;
    italic |= lower.find("italic") != std::string::npos || lower.find("oblique") != std::string::npos;
    int textCharacters = 0;
    if (FT_Select_Charmap(probe, FT_ENCODING_UNICODE) == 0)
    {
        FT_UInt index;
        for (FT_ULong c = FT_Get_First_Char(probe, &index); index != 0 && textCharacters < TEXT_CHARACTERS;
             c = FT_Get_Next_Char(probe, c, &index))
            textCharacters += !isSymbolBlock(c);
    }
    setsText = textCharacters >= TEXT_CHARACTERS;
    strikes.clear();
    if (!FT_IS_SCALABLE(probe))
        for (int i = 0; i < probe->num_fixed_sizes; i++) strikes.push_back((probe->available_sizes[i].y_ppem + 32) >> 6);
    fontClass = classify(probe, family);
    if (kind) *kind = kindOf(probe, italic);
    FT_Done_Face(probe);
    return !family.empty();
}
