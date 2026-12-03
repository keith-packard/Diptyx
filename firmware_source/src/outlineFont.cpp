#include "outlineFont.h"
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_DRIVER_H
#include FT_MODULE_H
#include FT_TRUETYPE_TABLES_H

static const char *TAG = "outlineFont";

// FreeType's allocations go to PSRAM, keeping faces and the bytecode interpreter out of
// the scarce internal RAM.
static void *psramAlloc(FT_Memory, long size)
{
    void *block = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    return block ? block : malloc(size);
}
static void psramFree(FT_Memory, void *block)
{
    free(block);
}
static void *psramRealloc(FT_Memory, long, long newSize, void *block)
{
    void *moved = heap_caps_realloc(block, newSize, MALLOC_CAP_SPIRAM);
    return moved ? moved : realloc(block, newSize);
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

bool OutlineFont::openFile(const std::string &path, bool intoMemory)
{
    close();
    if (!library()) return false;
    if (!intoMemory)
    {
        if (FT_New_Face(library(), path.c_str(), 0, &face) == 0) return true;
        ESP_LOGE(TAG, "Could not open %s", path.c_str());
        face = nullptr;
        return false;
    }
    FILE *file = fopen(path.c_str(), "rb");
    if (!file)
    {
        ESP_LOGE(TAG, "Could not open %s", path.c_str());
        return false;
    }
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    memory = (uint8_t *)heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    size_t got = memory ? fread(memory, 1, size, file) : 0;
    fclose(file);
    if (got != (size_t)size || FT_New_Memory_Face(library(), memory, size, 0, &face) != 0)
    {
        ESP_LOGE(TAG, "Could not load %s", path.c_str());
        face = nullptr;
        close();
        return false;
    }
    data = memory;
    dataSize = size;
    return true;
}

bool OutlineFont::openMemory(const uint8_t *data, size_t size)
{
    close();
    if (!library()) return false;
    if (FT_New_Memory_Face(library(), data, size, 0, &face) == 0)
    {
        this->data = data;
        dataSize = size;
        return true;
    }
    ESP_LOGE(TAG, "Could not open an embedded font");
    face = nullptr;
    return false;
}

bool OutlineFont::openShared(const OutlineFont &source)
{
    return source.data && openMemory(source.data, source.dataSize);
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
    if (face) FT_Done_Face(face);
    face = nullptr;
    free(memory);
    memory = nullptr;
    data = nullptr;
    dataSize = 0;
    pixels = 0;
}

void OutlineFont::clearCache()
{
    for (auto &entry : cache) free(entry.second.bits);
    cache.clear();
}

bool OutlineFont::setPixelSize(int size)
{
    if (!face) return false;
    if (size == pixels) return true;
    clearCache();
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

bool OutlineFont::hasGlyph(int codepoint)
{
    return face && FT_Get_Char_Index(face, codepoint) != 0;
}

const OutlineFont::Glyph &OutlineFont::glyph(int codepoint)
{
    auto found = cache.find(codepoint);
    if (found != cache.end()) return found->second;
    Glyph &glyph = cache[codepoint];
    if (!face) return glyph;
    // The target mode lets FreeType choose the font's hints, or the auto-hinter for a
    // TrueType font without hinting instructions.
    if (FT_Load_Glyph(face, FT_Get_Char_Index(face, codepoint), FT_LOAD_RENDER | FT_LOAD_TARGET_MONO) != 0)
        return glyph;
    FT_GlyphSlot slot = face->glyph;
    // A bitmap strike's advance is its own. An outline's is the unhinted one, rounded.
    glyph.advance = FT_IS_SCALABLE(face) ? (slot->linearHoriAdvance + 0x8000) >> 16 : (slot->advance.x + 32) >> 6;
    glyph.left = slot->bitmap_left;
    glyph.top = slot->bitmap_top;
    glyph.width = slot->bitmap.width;
    glyph.rows = slot->bitmap.rows;
    glyph.pitch = slot->bitmap.pitch > 0 ? slot->bitmap.pitch : -slot->bitmap.pitch;
    size_t bytes = (size_t)glyph.pitch * glyph.rows;
    if (bytes && slot->bitmap.pixel_mode == FT_PIXEL_MODE_MONO)
    {
        glyph.bits = (uint8_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
        if (glyph.bits) memcpy(glyph.bits, slot->bitmap.buffer, bytes);
    }
    if (!glyph.bits) glyph.width = glyph.rows = 0;
    return glyph;
}

bool OutlineFont::describe(const std::string &path, std::string &family, std::string &style,
                           bool &bold, bool &italic, bool &setsText, std::vector<int> &strikes)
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
    if (const TT_OS2 *os2 = (const TT_OS2 *)FT_Get_Sfnt_Table(probe, FT_SFNT_OS2))
        bold |= os2->usWeightClass >= 600;
    for (const char *word : {"bold", "demi", "heavy", "black"})
        bold |= lower.find(word) != std::string::npos;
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
    FT_Done_Face(probe);
    return !family.empty();
}
