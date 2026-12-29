#include "cacheStats.h"
#include "cachePool.h"
#include "allocation.h"
#include "displayList.h"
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
#include "glyphRing.h"
#include "orthography.h"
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
#include <freetype/internal/ftobjs.h>   // ft_glyphslot_free_bitmap, as FreeType is built with the firmware
#include <freetype/internal/ftobjs.h>    // a slot's glyph loader, and a face's name table (trimFace)
#include <freetype/internal/ftgloadr.h>
#include <freetype/internal/sfnt.h>
#include <freetype/internal/tttypes.h>
#include <algorithm>
#include <list>
#include <string>
#include <unordered_map>
#include <sys/stat.h>

#include <hb.h>
#include <hb-ot.h>
#include <hb-diptyx.h>

static const char *TAG = "outlineFont";

// FreeType's allocations go to PSRAM, keeping faces and the bytecode interpreter out of
// the scarce internal RAM. Through Memory, so that when PSRAM is short the open book's
// cached chapters and pictures give way, as they do for operator new: a large font's
// tables (Noto Sans CJK JP's regular and bold take about 1 MB) otherwise failed to load
// while the caches held the room.
// TEMPORARY: on the X3, the heap FreeType holds, for the console's "faces".
#ifdef HAVE_TLSF
#include "tlsfHeap.h"   // TEMPORARY: the simulator's heap, for "faces"
#endif
static long freetypeBytes = 0;
static void counted(void *block, int sign)
{
    if (size_t size = Memory::Region::usable(block)) {
        freetypeBytes += sign * (long)size;
        return;
    }
#if defined(DIPTYX_X3_HARDWARE)
    if (block) freetypeBytes += sign * (long)heap_caps_get_allocated_size(block);
#elif defined(HAVE_TLSF)
    if (block && tlsfHeapOwns(block)) freetypeBytes += sign * (long)tlsfHeapUsable(block);
#else
    (void)block, (void)sign;
#endif
}

// FreeType's blocks, from a pool of their own (Memory::faces) where there is one: a face's
// tables are kept while it is open, and among them its glyph loader's and streams' work comes
// and goes with every glyph, so set among the layout's blocks they broke the heap up, and
// among the caches' they held the caches' pages.
static void *psramAlloc(FT_Memory, long size)
{
    void *block = Memory::faces.allocate(size);
    // Where its pool refuses, the heap only where it may be used (Memory::heapAllowed): a
    // face's block taken there outlived its mode's pool, pinning its pages.
    if (!block && Memory::heapAllowed()) block = Memory::allocate(size, MALLOC_CAP_CONTENT);
    if (!block && Memory::heapAllowed()) block = Memory::allocate(size);
    counted(block, 1);
    return block;
}
static void psramFree(FT_Memory, void *block)
{
    counted(block, -1);
    if (!Memory::Region::give(block)) free(block);
}
static void *psramRealloc(FT_Memory memory, long currentSize, long newSize, void *block)
{
    // A new block (FreeType reallocates null to allocate): from its pool, as psramAlloc.
    if (!block) return psramAlloc(memory, newSize);
    counted(block, -1);
    void *moved;
    // A block of the pages is resized within its pool; one of the heap grows there only where
    // the heap may be used.
    if (!Memory::Region::resize(block, newSize, moved)) {
        moved = nullptr;
        if (Memory::heapAllowed()) {
            moved = heap_caps_realloc(block, newSize, MALLOC_CAP_CONTENT);
            if (!moved) moved = Memory::reallocate(block, newSize);
        } else {
            // And where it may not, a block that is in the heap (it was grown once when its
            // pool had no room, and moved there) is brought back to the pool to grow: left
            // in the heap it could never grow again while drawing, and every glyph that
            // needed it to was short of memory whatever the pool then had free.
            counted(block, 1);
            moved = psramAlloc(memory, newSize);
            if (!moved) return nullptr;
            memcpy(moved, block, (size_t)std::min(currentSize, newSize));
            psramFree(memory, block);
            return moved;
        }
    }
    counted(moved ? moved : block, 1);
    return moved;
}

// A glyph's bitmap, from the kept region where there is one, freed with memoryFree.
static uint8_t *glyphBits(size_t bytes)
{
    if (void *bits = Memory::kept.allocate(bytes)) return static_cast<uint8_t *>(bits);
    return Memory::heapAllowed() ? static_cast<uint8_t *>(heap_caps_malloc(bytes, MALLOC_CAP_CONTENT)) : nullptr;
}

// FreeType's library and its modules, made by a mode's first face and freed as it ends
// (OutlineFont::endMode).
static FT_Library ftLibrary = nullptr;

static FT_Library library()
{
    static FT_MemoryRec_ memory = { nullptr, psramAlloc, psramFree, psramRealloc };
    if (ftLibrary) return ftLibrary;
    if (FT_Error error = FT_New_Library(&memory, &ftLibrary))
    {
        ESP_LOGE(TAG, "FreeType failed to start");
        ftLibrary = nullptr;
        // For want of memory, a shortage, as a face's opening is (opening, below).
        if (error == FT_Err_Out_Of_Memory) throw std::bad_alloc();
        return nullptr;
    }
    FT_Add_Default_Modules(ftLibrary);
    FT_Set_Default_Properties(ftLibrary);
    // Select engines that apply all of a font's hints for monochrome output: the classic
    // v35 TrueType interpreter, and FreeType's own CFF and Type 1 engines. Adobe's engines
    // fit only vertical positions and leave stem widths to the pixel grid.
    FT_UInt interpreter = TT_INTERPRETER_VERSION_35;
    FT_Property_Set(ftLibrary, "truetype", "interpreter-version", &interpreter);
    if (BOARD_FONT_FORMATS) {
        FT_UInt engine = FT_HINTING_FREETYPE;
        FT_Property_Set(ftLibrary, "cff", "hinting-engine", &engine);
        FT_Property_Set(ftLibrary, "type1", "hinting-engine", &engine);
    }
    return ftLibrary;
}

// A face or a size opened: FreeType's call made, and made once more after what gives way has
// when it found no memory. A face that cannot be opened for want of memory is not a font
// that is missing: its caller cleans up and throws the shortage (shortOf), so the page is
// laid out again, where returning false had text set in another face: with the faces' pool
// at one page, every book's spreads were drawn otherwise, and their page counts changed.
// And once more with every other font's face put to sleep (OutlineFont::sleepOthers): the
// faces a book has open at once are more than the faces' pool holds (2 KB each, eight and
// more in As You Wish and Gut, in two pages), and one that is not drawing is opened again
// when it next is.
template <typename Call>
static FT_Error opening(const OutlineFont *self, Call call)
{
    FT_Error error = call();
    if (error == FT_Err_Out_Of_Memory && Memory::release()) error = call();
    if (error == FT_Err_Out_Of_Memory && OutlineFont::sleepOthers(self)) error = call();
    return error;
}
static void shortOf(FT_Error error)
{
    if (error == FT_Err_Out_Of_Memory) throw std::bad_alloc();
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

OutlineFont *OutlineFont::first = nullptr;

// The sizes added to shared faces that are kept as FreeType's sizes at once (0, all). A
// size's hinting state, about 4 KB, was the size's to hold, and a book's text, its italics,
// headings, small capitals, superscripts, and the status line each had one, so without PSRAM
// only three sizes were kept, the others' made again as they were next drawn with: a size's
// record freed and allocated, 236 bytes of FreeType's pool, 21,000 times in reading five
// books. The state is now in FreeType's own hint slots, which only the sizes hinted last hold
// (its ttobjs.h), and a size's record is all a size keeps. But every size kept, the records
// gathered through a long book until the faces' pool was full of them, and a size or a face
// then could not be opened (Gut, As You Wish): eight are kept, 2 KB, more than a page of
// text draws with, so sizes are remade only as the book moves on to others.
static const int LIVE_SIZES = BOARD_PSRAM ? 0 : 8;
static uint32_t sizeClock = 0;
// Without PSRAM every font's rendered glyphs are in the glyph ring (glyphRing.h), found by a
// serial number each font takes anew whenever its glyphs change.
static const bool RINGED = !BOARD_PSRAM;
static uint32_t glyphSerials = 0;
static CacheStats::Counter liveSizeStats("sizes' hinting kept");

OutlineFont::OutlineFont()
{
    glyphSerial = ++glyphSerials;
    next = first;
    if (first) first->previous = this;
    first = this;
}

OutlineFont::~OutlineFont()
{
    close();
    if (previous) previous->next = next;
    else first = next;
    if (next) next->previous = previous;
}

void OutlineFont::report()
{
    int fonts = 0, faces = 0;
    size_t glyphBytes = 0;
    for (OutlineFont *f = first; f; f = f->next) {
        if (!f->face) continue;
        fonts++;
        bool firstOfFace = true;
        for (OutlineFont *g = first; g != f; g = g->next) firstOfFace &= g->face != f->face;
        faces += firstOfFace;
        size_t bytes = 0;
        for (const auto &entry : f->cache) bytes += (size_t)entry.second.rows * entry.second.pitch;
        glyphBytes += bytes;
        printf("faces: %p face %p%s %s %s, %d px%s, %s, %u glyphs %u bytes%s\n", (void *)f, (void *)f->face,
               firstOfFace ? "" : " (shared)", f->face->family_name ? f->face->family_name : "?",
               f->face->style_name ? f->face->style_name : "?", f->pixels, f->ownSize ? " (own size)" : "",
               !f->streamPath.empty() ? f->streamPath.c_str() : f->data ? "in memory" : "file", (unsigned)f->cache.size(),
               (unsigned)bytes, f->hbFont ? ", shaped" : "");
    }
    printf("faces: %d fonts open on %d FreeType faces, %u bytes of glyphs; FreeType holds %ld bytes\n", fonts, faces,
           (unsigned)glyphBytes, freetypeBytes);
}

// A face of a font collection (.ttc, .otc) is named by its file and its index: FILE#N.
static std::string faceFile(const std::string &path, int &index)
{
    index = 0;
    size_t hash = path.rfind('#');
    if (hash == std::string::npos || hash + 1 >= path.size()) return path;
    for (size_t i = hash + 1; i < path.size(); i++)
        if (!isdigit((unsigned char)path[i])) return path;
    index = atoi(path.c_str() + hash + 1);
    return path.substr(0, hash);
}

int OutlineFont::faceCount(const std::string &path)
{
    FT_Face probe;
    if (!library() || FT_New_Face(library(), path.c_str(), -1, &probe) != 0) return 0;
    int count = probe->num_faces;
    FT_Done_Face(probe);
    return count;
}

// Another font open on the same source (the same data in memory, or the same file and face),
// whose FreeType face a font opening it shares (openShared) rather than parsing the font's
// tables again: the book, the menus, the status line, and the icons each opened their own,
// a face for every size of the icons.
const OutlineFont *OutlineFont::openOn(const uint8_t *source, const std::string &path) const
{
    for (const OutlineFont *f = first; f; f = f->next)
        if (f != this && f->face && ((source && f->data == source) ||
                                     (!path.empty() && (std::string_view(f->streamPath) == path || std::string_view(f->filePath) == path))))
            return f;
    return nullptr;
}

// Without PSRAM, what a face keeps only to save work, given up to be done again: its name
// table, read for its family and style names as it opens and not again (FreeType's
// PostScript name and FT_Get_Sfnt_Name would read it, which nothing here asks for); about
// 370 bytes a face.
static void trimFace(FT_Face face)
{
    if (BOARD_PSRAM || !FT_IS_SFNT(face)) return;
    TT_Face tt = reinterpret_cast<TT_Face>(face);
    if (auto *sfnt = static_cast<SFNT_Service>(tt->sfnt); sfnt && sfnt->free_name) {
        sfnt->free_name(tt);
        tt->num_names = 0;
    }
}

// And a glyph slot's loader, whose arrays grow to the face's largest glyph and stayed so,
// 1 KB a face, though one glyph is loaded at a time: freed after each glyph, made again by
// the next, in the kept region (Memory::kept).
static void releaseLoader(FT_Face face)
{
    if (BOARD_PSRAM || !face->glyph || !face->glyph->internal || !face->glyph->internal->loader) return;
    FT_GlyphLoader_Reset(face->glyph->internal->loader);
    face->glyph->outline = FT_Outline();
}

bool OutlineFont::openFile(const std::string &path)
{
    close();
    if (!library()) return false;
    if (const OutlineFont *open = openOn(nullptr, path)) return openShared(*open);
    int index;
    std::string file = faceFile(path, index);
    FT_Error error = opening(this, [&] { return FT_New_Face(library(), file.c_str(), index, &face); });
    if (error) face = nullptr;
    shortOf(error);
    if (!error) {
        size = face->size;
        filePath.assign(path.data(), path.size());
        reserveCodes();
        trimFace(face);
        return ownFirstSize();
    }
    ESP_LOGE(TAG, "Could not open %s", path.c_str());
    face = nullptr;
    return false;
}

bool OutlineFont::openMemory(const uint8_t *data, size_t size)
{
    close();
    if (!library()) return false;
    if (const OutlineFont *open = openOn(data, std::string())) return openShared(*open);
    FT_Error error = opening(this, [&] { return FT_New_Memory_Face(library(), data, size, 0, &face); });
    if (error) face = nullptr;
    shortOf(error);
    if (!error)
    {
        this->data = data;
        dataSize = size;
        this->size = face->size;
        reserveCodes();
        trimFace(face);
        return ownFirstSize();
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
    uint64_t file;   // the file's key in the block cache: its path and size, hashed
};

// Streamed fonts' file blocks, the most recently read kept in a fixed table. FreeType reads a
// glyph's metrics from hmtx each time it loads the glyph (tt_face_get_metrics), then its
// outline from glyf: through one 128-byte stdio buffer, each read threw the other's bytes
// away, so every glyph cost the card two or three reads, of the same hmtx sectors again and
// again (2026-12-19: 1,664 card reads of VeraSe.ttf in opening two books). Blocks are read
// whole, aligned, a card command each; reads larger than two blocks (whole tables) go
// straight to the file, so they do not push out what is reused.
static const size_t FONT_BLOCK = 1024;
struct FontBlock {
    uint64_t file = 0;
    uint32_t block = 0;
    uint32_t length = 0;   // 0: nothing kept
    unsigned char data[FONT_BLOCK];
};
// 64 blocks, 65 KB: in a trace of two books opened and read and the menus, 64 blocks of 1 KB
// left 230 of 1,679 card reads, 32 left 281, and 128 left 174. A board without the card's
// fonts reads none from it: 4 blocks. So has a board without PSRAM, whatever fonts it reads:
// it cannot give 65 KB, and asked for it had no blocks at all, every read of a font then
// going through stdio's 128-byte buffer (2026-12-29, the X3's simulator given books' fonts:
// 80 card reads a glyph for C059 Roman's 855 glyphs, a CFF font, and 148 for DejaVu Serif
// Italic's 275; with 4 blocks 17 and 16, with 8 12 and 7, with 16 7 and 2, with 32 4 and 1).
static const unsigned FONT_BLOCK_BITS = BOARD_CARD_FONTS && BOARD_PSRAM ? 6 : 2;
static FixedCache<FontBlock, FONT_BLOCK_BITS> fontBlocks;
static CacheStats::Counter fontBlockStats("font blocks", sizeof(FontBlock) << FONT_BLOCK_BITS);

// Held while a block is filled and copied from (streamReadBody).
static Memory::Hold fontBlocksHold;

static bool releaseFontBlocks()
{
    if (fontBlocksHold.held() || !fontBlocks.allocated()) return false;
    fontBlocks.release();
    return true;
}

static uint64_t fileKey(const std::string &path, uint64_t size)
{
    uint64_t h = 1469598103934665603ull;   // FNV-1a
    for (unsigned char c : path) h = (h ^ c) * 1099511628211ull;
    return (h ^ size) * 1099511628211ull | 1;   // never 0, which marks a slot empty
}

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

// A read straight from the file.
static unsigned long streamReadFile(StreamSource *source, unsigned long offset, unsigned char *buffer, unsigned long count)
{
    FILE *file = streamFile(source->path);
    if (!file || fseek(file, offset, SEEK_SET) != 0) return 0;
    return fread(buffer, 1, count, file);
}

// The block of the file kept, or read into the table; null if the table cannot be had.
static const FontBlock *streamBlock(StreamSource *source, uint32_t block)
{
    static bool registered = false;
    if (!registered) {
        Memory::onShortage(releaseFontBlocks);
        registered = true;
    }
    uint64_t key = source->file * 31 + block;
    FontBlock *b = fontBlocks.find(key);
    if (b && b->length && b->file == source->file && b->block == block) {
        fontBlockStats.hit();
        return b;
    }
    b = fontBlocks.claim(key);
    if (!b) return nullptr;
    b->file = source->file;
    b->block = block;
    b->length = streamReadFile(source, (unsigned long)block * FONT_BLOCK, b->data, FONT_BLOCK);
    fontBlockStats.miss(b->length);
    return b;
}

static unsigned long streamReadBody(FT_Stream stream, unsigned long offset, unsigned char *buffer, unsigned long count)
{
    ProfileSpan span(PROFILE_FONT_READ);
    StreamSource *source = static_cast<StreamSource *>(stream->descriptor.pointer);
    // A count of 0 is a seek, which FreeType checks against the stream's size itself.
    if (!count) return offset <= stream->size ? 0 : 1;
    // Without a budget ("cache budget font blocks 0", for measuring), every read goes to the file.
    if (count > 2 * FONT_BLOCK || !fontBlockStats.budget) return streamReadFile(source, offset, buffer, count);
    // The table kept while a block is filled and copied from: a miss's fopen may allocate,
    // and its releaser would free the block being read into.
    Memory::Hold::Guard reading(fontBlocksHold);
    unsigned long done = 0;
    while (done < count) {
        unsigned long at = offset + done;
        const FontBlock *b = streamBlock(source, at / FONT_BLOCK);
        if (!b) return done + streamReadFile(source, at, buffer + done, count - done);
        size_t within = at % FONT_BLOCK;
        if (within >= b->length) break;   // the file's end
        size_t take = std::min<size_t>(count - done, b->length - within);
        memcpy(buffer + done, b->data + within, take);
        done += take;
    }
    return done;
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
    if (const OutlineFont *open = openOn(nullptr, path)) return openShared(*open);
    int index;
    std::string file = faceFile(path, index);
    struct stat st;
    if (stat(file.c_str(), &st) != 0) {
        ESP_LOGE(TAG, "Could not open %s", path.c_str());
        return false;
    }
    StreamSource *source = new StreamSource();
    source->path = file;
    source->file = fileKey(file, st.st_size);
    source->rec.size = st.st_size;
    source->rec.descriptor.pointer = source;
    source->rec.read = streamRead;
    source->rec.close = streamClose;
    FT_Open_Args args = {};
    args.flags = FT_OPEN_STREAM;
    args.stream = &source->rec;
    if (FT_Error error = opening(this, [&] { return FT_Open_Face(library(), &args, index, &face); })) {
        ESP_LOGE(TAG, "Could not open %s", path.c_str());
        face = nullptr;
        if (error == FT_Err_Out_Of_Memory) delete source;
        shortOf(error);
        delete source;
        return false;
    }
    size = face->size;
    stream = std::shared_ptr<void>(source, [](void *p) { delete static_cast<StreamSource *>(p); });
    streamPath.assign(path.data(), path.size());
    reserveCodes();
    trimFace(face);
    return ownFirstSize();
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
    if (FT_Error error = opening(this, [&] { return FT_New_Size(face, &size); })) {
        FT_Done_Face(face);
        face = nullptr;
        size = nullptr;
        shortOf(error);
        return false;
    }
    ownSize = true;
    sizeUsed = ++sizeClock;
    stream = source.stream;
    streamPath = source.streamPath;
    filePath = source.filePath;
    data = source.data;
    dataSize = source.dataSize;
    unitsEm = face->units_per_EM;
    glyphsInFace = face->num_glyphs;
    reserveCodes();
    limitLiveSizes();
    return true;
}

// Without PSRAM, a font's FreeType face (its record, table directory, glyph slot, and size,
// about 2 KB of the faces' pool) can be closed while the font stays what it was: asleep. It
// keeps its source, its size and metrics, and what it knows of its glyphs (those in the glyph
// ring are found and drawn without the face; their indexes and advances are in the code
// table), and the face is opened again when something of it is next needed (wake). So the
// faces open at once are those being drawn with, however many a book sets its pages in:
// when a face cannot be opened for want of memory, every other font's is put to sleep and the
// opening tried again (opening, above).
bool OutlineFont::sleep()
{
    if (BOARD_PSRAM || !face || !FT_IS_SCALABLE(face) || hbFont) return false;
    if (ownSize && size) FT_Done_Size(size);
    FT_Done_Face(face);   // a shared face closes when the last font on it sleeps
    face = nullptr;
    size = nullptr;
    stream.reset();
    asleep = true;
    return true;
}

bool OutlineFont::sleepOthers(const OutlineFont *keep)
{
    bool any = false;
    for (OutlineFont *f = first; f; f = f->next)
        if (f != keep && f->sleep()) any = true;
    return any;
}

// The face opened again as it was first opened, on the same source and at the same size.
// What the font knows of its glyphs is as it was: the ring's and the code table's serials
// are put back, which opening took anew.
void OutlineFont::wake()
{
    if (!asleep) return;
    const uint8_t *wasData = data;
    size_t wasDataSize = dataSize;
    std::string wasStream(streamPath.data(), streamPath.size()), wasFile(filePath.data(), filePath.size());
    int wasPixels = pixels;
    uint32_t wasGlyphs = glyphSerial;
#if !BOARD_PSRAM
    uint32_t wasCodes = codesSerial;
#endif
    // Asleep again, as it was, if the face cannot be opened (a shortage, thrown on).
    auto again = Memory::onUnwind([&] {
        close();
        data = wasData;
        dataSize = wasDataSize;
        streamPath.assign(wasStream.data(), wasStream.size());
        filePath.assign(wasFile.data(), wasFile.size());
        pixels = wasPixels;
        glyphSerial = wasGlyphs;
#if !BOARD_PSRAM
        codesSerial = wasCodes;
#endif
        asleep = true;
    });
    asleep = false;
    bool opened = wasData ? openMemory(wasData, wasDataSize) : !wasStream.empty() ? openStream(wasStream) : openFile(wasFile);
    if (!opened) {
        // Its file is gone: closed, as a font that could not be opened.
        ESP_LOGE(TAG, "A font asleep could not be opened again");
        return;
    }
    glyphSerial = wasGlyphs;
#if !BOARD_PSRAM
    codesSerial = wasCodes;
#endif
    if (size && face->size != size) FT_Activate_Size(size);
    if (wasPixels > 0 && FT_Set_Pixel_Sizes(face, 0, wasPixels) != 0) throw std::bad_alloc();
    pixels = wasPixels;
}

// A scalable face's first font takes the size FreeType made with the face as its own, as the
// fonts sharing the face own theirs (openShared), so its hinting state is among the live
// sizes, which give way as memory runs short (limitLiveSizes, releaseHinting) and are made
// again as they are next activated. Kept as the face's, nothing could let it go: the X3's
// faces pool filled with the faces' first sizes' hinting, and FreeType, refused, drew glyphs
// blank or unhinted.
bool OutlineFont::ownFirstSize()
{
    unitsEm = face->units_per_EM;
    glyphsInFace = face->num_glyphs;
    if (FT_IS_SCALABLE(face)) {
        ownSize = true;
        sizeUsed = ++sizeClock;
        limitLiveSizes();
    }
    return true;
}

// Make this font's size the face's current one, making it again if it was let go.
void OutlineFont::activate()
{
    wake();
    if (!face) return;
    if (ownSize && !size) {
        liveSizeStats.miss();
        remakeSize();
    } else if (ownSize) liveSizeStats.hit();
    if (size && face->size != size) FT_Activate_Size(size);
    if (ownSize) sizeUsed = ++sizeClock;
}

void OutlineFont::remakeSize()
{
    if (opening(this, [&] { return FT_New_Size(face, &size); }) != 0) {
        size = nullptr;
        throw std::bad_alloc();
    }
    FT_Activate_Size(size);
    if (pixels > 0 && FT_Set_Pixel_Sizes(face, 0, pixels) != 0) {
        FT_Done_Size(size);
        size = nullptr;
        throw std::bad_alloc();
    }
    sizeUsed = ++sizeClock;
    limitLiveSizes();
}

// Let go of the hinting state of the sizes used least recently past LIVE_SIZES, other than
// this font's.
void OutlineFont::limitLiveSizes()
{
    // As memory runs short the sizes not drawing are let go (releaseHinting): from the first
    // size any font owns. (It was told of only when a size was first made again, which with
    // more sizes kept came late or never, and a full pool then had nothing to give.)
    static bool registered = false;
    if (!registered) {
        Memory::onShortage(releaseHinting);
        registered = true;
    }
    if (!LIVE_SIZES) return;
    for (;;) {
        int live = 0;
        OutlineFont *oldest = nullptr;
        for (OutlineFont *f = first; f; f = f->next)
            if (f->ownSize && f->size && f->face && FT_IS_SCALABLE(f->face)) {
                live++;
                if (f != this && (!oldest || f->sizeUsed < oldest->sizeUsed)) oldest = f;
            }
        if (live <= LIVE_SIZES || !oldest) return;
        FT_Done_Size(oldest->size);
        oldest->size = nullptr;
    }
}

// As memory runs short, the hinting state of every size added to a shared face let go but
// the one activated last, which is drawing: each is made again as it is next activated
// (remakeSize), running its font's prep program again, so what is drawn does not change.
bool OutlineFont::releaseHinting()
{
    bool any = false;
    for (OutlineFont *f = first; f; f = f->next)
        if (f->ownSize && f->size && f->face && f->sizeUsed != sizeClock) {
            FT_Done_Size(f->size);
            f->size = nullptr;
            any = true;
        }
    return any;
}

bool OutlineFont::isScalable() const
{
    return asleep || (face && FT_IS_SCALABLE(face));   // only a scalable face sleeps
}

std::vector<int> OutlineFont::strikeSizes() const
{
    std::vector<int> sizes;
    for (int i = 0; face && i < face->num_fixed_sizes; i++) sizes.push_back((face->available_sizes[i].y_ppem + 32) >> 6);
    return sizes;
}

void OutlineFont::close()
{
    // A display list naming this face can no longer draw it again.
    if (face) DisplayList::forgetFace(this);
    clearCache();
    // Before the face, whose tables HarfBuzz's face reads through it.
    if (hbFont) hb_font_destroy(hbFont);
    hbFont = nullptr;
    hbPixels = 0;
    if (face) {
        // A shared face's own size may be current; another font's is then made current
        // when it is next used.
        if (ownSize && size) FT_Done_Size(size);   // none, when its hinting was let go
        FT_Done_Face(face); // a shared face closes when its last font does
    }
    face = nullptr;
    size = nullptr;
    ownSize = false;
    asleep = false;
    releaseCodes();
    stream.reset();
    streamPath.clear();
    filePath.clear();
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
// characters to the fallback's cache for as long as the device ran. Without PSRAM, the glyphs
// share the cache pool (cachePool.h), keeping at least 8 KB, about a page of Latin text.
static CacheStats::Counter glyphStats("glyphs", BOARD_PSRAM ? 1024 * 1024 : BOARD_CACHE_POOL), advanceStats("advances"),
    indexStats("glyph indexes");
static size_t glyphBytes, glyphCount;
static const size_t GLYPH_ENTRY_BYTES = 96;
static GlyphOrder glyphsUsed;   // most recently used first

static size_t glyphsHeld() { return glyphBytes + glyphCount * GLYPH_ENTRY_BYTES; }

// The glyphs in the cache pool: the least recently used of every font's, which give way for
// any member's addition. What they hold is brought up to date as they are trimmed and forgotten,
// as a glyph's bitmap is counted when it is rendered, after its entry is made.
static void syncGlyphs();
static struct GlyphMember : CachePool::Member {
    // Without PSRAM, its floor a part of the caches' pool (POOL_CAPS' kept).
    // (Without PSRAM the glyphs are in the glyph ring, and hold nothing of the pool.)
    GlyphMember() : CachePool::Member(glyphStats, 0) {}
    uint64_t oldest() override { return glyphsUsed.size() > 1 ? glyphsUsed.back().used : UINT64_MAX; }
    void evictOldest() override
    {
        UsedGlyph oldest = glyphsUsed.back();
        oldest.font->forget(oldest.key);
    }
} glyphMember;
static void syncGlyphs()
{
    size_t now = glyphsHeld();
    if (now > glyphMember.held) CachePool::added(glyphMember, now - glyphMember.held);
    else if (now < glyphMember.held) CachePool::removed(glyphMember, glyphMember.held - now);
}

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

#if BOARD_PSRAM
OutlineFont::CodeInfo *OutlineFont::findCode(int codepoint) { return codes.find((uint32_t)codepoint); }
OutlineFont::CodeInfo *OutlineFont::claimCode(int codepoint) { return codes.claim((uint32_t)codepoint); }
void OutlineFont::reserveCodes() { codes.reserve(); }
void OutlineFont::releaseCodes() { codes.release(); }
void OutlineFont::forgetAdvances() { codes.forEach([](CodeInfo &c) { c.known &= ~ADVANCE_KNOWN; }); }
#else
static uint32_t codesSerials = 0;
FixedCache<OutlineFont::CodeInfo, 8> &OutlineFont::sharedCodes()
{
    static FixedCache<CodeInfo, 8> codes;
    return codes;
}
OutlineFont::CodeInfo *OutlineFont::findCode(int codepoint)
{
    return codesSerial ? sharedCodes().find((uint64_t)codesSerial << 32 | (uint32_t)codepoint) : nullptr;
}
OutlineFont::CodeInfo *OutlineFont::claimCode(int codepoint)
{
    reserveCodes();
    return sharedCodes().claim((uint64_t)codesSerial << 32 | (uint32_t)codepoint);
}
void OutlineFont::reserveCodes()
{
    if (!codesSerial) codesSerial = ++codesSerials;
    sharedCodes().reserve();
}
void OutlineFont::releaseCodes() { codesSerial = 0; }
void OutlineFont::forgetAdvances() { codesSerial = ++codesSerials; }
#endif

// Without PSRAM the glyphs are in the glyph ring: its count and bytes, for the statistics.
static void ringHolds()
{
    size_t glyphs, bytes;
    GlyphRing::held(glyphs, bytes);
    glyphStats.holds(bytes, glyphs);
}

void OutlineFont::clearCache()
{
    if (RINGED) {
        // Its glyphs in the ring are found no more, and are overwritten in their turn.
        glyphSerial = ++glyphSerials;
        forgetAdvances();
        return;
    }
    if (!cache.empty()) glyphStats.dropped();
    for (auto &entry : cache) {
        if (entry.second.bits) glyphBytes -= (size_t)entry.second.pitch * entry.second.rows;
        memoryFree(entry.second.bits);
        glyphsUsed.erase(entry.second.used);
    }
    glyphCount -= cache.size();
    glyphStats.holds(glyphBytes, glyphCount);
    // Swapped, as clear keeps the buckets: a face kept as a member (the book font's) held them
    // past its glyphs, into the next mode.
    decltype(cache)().swap(cache);
    syncGlyphs();
    // The glyph indexes stay right at any size; the advances do not.
    forgetAdvances();
}

bool OutlineFont::setPixelSize(int size)
{
    if (!isOpen()) return false;
    if (size == pixels) return true;
    clearCache();
    activate();
    if (!face) return false;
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
    TT_OS2 *os2 = (TT_OS2 *)FT_Get_Sfnt_Table(face, FT_SFNT_OS2);
    if (os2 && os2->version >= 2 && os2->version != 0xFFFF && os2->sxHeight > 0 && face->units_per_EM > 0)
        xHeight = (os2->sxHeight * size + face->units_per_EM / 2) / face->units_per_EM;
    else xHeight = (size + 1) / 2;
    return true;
}

// A code point's glyph index, kept while the face is open (in codes, which a code point
// sharing its slot replaces), as text asks for the same characters again and again and the
// character map is searched afresh each time.
uint32_t OutlineFont::glyphIndex(int codepoint)
{
    CodeInfo *known = findCode(codepoint);
    if (known && (known->known & INDEX_KNOWN)) {
        indexStats.hit();
        return known->index;
    }
    indexStats.miss();
    wake();
    uint32_t index = face ? FT_Get_Char_Index(face, codepoint) : 0;
    if (CodeInfo *slot = claimCode(codepoint)) {
        slot->index = index;
        slot->known |= INDEX_KNOWN;
    }
    return index;
}

long OutlineFont::faceGlyphs() const
{
    return isOpen() ? glyphsInFace : 0;   // as the face said when it opened: it may be asleep
}

int OutlineFont::unitsPerEm() const
{
    return isOpen() ? unitsEm : 0;
}

int OutlineFont::capHeightUnits()
{
    wake();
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
    return isOpen() && glyphIndex(codepoint) != 0;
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
    if (!isOpen()) return 0;
    // A bitmap strike's advance comes with its glyph.
    if (!isScalable()) return glyph(codepoint).advance;
    CodeInfo *known = findCode(codepoint);
    if (known && (known->known & ADVANCE_KNOWN)) {
        advanceStats.hit();
        return known->advance;
    }
    advanceStats.miss();
    int pixels = outlineAdvance(codepoint);
    // outlineAdvance looked the glyph index up, so the slot is this code point's now.
    if (CodeInfo *slot = claimCode(codepoint)) {
        slot->advance = (int16_t)pixels;
        slot->known |= ADVANCE_KNOWN;
    }
    return pixels;
}

// The cache pool gives way only down to the glyphs' least share, 8 KB, and those glyphs were
// spread over every page of the kept pool: on the X3, the four pages Passenger to Frankfurt's
// glyphs held stayed held as it closed, and the next book's package found no page to be read in.
void OutlineFont::forgetGlyphs()
{
    if (RINGED) {
        GlyphRing::clear();
        ringHolds();
        return;
    }
    while (!glyphsUsed.empty()) {
        OutlineFont *font = glyphsUsed.back().font;
        font->clearCache();
        decltype(font->cache)().swap(font->cache);
    }
}

// A glyph let go: its bitmap, its place in the order of use, and its entry.
void OutlineFont::forget(int key)
{
    auto found = cache.find(key);
    if (found == cache.end()) return;
    Glyph &glyph = found->second;
    if (glyph.bits) glyphBytes -= (size_t)glyph.pitch * glyph.rows;
    memoryFree(glyph.bits);
    glyphsUsed.erase(glyph.used);
    cache.erase(found);
    glyphStats.holds(glyphBytes, --glyphCount);
    syncGlyphs();
}

// Before a glyph is made, the least recently used glyphs, of whatever font, give way until
// those kept fit their cap, and the cache pool's least recently used, of any member, until it
// fits its budget (cachePool.h); the last glyph used stays. Callers use each glyph before
// asking for the next, so the least recently used are none that a caller still holds.
void OutlineFont::trim(const OutlineFont *, int)
{
    if (RINGED) return;   // the ring makes its own room
    syncGlyphs();
    CachePool::makeRoom(glyphMember, 0);
}

const OutlineFont::Glyph &OutlineFont::glyph(int codepoint, bool gray)
{
    gray = gray && isScalable();
    int key = gray ? codepoint | (1 << 30) : codepoint;   // code points are below 2^21
    if (RINGED)
        if (Glyph *kept = GlyphRing::find(glyphSerial, key)) {
            glyphStats.hit();
            kept->bandFont = this;
            kept->bandKey = key;
            return *kept;
        }
    auto found = cache.find(key);
    if (found != cache.end()) {
        glyphStats.hit();
        glyphsUsed.splice(glyphsUsed.begin(), glyphsUsed, found->second.used);
        glyphsUsed.front().used = CachePool::tick();
        return found->second;
    }
    glyphStats.miss();
    int scaled = isScalable() ? advance(codepoint) : 0;
    return render(key, isOpen() ? glyphIndex(codepoint) : 0, gray, scaled, codepoint);
}

// A glyph by its index in the font, as shaping gives it, kept beside the code points' glyphs
// (its key marked GLYPH_ID_KEY).
const OutlineFont::Glyph &OutlineFont::glyphById(uint32_t index, bool gray)
{
    gray = gray && isScalable();
    int key = (int)(index | GLYPH_ID_KEY | (gray ? 1u << 30 : 0));
    if (RINGED)
        if (Glyph *kept = GlyphRing::find(glyphSerial, key)) {
            glyphStats.hit();
            kept->bandFont = this;
            kept->bandKey = key;
            return *kept;
        }
    auto found = cache.find(key);
    if (found != cache.end()) {
        glyphStats.hit();
        glyphsUsed.splice(glyphsUsed.begin(), glyphsUsed, found->second.used);
        glyphsUsed.front().used = CachePool::tick();
        return found->second;
    }
    glyphStats.miss();
    int scaled = 0;
    if (isScalable()) {
        FT_Fixed linear = 0;
        activate();
        if (face && FT_Get_Advance(face, index, FT_LOAD_NO_HINTING, &linear) == 0) scaled = (linear + 0x8000) >> 16;
    }
    return render(key, index, gray, scaled, -1);
}

// Without PSRAM, a glyph in four levels of ink is drawn by FreeType's rasterizer straight
// into its own bitmap here, two bits a pixel, a span of coverage at a time (the rasterizer's
// direct mode), where FT_Render_Glyph first made a bitmap of the coverage, a byte a pixel
// (5 KB for a letter 72 pixels to the em), in FreeType's pool for as long as it took to copy:
// the largest block FreeType asked for while a page was drawn, and with the pool full the
// glyph ran short. The pixels are those FT_Render_Glyph gives, to the nearest level: the same
// bitmap's place and size (ft_glyphslot_preset_bitmap), the same rasterizer, and for an
// outline whose contours overlap, the same drawing at four times the size, averaged.
static const bool DIRECT_GRAY = !BOARD_PSRAM;

namespace {

// A level of ink for a pixel's coverage, 0 to 255: the nearest of four.
inline int inkLevel(unsigned coverage) { return (coverage * 3 + 127) / 255; }

struct GrayTarget {
    uint8_t *bits;       // the glyph's rows held, two bits a pixel, the highest first
    int pitch, width, rows;
    int top, count;      // the rows held: count of them from top (all, or a band)
    // Drawn at OVERSAMPLE times the size: the coverage of the row of pixels being drawn,
    // summed over its samples, for the pixels from sumsFrom on.
    uint8_t *sums = nullptr;
    int sumsFrom = 0, sumsCount = 0;
};

// As ft_smooth_overlap_spans (FreeType's ftsmooth.c) averages them.
const int OVERSAMPLE = 4;

// The rasterizer's spans of one row, y counted up from the bitmap's bottom row. Called from C.
void graySpans(int y, int count, const FT_Span *spans, void *user) noexcept
{
    GrayTarget &target = *static_cast<GrayTarget *>(user);
    int row = target.rows - 1 - y - target.top;
    if (row < 0 || row >= target.count) return;
    uint8_t *line = target.bits + row * target.pitch;
    for (; count--; spans++) {
        int level = inkLevel(spans->coverage);
        if (!level) continue;
        int from = spans->x, to = spans->x + spans->len;
        if (from < 0) from = 0;
        if (to > target.width) to = target.width;
        for (int x = from; x < to; x++) line[x >> 2] |= level << (6 - 2 * (x & 3));
    }
}

void oversampledSpans(int, int count, const FT_Span *spans, void *user) noexcept
{
    GrayTarget &target = *static_cast<GrayTarget *>(user);
    for (; count--; spans++) {
        unsigned cover = (spans->coverage + OVERSAMPLE * OVERSAMPLE / 2) / (OVERSAMPLE * OVERSAMPLE);
        for (unsigned x = 0; x < spans->len; x++) {
            int i = (int)(((unsigned short)spans->x + x) / OVERSAMPLE) - target.sumsFrom;
            if (i < 0 || i >= target.sumsCount) continue;
            unsigned sum = target.sums[i] + cover;
            target.sums[i] = (uint8_t)(sum - (sum >> 8));
        }
    }
}

// The outline drawn within a box of the rasterizer's pixels. A row too intricate for the
// rasterizer's pool (which splits a box into bands of rows itself, down to one) is drawn in
// halves, left and right, each a whole number of steps wide (the samples of a pixel stay in
// one half); reset clears what a failed attempt left of a box before it is drawn again.
template <typename Reset>
FT_Error drawBox(FT_Library library, FT_Outline *outline, FT_Raster_Params &params, int x0, int y0, int x1, int y1, int step,
                 Reset reset)
{
    reset(x0, x1);
    params.clip_box.xMin = x0;
    params.clip_box.yMin = y0;
    params.clip_box.xMax = x1;
    params.clip_box.yMax = y1;
    FT_Error error = FT_Outline_Render(library, outline, &params);
    if (error != FT_Err_Raster_Overflow || x1 - x0 < 2 * step) return error;
    int middle = x0 + (x1 - x0) / step / 2 * step;
    error = drawBox(library, outline, params, x0, y0, middle, y1, step, reset);
    return error ? error : drawBox(library, outline, params, middle, y0, x1, y1, step, reset);
}

// An outline's points multiplied (or divided again) for drawing it oversampled: in the point
// store, as they are read; in arrays, as FreeType's own renderer does it.
void oversample(FT_Outline *outline, bool on)
{
#if FT_STORED_POINTS
    if (FT_OUTLINE_STORED(outline)) {
        ft_pstore_scale(on ? OVERSAMPLE : 1);
        return;
    }
#endif
    for (int i = 0; i < outline->n_points; i++) {
        FT_Vector &point = outline->points[i];
        if (on) point.x *= OVERSAMPLE, point.y *= OVERSAMPLE;
        else point.x /= OVERSAMPLE, point.y /= OVERSAMPLE;
    }
}

// The slot's outline drawn into bits (zeroed, pitch bytes a row), as FT_Render_Glyph would
// draw it into the bitmap ft_glyphslot_preset_bitmap described: count rows of it from top,
// the first of them at bits. FreeType's error.
FT_Error drawGray(FT_Library library, FT_GlyphSlot slot, uint8_t *bits, int pitch, int top, int count)
{
    FT_Outline *outline = &slot->outline;
    GrayTarget target;
    target.bits = bits;
    target.pitch = pitch;
    target.width = slot->bitmap.width;
    target.rows = slot->bitmap.rows;
    target.top = top;
    target.count = count;
    // The rasterizer's rows are counted up from the bitmap's bottom one.
    int yFrom = target.rows - (top + count), yTo = target.rows - top;
    // The outline moved so the bitmap's bottom left pixel is the rasterizer's first, and
    // moved back, as ft_smooth_render does.
    FT_Pos xShift = 64 * -slot->bitmap_left, yShift = 64 * (-slot->bitmap_top + target.rows);
    FT_Outline_Translate(outline, xShift, yShift);
    FT_Raster_Params params = {};
    params.flags = FT_RASTER_FLAG_AA | FT_RASTER_FLAG_DIRECT | FT_RASTER_FLAG_CLIP;
    params.user = &target;
    FT_Error error = 0;
    if (!(outline->flags & FT_OUTLINE_OVERLAP)) {
        // Each pixel has one span, so a box drawn again draws the same.
        params.gray_spans = graySpans;
        error = drawBox(library, outline, params, 0, yFrom, target.width, yTo, 1, [](int, int) {});
    } else {
        // A row of pixels at a time, some pixels of it at a time: OVERSAMPLE rows of
        // samples summed into a few bytes here, then set down as levels.
        uint8_t sums[128];
        target.sums = sums;
        params.gray_spans = oversampledSpans;
        oversample(outline, true);
        for (int y = yFrom; y < yTo && !error; y++)
            for (int from = 0; from < target.width && !error; from += (int)sizeof sums) {
                int to = std::min(target.width, from + (int)sizeof sums);
                target.sumsFrom = from;
                target.sumsCount = to - from;
                error = drawBox(library, outline, params, from * OVERSAMPLE, y * OVERSAMPLE, to * OVERSAMPLE,
                                (y + 1) * OVERSAMPLE, OVERSAMPLE, [&](int x0, int x1) {
                                    for (int x = x0 / OVERSAMPLE; x < x1 / OVERSAMPLE; x++) sums[x - from] = 0;
                                });
                uint8_t *line = bits + (target.rows - 1 - y - top) * pitch;
                for (int x = from; x < to && !error; x++) line[x >> 2] |= inkLevel(sums[x - from]) << (6 - 2 * (x & 3));
            }
        oversample(outline, false);
    }
    FT_Outline_Translate(outline, -xShift, -yShift);
    return error;
}

}   // namespace

// The glyph loaded into the face's slot, to be drawn: FreeType's error if it could not be.
// Memory running short is not a glyph's failing: what is kept only to save time gives way
// and the glyph is loaded again as it was asked for; failing still, it fails whole (a
// shortage, thrown), never drawn otherwise (unhinted), as what is drawn must not depend on
// memory. The spread is then laid out again once more is free (Device's shortage recovery).
int OutlineFont::loadToDraw(uint32_t index, int flags)
{
    auto load = [&](FT_Int32 how) {
        FT_Error error = FT_Load_Glyph(face, index, how);
        if (error == FT_Err_Out_Of_Memory && Memory::release()) {
            activate();
            error = FT_Load_Glyph(face, index, how);
        }
        // And with the other fonts' faces asleep, which are opened again when next drawn with.
        if (error == FT_Err_Out_Of_Memory && sleepOthers(this)) {
            activate();
            error = FT_Load_Glyph(face, index, how);
        }
        if (error == FT_Err_Out_Of_Memory) throw std::bad_alloc();
        return error;
    };
    FT_Error error = load(flags);
    if (!error) return 0;
    // A font whose hinting cannot run (its programs overrun the interpreter's stack,
    // which without PSRAM is no deeper than the font declares) has the glyph drawn
    // unhinted rather than not at all.
    if (load(flags | FT_LOAD_NO_HINTING) != 0) return error;
    static int said = 0;
    if (said++ < 4) ESP_LOGW(TAG, "%s: glyph %u drawn unhinted, its hinting failed: FreeType error %d", filePath.c_str(), index, error);
    return 0;
}

// A glyph kept a band of rows at a time (Glyph::rowBits) given the band row is in: loaded
// and hinted again as it was when first drawn, and those rows drawn into its bits.
void OutlineFont::band(const Glyph &glyph, int row)
{
    int top = row - row % glyph.bandRows;
    int rows = std::min<int>(glyph.bandRows, glyph.rows - top);
    int key = glyph.bandKey;
    uint32_t index = (uint32_t)key & GLYPH_ID_KEY ? (uint32_t)key & (GLYPH_ID_KEY - 1) : glyphIndex(key & ~(1 << 30));
    memset(glyph.bits, 0, (size_t)glyph.bandRows * glyph.pitch);
    activate();
    FT_Error error = face ? loadToDraw(index, FT_LOAD_TARGET_MONO) : FT_Err_Invalid_Face_Handle;
    FT_GlyphSlot slot = face ? face->glyph : nullptr;
    if (!error && (slot->format != FT_GLYPH_FORMAT_OUTLINE || ft_glyphslot_preset_bitmap(slot, FT_RENDER_MODE_NORMAL, nullptr)))
        error = FT_Err_Raster_Overflow;
    if (!error) error = drawGray(ftLibrary, slot, glyph.bits, glyph.pitch, top, rows);
#if FT_STORED_POINTS
    if (!error && ft_pstore_failed()) error = FT_Err_Out_Of_Memory;
#endif
    // A band that cannot be drawn now, when the glyph's first could: a shortage, so the
    // spread is laid out again, as no part of the glyph is to be left out.
    if (error) throw std::bad_alloc();
    glyph.bandTop = (uint16_t)top;
    GlyphRing::banded(glyph, top);
}

// Render glyph index into the cache under key; codepoint names it in a warning (-1 for one
// asked for by index).
const OutlineFont::Glyph &OutlineFont::render(int key, uint32_t index, bool gray, int scaled, int codepoint)
{
    // For the glyph ring, the glyph's metrics are gathered here, and it is set down in the
    // ring once its bitmap's size is known (keep, below): nothing is allocated for it.
    Glyph gathered;
    Glyph *made = &gathered;
    if (!RINGED) {
        trim(this, key);
        // Its place among the glyphs used, then its entry, each undone if the next is refused:
        // an entry made first, its place refused, was left with none, and the next use of the
        // glyph spliced the list through a null link, breaking the kept pool's blocks.
        glyphsUsed.push_front({this, key, CachePool::tick()});
        try {
            made = &cache[key];
        } catch (...) {
            glyphsUsed.pop_front();
            throw;
        }
        made->used = glyphsUsed.begin();
        glyphStats.holds(glyphBytes, ++glyphCount);
    }
    Glyph &glyph = *made;
    // A glyph left half made, as an allocation fails, is not kept.
    auto unmade = Memory::onUnwind([&] { forget(key); });
    // The glyph kept with room for bytes of bitmap, zeroed. With PSRAM, the map's entry, its
    // bits null if they could not be had; in the ring, the glyph there, as gathered.
    auto keep = [&](size_t bytes) -> Glyph & {
        if (!RINGED) {
            if (bytes) glyph.bits = glyphBits(bytes);
            if (glyph.bits) {
                memset(glyph.bits, 0, bytes);
                glyphBytes += bytes;
                glyphStats.holds(glyphBytes, glyphCount);
            }
            return glyph;
        }
        Glyph *kept = GlyphRing::add(glyphSerial, key, glyph, bytes);
        // Larger than the whole ring (a glyph not drawn from an outline in levels, which is
        // kept in bands: a bitmap font's, or one inked or not, neither large on this board).
        if (!kept) throw std::bad_alloc();
        kept->bandFont = this;
        kept->bandKey = key;
        ringHolds();
        return *kept;
    };
    wake();
    if (!face) {
        if (!RINGED) return glyph;
        static Glyph none;
        none = Glyph();
        return none;
    }
    ProfileSpan span(PROFILE_GLYPH);
    // The target mode lets FreeType choose the font's hints, or the auto-hinter for a
    // TrueType font without hinting instructions. Gray glyphs keep the same hints: the
    // outline hinted for black and white, rendered as coverage.
    activate();
    struct ReleasedLoader {
        FT_Face face;
        ~ReleasedLoader() { releaseLoader(face); }
    } released{face};
    // A glyph that cannot be loaded (its font's file unreadable for the moment, say) is not
    // kept, so it is tried again when next drawn: kept, it was blank, and of no width, until
    // the face was closed, and the font picker saved names drawn without it.
    auto failure = [&](FT_Error error) -> const Glyph & {
        if (codepoint >= 0)
            ESP_LOGW(TAG, "Glyph U+%04X of %s not loaded: FreeType error %d", codepoint,
                     face->family_name ? face->family_name : "?", error);
        else
            ESP_LOGW(TAG, "Glyph %u of %s not loaded: FreeType error %d", (unsigned)index,
                     face->family_name ? face->family_name : "?", error);
        forget(key);
        static Glyph failed;
        failed = Glyph();
        failed.advance = scaled;
        failed.failed = true;
        return failed;
    };
    FT_Int32 flags = gray ? FT_LOAD_TARGET_MONO : FT_LOAD_RENDER | FT_LOAD_TARGET_MONO;
    if (FT_Error error = loadToDraw(index, flags)) return failure(error);
    FT_GlyphSlot slot = face->glyph;
    if (gray && DIRECT_GRAY && slot->format == FT_GLYPH_FORMAT_OUTLINE) {
        // Drawn straight into its bitmap here (drawGray).
        if (ft_glyphslot_preset_bitmap(slot, FT_RENDER_MODE_NORMAL, nullptr)) return failure(FT_Err_Raster_Overflow);
        glyph.advance = scaled;
        glyph.left = slot->bitmap_left;
        glyph.top = slot->bitmap_top;
        glyph.width = slot->bitmap.width;
        glyph.rows = slot->bitmap.rows;
        glyph.depth = 2;
        glyph.pitch = (glyph.width + 3) / 4;
        size_t bytes = (size_t)glyph.pitch * glyph.rows;
        if (!bytes) glyph.width = glyph.rows = 0;
        if (RINGED && bytes > GlyphRing::WHOLE_MOST) {
            // Too large to keep whole: a band of its rows at a time (Glyph::rowBits). (A
            // glyph a row of which is too large is many times the page's width.)
            if ((size_t)glyph.pitch > GlyphRing::WHOLE_MOST) return failure(FT_Err_Raster_Overflow);
            glyph.bandRows = (uint16_t)(GlyphRing::WHOLE_MOST / glyph.pitch);
            bytes = (size_t)glyph.bandRows * glyph.pitch;
        }
        Glyph &kept = keep(bytes);
        if (!bytes) return kept;
        if (!kept.bits) throw std::bad_alloc();
        FT_Error error = drawGray(ftLibrary, slot, kept.bits, kept.pitch, 0, kept.bandRows ? kept.bandRows : kept.rows);
#if FT_STORED_POINTS
        // Points the card could not give back are no glyph to draw.
        if (!error && ft_pstore_failed()) error = FT_Err_Out_Of_Memory;
#endif
        if (error) {
            // Not kept half drawn.
            if (RINGED) GlyphRing::dropLast(), ringHolds();
            if (error == FT_Err_Out_Of_Memory) throw std::bad_alloc();
            return failure(error);
        }
        return kept;
    }
    if (gray) if (FT_Error error = FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL)) {
        if (error == FT_Err_Out_Of_Memory) throw std::bad_alloc();
        return failure(error);
    }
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
        if (RINGED && !bytes) glyph.width = glyph.rows = 0;
        Glyph &kept = keep(bytes);
        if (!kept.bits) {
            kept.width = kept.rows = 0;
            ft_glyphslot_free_bitmap(slot);
            return kept;
        }
        int stride = slot->bitmap.pitch > 0 ? slot->bitmap.pitch : -slot->bitmap.pitch;
        for (int r = 0; r < kept.rows; r++)
            for (int c = 0; c < kept.width; c++) {
                int level = (slot->bitmap.buffer[r * stride + c] * 3 + 127) / 255;
                kept.bits[r * kept.pitch + c / 4] |= level << (6 - 2 * (c & 3));
            }
        ft_glyphslot_free_bitmap(slot);   // copied: not kept in the slot until the next glyph
        return kept;
    }
    // A bitmap strike's advance is its own; an outline's is outlineAdvance's.
    glyph.advance = FT_IS_SCALABLE(face) ? scaled : (slot->advance.x + 32) >> 6;
    glyph.left = slot->bitmap_left;
    glyph.top = slot->bitmap_top;
    glyph.width = slot->bitmap.width;
    glyph.rows = slot->bitmap.rows;
    glyph.pitch = slot->bitmap.pitch > 0 ? slot->bitmap.pitch : -slot->bitmap.pitch;
    size_t bytes = (size_t)glyph.pitch * glyph.rows;
    if (RINGED) {
        // Set down in the ring with its bitmap, if it has one of the kind kept.
        bool inked = bytes && slot->bitmap.pixel_mode == FT_PIXEL_MODE_MONO;
        if (!inked) glyph.width = glyph.rows = 0, bytes = 0;
        Glyph &kept = keep(bytes);
        if (inked) memcpy(kept.bits, slot->bitmap.buffer, bytes);
        ft_glyphslot_free_bitmap(slot);
        return kept;
    }
    if (bytes && slot->bitmap.pixel_mode == FT_PIXEL_MODE_MONO)
    {
        glyph.bits = glyphBits(bytes);
        if (glyph.bits) {
            memcpy(glyph.bits, slot->bitmap.buffer, bytes);
            glyphBytes += bytes;
            glyphStats.holds(glyphBytes, glyphCount);
        }
    }
    if (!glyph.bits) glyph.width = glyph.rows = 0;
    // Copied, the slot's bitmap is let go rather than kept until the face's next glyph: each
    // face's held its last, 6 KB of FreeType's pool for a book's four faces.
    ft_glyphslot_free_bitmap(slot);
    return glyph;
}

// HarfBuzz reads a face's tables through FreeType, which streams them from the card as it
// streams glyphs: each table HarfBuzz asks for (cmap, GDEF, GSUB, GPOS, hmtx) read whole into
// memory once and released with the face.
static hb_blob_t *referenceTable(hb_face_t *, hb_tag_t tag, void *data)
{
    if (!tag) return nullptr; // the whole font file, which shaping never needs
    FT_Face face = static_cast<FT_Face>(data);
    FT_ULong length = 0;
    if (FT_Load_Sfnt_Table(face, tag, 0, nullptr, &length) != 0 || !length) return nullptr;
    void *bytes = memoryKeptAllocate(length);   // HarfBuzz keeps the table as long as the face
    if (!bytes) return nullptr;
    if (FT_Load_Sfnt_Table(face, tag, 0, static_cast<FT_Byte *>(bytes), &length) != 0) {
        memoryFree(bytes);
        return nullptr;
    }
    return hb_blob_create(static_cast<const char *>(bytes), length, HB_MEMORY_MODE_WRITABLE, bytes, memoryFree);
}

// A FreeType face's HarfBuzz face, made when first needed and kept in the face's generic
// field, so that every size of a shared face (openShared) uses one, destroyed with the face.
static hb_face_t *harfbuzzFace(FT_Face face)
{
    if (!face->generic.data) {
        hb_face_t *made = hb_face_create_for_tables(referenceTable, face, nullptr);
        if (!made || made == hb_face_get_empty()) return nullptr;
        hb_face_set_upem(made, face->units_per_EM);
        hb_face_set_glyph_count(made, face->num_glyphs);
        face->generic.data = made;
        face->generic.finalizer = [](void *object) {
            hb_face_destroy(static_cast<hb_face_t *>(static_cast<FT_Face>(object)->generic.data));
        };
    }
    return static_cast<hb_face_t *>(face->generic.data);
}

// HarfBuzz's font over this face, at its pixel size in 26.6 units. HarfBuzz's own OpenType
// functions read the advances from hmtx, unhinted, as text is measured (outlineAdvance), so a
// shaped word is as wide as its characters would have been, but for the shaping.
hb_font_t *OutlineFont::harfbuzzFont()
{
    if (!face || !FT_IS_SCALABLE(face) || !pixels) return nullptr;
    if (hbFont && hbPixels == pixels) return hbFont;
    if (!hbFont) {
        hb_face_t *hbFace = harfbuzzFace(face);
        if (!hbFace) return nullptr;
        hbFont = hb_font_create(hbFace);
        if (hbFont == hb_font_get_empty()) {
            hbFont = nullptr;
            return nullptr;
        }
        static uint32_t serials = 0;
        hbSerial = ++serials;
    }
    hb_font_set_scale(hbFont, pixels * 64, pixels * 64);
    hb_font_set_ppem(hbFont, pixels, pixels);
    hbPixels = pixels;
    return hbFont;
}

static_assert(sizeof(int) == sizeof(hb_codepoint_t), "text is shaped from its code points in place");

// Shaped words, kept: each page is laid out more than once (counted, drawn, its neighbor
// prerendered), and running text repeats its words, so most shaping was done before. Keyed
// by the HarfBuzz font (its serial), its size, the script, direction, and language, and the
// text.
//
// They are kept in one block, allocated when the first word is kept and freed whole when the
// book changes (FontHandler::useBook) or memory runs short: an index of slots, then two
// halves holding the words one after another, each a header, its key, and its glyphs. Words
// fill one half; when it is full, the other is emptied and filled, and the index is made
// again from the half kept, so the words shaped most recently stay. A map with a list in
// order of use allocated several small blocks for every word, 7,700 of them for an Urdu
// book, which stayed in the middle of the heap, holding the space around them apart, until
// another book's words displaced them one by one.
static const size_t SHAPED_BUDGET = BOARD_PSRAM ? 512 * 1024 : 8 * 1024;
static CacheStats::Counter shapedStats("shaped words", SHAPED_BUDGET);
namespace {
struct ShapedHeader {
    uint32_t hash, keyBytes, count;
};
// A power of two; at most three quarters are used. Without PSRAM, an eighth of the block.
const size_t SHAPED_SLOTS = BOARD_PSRAM ? 4096 : 256;
const size_t SHAPED_HALF = (SHAPED_BUDGET - SHAPED_SLOTS * sizeof(uint32_t)) / 2;
uint8_t *shapedBlock = nullptr;   // the index, then the two halves
uint32_t *shapedIndex = nullptr;  // each slot a word's offset from shapedWords plus 1, or 0
uint8_t *shapedWords = nullptr;
int shapedHalf = 0;               // the half being filled
hb_buffer_t *shapingBuffer = nullptr;   // shapes every word missed, until the mode ends
size_t shapedUsed[2] = {0, 0};    // bytes used in each half
size_t shapedCount[2] = {0, 0};   // words in each half

size_t shapedRecordBytes(uint32_t keyBytes, uint32_t count)
{
    return sizeof(ShapedHeader) + ((keyBytes + 3) & ~3u) + count * sizeof(OutlineFont::Shaped);
}

uint32_t shapedHash(const std::string &key)
{
    uint32_t h = 2166136261u; // FNV-1a
    for (unsigned char c : key) h = (h ^ c) * 16777619u;
    return h;
}

// Whether the half being filled has room for a word of bytes: each half holds at most three
// eighths of the index's slots, so the index stays at most three quarters full.
bool shapedRoom(size_t bytes)
{
    return shapedUsed[shapedHalf] + bytes <= SHAPED_HALF && shapedCount[shapedHalf] < SHAPED_SLOTS * 3 / 8;
}

void shapedAdd(uint32_t offset)
{
    const ShapedHeader *h = reinterpret_cast<const ShapedHeader *>(shapedWords + offset);
    size_t i = h->hash & (SHAPED_SLOTS - 1);
    while (shapedIndex[i]) i = (i + 1) & (SHAPED_SLOTS - 1);
    shapedIndex[i] = offset + 1;
}

// Empty the half not being filled and fill it from now on, keeping the other's words.
void shapedSwitch()
{
    int keep = shapedHalf;
    shapedHalf ^= 1;
    shapedUsed[shapedHalf] = shapedCount[shapedHalf] = 0;
    memset(shapedIndex, 0, SHAPED_SLOTS * sizeof(uint32_t));
    size_t base = keep * SHAPED_HALF;
    for (size_t at = 0; at < shapedUsed[keep];) {
        const ShapedHeader *h = reinterpret_cast<const ShapedHeader *>(shapedWords + base + at);
        shapedAdd(base + at);
        at += shapedRecordBytes(h->keyBytes, h->count);
    }
    shapedStats.evicted();
}

// Held while a word is copied out of the block (OutlineFont::shape).
Memory::Hold shapedHold;

bool releaseShapedWords()
{
    if (shapedHold.held() || !shapedBlock) return false;
    shapedStats.dropped();
    free(shapedBlock);
    shapedBlock = shapedWords = nullptr;
    shapedIndex = nullptr;
    shapedHalf = 0;
    shapedUsed[0] = shapedUsed[1] = shapedCount[0] = shapedCount[1] = 0;
    shapedStats.holds(0, 0);
    return true;
}
} // namespace

void OutlineFont::releaseShaped()
{
    releaseShapedWords();
}

void OutlineFont::endMode()
{
    if (shapingBuffer) {
        hb_buffer_destroy(shapingBuffer);
        shapingBuffer = nullptr;
    }
    hb_diptyx_free_statics();
    // A font still open would be closed under its owner: the library stays, and the change
    // of mode's report names the face's blocks.
    for (OutlineFont *f = first; f; f = f->next)
        if (f->face) return;
    if (ftLibrary) {
        FT_Done_Library(ftLibrary);
        ftLibrary = nullptr;
    }
}

bool OutlineFont::shape(const std::vector<int> &text, int contextFrom, int contextTo, int from, int to, uint32_t script,
                        bool rightToLeft, const char *language, std::vector<Shaped> &glyphs)
{
    ProfileSpan span(PROFILE_SHAPE);
    glyphs.clear();
    hb_font_t *font = harfbuzzFont();
    if (!font) return false;
    static bool registered = false;
    if (!registered) {
        Memory::onShortage(releaseShapedWords);
        registered = true;
    }
    std::string key;
    key.reserve(24 + (contextTo - contextFrom) * 4);
    uint32_t head[6] = {hbSerial, (uint32_t)hbPixels, script, rightToLeft, (uint32_t)(from - contextFrom),
                        (uint32_t)(to - contextFrom)};
    key.append(reinterpret_cast<const char *>(head), sizeof head);
    key.append(language ? language : "");
    key.push_back('\0');
    key.append(reinterpret_cast<const char *>(text.data() + contextFrom), (contextTo - contextFrom) * sizeof(int));
    uint32_t hash = shapedHash(key);
    if (shapedIndex) {
        for (size_t i = hash & (SHAPED_SLOTS - 1); shapedIndex[i]; i = (i + 1) & (SHAPED_SLOTS - 1)) {
            const uint8_t *at = shapedWords + shapedIndex[i] - 1;
            const ShapedHeader *h = reinterpret_cast<const ShapedHeader *>(at);
            const uint8_t *keyAt = at + sizeof(ShapedHeader);
            if (h->hash != hash || h->keyBytes != key.size() || memcmp(keyAt, key.data(), key.size()) != 0) continue;
            shapedStats.hit();
            const Shaped *kept = reinterpret_cast<const Shaped *>(keyAt + ((h->keyBytes + 3) & ~3u));
            // The words are not given up while one is copied out of them and moved: should
            // the copy's allocation run short, releaseShapedWords would free the block it
            // reads from.
            Memory::Hold::Guard copying(shapedHold);
            glyphs.assign(kept, kept + h->count);
            // A word found in the half to be emptied next is copied into the half being
            // filled, so the words in use stay as the halves turn over.
            size_t offset = shapedIndex[i] - 1, bytes = shapedRecordBytes(h->keyBytes, h->count);
            if (offset / SHAPED_HALF != (size_t)shapedHalf && shapedRoom(bytes)) {
                size_t moved = shapedHalf * SHAPED_HALF + shapedUsed[shapedHalf];
                memcpy(shapedWords + moved, at, bytes);
                shapedIndex[i] = moved + 1;
                shapedUsed[shapedHalf] += bytes;
                shapedCount[shapedHalf]++;
            }
            return true;
        }
    }
    shapedStats.miss();
    // One buffer serves every run, as only the main task lays out text.
    if (!shapingBuffer) shapingBuffer = hb_buffer_create();
    hb_buffer_t *buffer = shapingBuffer;
    hb_buffer_clear_contents(buffer);
    hb_buffer_add_codepoints(buffer, reinterpret_cast<const hb_codepoint_t *>(text.data() + contextFrom),
                             contextTo - contextFrom, from - contextFrom, to - from);
    hb_buffer_set_direction(buffer, rightToLeft ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
    hb_buffer_set_script(buffer, (hb_script_t)script);
    hb_buffer_set_language(buffer, language && *language ? hb_language_from_string(language, -1) : HB_LANGUAGE_INVALID);
    activate();
    hb_shape(font, buffer, nullptr, 0);
    if (!hb_buffer_allocation_successful(buffer)) return false;
    unsigned count = 0;
    const hb_glyph_info_t *info = hb_buffer_get_glyph_infos(buffer, &count);
    const hb_glyph_position_t *position = hb_buffer_get_glyph_positions(buffer, nullptr);
    glyphs.reserve(count);
    for (unsigned i = 0; i < count; i++)
        glyphs.push_back({info[i].codepoint, info[i].cluster, position[i].x_advance, position[i].x_offset,
                          position[i].y_offset});
    // Kept, unless a word so long it would crowd out others, or there is no room for the block.
    size_t bytes = shapedRecordBytes(key.size(), count);
    if (bytes > SHAPED_HALF / 16) return true;
    if (!shapedBlock) {
        shapedBlock = static_cast<uint8_t *>(malloc(SHAPED_BUDGET));
        if (!shapedBlock) return true;
        shapedIndex = reinterpret_cast<uint32_t *>(shapedBlock);
        shapedWords = shapedBlock + SHAPED_SLOTS * sizeof(uint32_t);
        memset(shapedIndex, 0, SHAPED_SLOTS * sizeof(uint32_t));
    }
    if (!shapedRoom(bytes)) shapedSwitch();
    size_t offset = shapedHalf * SHAPED_HALF + shapedUsed[shapedHalf];
    uint8_t *at = shapedWords + offset;
    ShapedHeader header{hash, (uint32_t)key.size(), count};
    memcpy(at, &header, sizeof header);
    memcpy(at + sizeof header, key.data(), key.size());
    memcpy(at + sizeof header + ((key.size() + 3) & ~3u), glyphs.data(), count * sizeof(Shaped));
    shapedAdd(offset);
    shapedUsed[shapedHalf] += bytes;
    shapedCount[shapedHalf]++;
    shapedStats.holds(shapedUsed[0] + shapedUsed[1], shapedCount[0] + shapedCount[1]);
    return true;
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
        // Read by index: the outline's points may be in the point store (ftpstore.h).
        const FT_Outline *outline = &face->glyph->outline;
        for (int contour = 0, first = 0; contour < outline->n_contours; first = FT_OUTLINE_CONTOUR(outline, contour) + 1, contour++) {
            int last = FT_OUTLINE_CONTOUR(outline, contour);
            for (int i = first; i <= last; i++) {
                if (FT_CURVE_TAG(FT_OUTLINE_TAG(outline, i)) != FT_CURVE_TAG_ON) continue;
                segments++;
                int next = i == last ? first : i + 1;
                if (FT_CURVE_TAG(FT_OUTLINE_TAG(outline, next)) != FT_CURVE_TAG_ON) continue;   // a curve
                FT_Vector a = *FT_OUTLINE_POINT(outline, i), b = *FT_OUTLINE_POINT(outline, next);
                if (std::abs(a.x - b.x) < tolerance || std::abs(a.y - b.y) < tolerance) straight++;
            }
        }
    }
    if (segments && straight * 100 < segments * 3 && joined * 4 >= letters) return OutlineFont::CURSIVE;
    return OutlineFont::TEXT;
}

bool OutlineFont::describe(const std::string &path, std::string &family, std::string &style,
                           bool &bold, bool &italic, bool &setsText, std::vector<int> &strikes, int &fontClass,
                           int *kind, int *weight, uint32_t *ranges, uint32_t *langs)
{
    // Opened as a face drawn with is, its file read through the font blocks (streamBlock):
    // FreeType's own stream read it through stdio's buffer alone, a card read for every 128
    // bytes of everything describing it touches (30,000 for C059 Roman, a CFF font, on the
    // X3's simulator). A font that cannot be opened for want of memory is not described.
    OutlineFont opened;
    try {
        if (!opened.openStream(path)) return false;
    } catch (const std::bad_alloc &) {
        return false;
    }
    FT_Face probe = opened.face;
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
        if (ranges) {
            ranges[0] = os2->ulUnicodeRange1;
            ranges[1] = os2->ulUnicodeRange2;
            ranges[2] = os2->ulUnicodeRange3;
            ranges[3] = os2->ulUnicodeRange4;
        }
    }
    else if (ranges) ranges[0] = ranges[1] = ranges[2] = ranges[3] = 0;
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
    if (langs) {
        langs[0] = langs[1] = langs[2] = langs[3] = 0;
        if (probe->charmap && probe->charmap->encoding == FT_ENCODING_UNICODE)
            for (int language = 0; language < Orthography::count(); language++)
                if (Orthography::covers(probe, language)) langs[language / 32] |= 1u << (language % 32);
    }
    strikes.clear();
    if (!FT_IS_SCALABLE(probe))
        for (int i = 0; i < probe->num_fixed_sizes; i++) strikes.push_back((probe->available_sizes[i].y_ppem + 32) >> 6);
    fontClass = classify(probe, family);
    if (kind) *kind = kindOf(probe, italic);
    return !family.empty();   // the face closes with the font it was opened as
}
