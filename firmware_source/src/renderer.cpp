#include "allocation.h"
#include "profile.h"
#include "frame.h"
#include "displayList.h"
#include <climits>
#include <cmath>
#include "lineBreak.h"
#include "ninep.h"
#include "mtp.h"
#include "bluetooth.h"
#include <map>
#include "renderer.h"
#include "htmlEntities.h"
#include "bidi.h"
#include "translation.h"
#include "reader.h"
#include "orthography.h"
#include "lineBreak.h"
#include <hb.h>
#include "engravings.h"
#include "esp_log.h"
#include <string>
#include <vector>
#include <memory>
#include <cstdint>
#include <unordered_map>
#include <cctype>
#include <algorithm>
#include "device.h"
#include "wifi.h"
#include "webServer.h"



static const char *TAG = "renderer";

// Drawing inside a primitive the display list already holds (a scaled glyph's rectangles),
// which it is not to record again.
static int quietDrawing = 0;

// What Renderer::capture keeps (capturing): while on, drawing goes into it, not a frame, a band of its rows
// at a time (from band, bandRows of them).
static struct Capture {
    bool on = false;
    int x = 0, top = 0, width = 0, height = 0;
    int band = 0, bandRows = 0;
    std::vector<uint8_t> levels;   // a pixel's ink a byte, 0 to 3, the band's rows from its top
    uint8_t *at(int px, int y)
    {
        int column = px - x, row = top - y;
        if (column < 0 || column >= width || row < band || row >= band + bandRows) return nullptr;
        return &levels[(row - band) * width + column];
    }
} capturing;

// Whether drawing into frame now goes into the display list (displayList.h).
static bool recordInto(const unsigned char *frame)
{
    return BOARD_ONE_PLANE && !quietDrawing && !capturing.on && DisplayList::recording(frame);
}

std::vector<uint8_t> Renderer::capture(int x, int top, int width, int height, const std::function<void()> &draw)
{
    // A band of CAPTURE_BAND rows at a time, drawn again for each, its runs going on from the
    // last band's: the whole area held at once, a byte a pixel, was 5 KB of the menus' pool for
    // a menu's title, which it could not give.
    static constexpr int CAPTURE_BAND = 8;
    std::vector<uint8_t> runs = {(uint8_t)width, (uint8_t)(width >> 8), (uint8_t)height, (uint8_t)(height >> 8)};
    capturing.x = x;
    capturing.top = top;
    capturing.width = width;
    capturing.height = height;
    capturing.levels.assign((size_t)width * std::min(height, CAPTURE_BAND), 0);
    struct Off {
        ~Off()
        {
            capturing.on = false;
            std::vector<uint8_t>().swap(capturing.levels);
        }
    } off;
    int level = -1, length = 0;   // the run being made
    for (int band = 0; band < height; band += CAPTURE_BAND) {
        int rows = std::min(CAPTURE_BAND, height - band);
        capturing.band = band;
        capturing.bandRows = rows;
        std::fill(capturing.levels.begin(), capturing.levels.begin() + (size_t)width * rows, 0);
        capturing.on = true;
        draw();
        capturing.on = false;
        for (size_t i = 0; i < (size_t)width * rows; i++) {
            uint8_t ink = capturing.levels[i];
            if (ink == level && length < 64) {
                length++;
                continue;
            }
            if (length) runs.push_back((uint8_t)(level << 6 | (length - 1)));
            level = ink;
            length = 1;
        }
    }
    if (length) runs.push_back((uint8_t)(level << 6 | (length - 1)));
    return runs;
}

// The pictures held (holdPicture), each in the art's form, from the heap as they last while
// a page shows them (Memory::Mode).
static std::vector<uint8_t, Memory::Mode<uint8_t>> heldPictures[Renderer::HELD_PICTURES];
static int nextHeld = 0;

Art::Picture Renderer::holdPicture(std::vector<uint8_t> runs)
{
    int slot = nextHeld;
    nextHeld = (nextHeld + 1) % HELD_PICTURES;
    heldPictures[slot].assign(runs.begin(), runs.end());
    return Art::Picture(Art::PICTURES + slot);
}

void Renderer::endMode()
{
    for (auto &held : heldPictures) std::vector<uint8_t, Memory::Mode<uint8_t>>().swap(held);
    nextHeld = 0;
    fullBleed.clear();
}

// A picture's data, the art's or one held, and its end.
static const uint8_t *pictureData(Art::Picture picture, const uint8_t **end)
{
    if (picture < Art::PICTURES) return Art::data(picture, end);
    const auto &held = heldPictures[(picture - Art::PICTURES) % Renderer::HELD_PICTURES];
    static const uint8_t empty[4] = {};
    if (held.size() < 4) {
        *end = empty + 4;
        return empty;
    }
    *end = held.data() + held.size();
    return held.data();
}

int Renderer::pictureWidth(Art::Picture picture)
{
    const uint8_t *end, *data = pictureData(picture, &end);
    return data[0] | data[1] << 8;
}

int Renderer::pictureHeight(Art::Picture picture)
{
    const uint8_t *end, *data = pictureData(picture, &end);
    return data[2] | data[3] << 8;
}


// HTML's named entities, a constant table kept in flash (as a hash map, built by a static
// constructor at every start, it took about 9.5 KB of RAM), searched in order: they are rare
// in text, and the commonest come first.
static const struct {
    const char *name;
    int codepoint;
} htmlEntities[] = {
    // Basic XML / HTML entities
    {"amp",    0x0026}, // &  Ampersand
    {"lt",     0x003C}, // <  Less than
    {"gt",     0x003E}, // >  Greater than
    {"quot",   0x0022}, // "  Double quotation mark
    {"apos",   0x0027}, // '  Apostrophe
    {"nbsp",   0x00A0}, //    Non-breaking space

    // Latin-1: punctuation and symbols
    {"iexcl",  0x00A1}, // ¡  Inverted exclamation mark
    {"cent",   0x00A2}, // ¢  Cent sign
    {"pound",  0x00A3}, // £  Pound sign
    {"curren", 0x00A4}, // ¤  Currency sign
    {"yen",    0x00A5}, // ¥  Yen sign
    {"brvbar", 0x00A6}, // ¦  Broken bar
    {"sect",   0x00A7}, // §  Section sign
    {"uml",    0x00A8}, // ¨  Diaeresis
    {"copy",   0x00A9}, // ©  Copyright sign
    {"ordf",   0x00AA}, // ª  Feminine ordinal indicator
    {"laquo",  0x00AB}, // «  Left double angle quotation mark
    {"not",    0x00AC}, // ¬  Not sign
    {"shy",    0x00AD}, //    Soft hyphen
    {"reg",    0x00AE}, // ®  Registered sign
    {"macr",   0x00AF}, // ¯  Macron
    {"deg",    0x00B0}, // °  Degree sign
    {"plusmn", 0x00B1}, // ±  Plus-minus sign
    {"sup2",   0x00B2}, // ²  Superscript two
    {"sup3",   0x00B3}, // ³  Superscript three
    {"acute",  0x00B4}, // ´  Acute accent
    {"micro",  0x00B5}, // µ  Micro sign
    {"para",   0x00B6}, // ¶  Pilcrow
    {"middot", 0x00B7}, // ·  Middle dot
    {"cedil",  0x00B8}, // ¸  Cedilla
    {"sup1",   0x00B9}, // ¹  Superscript one
    {"ordm",   0x00BA}, // º  Masculine ordinal indicator
    {"raquo",  0x00BB}, // »  Right double angle quotation mark
    {"frac14", 0x00BC}, // ¼  One quarter
    {"frac12", 0x00BD}, // ½  One half
    {"frac34", 0x00BE}, // ¾  Three quarters
    {"iquest", 0x00BF}, // ¿  Inverted question mark

    // Latin-1: accented letters
    {"Agrave", 0x00C0}, // À
    {"Aacute", 0x00C1}, // Á
    {"Acirc",  0x00C2}, // Â
    {"Atilde", 0x00C3}, // Ã
    {"Auml",   0x00C4}, // Ä
    {"Aring",  0x00C5}, // Å
    {"AElig",  0x00C6}, // Æ
    {"Ccedil", 0x00C7}, // Ç
    {"Egrave", 0x00C8}, // È
    {"Eacute", 0x00C9}, // É
    {"Ecirc",  0x00CA}, // Ê
    {"Euml",   0x00CB}, // Ë
    {"Igrave", 0x00CC}, // Ì
    {"Iacute", 0x00CD}, // Í
    {"Icirc",  0x00CE}, // Î
    {"Iuml",   0x00CF}, // Ï
    {"ETH",    0x00D0}, // Ð
    {"Ntilde", 0x00D1}, // Ñ
    {"Ograve", 0x00D2}, // Ò
    {"Oacute", 0x00D3}, // Ó
    {"Ocirc",  0x00D4}, // Ô
    {"Otilde", 0x00D5}, // Õ
    {"Ouml",   0x00D6}, // Ö
    {"times",  0x00D7}, // ×
    {"Oslash", 0x00D8}, // Ø
    {"Ugrave", 0x00D9}, // Ù
    {"Uacute", 0x00DA}, // Ú
    {"Ucirc",  0x00DB}, // Û
    {"Uuml",   0x00DC}, // Ü
    {"Yacute", 0x00DD}, // Ý
    {"THORN",  0x00DE}, // Þ
    {"szlig",  0x00DF}, // ß

    {"agrave", 0x00E0}, // à
    {"aacute", 0x00E1}, // á
    {"acirc",  0x00E2}, // â
    {"atilde", 0x00E3}, // ã
    {"auml",   0x00E4}, // ä
    {"aring",  0x00E5}, // å
    {"aelig",  0x00E6}, // æ
    {"ccedil", 0x00E7}, // ç
    {"egrave", 0x00E8}, // è
    {"eacute", 0x00E9}, // é
    {"ecirc",  0x00EA}, // ê
    {"euml",   0x00EB}, // ë
    {"igrave", 0x00EC}, // ì
    {"iacute", 0x00ED}, // í
    {"icirc",  0x00EE}, // î
    {"iuml",   0x00EF}, // ï
    {"eth",    0x00F0}, // ð
    {"ntilde", 0x00F1}, // ñ
    {"ograve", 0x00F2}, // ò
    {"oacute", 0x00F3}, // ó
    {"ocirc",  0x00F4}, // ô
    {"otilde", 0x00F5}, // õ
    {"ouml",   0x00F6}, // ö
    {"divide", 0x00F7}, // ÷
    {"oslash", 0x00F8}, // ø
    {"ugrave", 0x00F9}, // ù
    {"uacute", 0x00FA}, // ú
    {"ucirc",  0x00FB}, // û
    {"uuml",   0x00FC}, // ü
    {"yacute", 0x00FD}, // ý
    {"thorn",  0x00FE}, // þ
    {"yuml",   0x00FF}, // ÿ

    // Ligatures and special Latin letters
    {"OElig",  0x0152}, // Œ
    {"oelig",  0x0153}, // œ
    {"Scaron", 0x0160}, // Š
    {"scaron", 0x0161}, // š
    {"Yuml",   0x0178}, // Ÿ
    {"fnof",   0x0192}, // ƒ

    // Spacing and directional marks
    {"ensp",   0x2002}, // En space
    {"emsp",   0x2003}, // Em space
    {"thinsp", 0x2009}, // Thin space
    {"zwnj",   0x200C}, // Zero-width non-joiner
    {"zwj",    0x200D}, // Zero-width joiner
    {"lrm",    0x200E}, // Left-to-right mark
    {"rlm",    0x200F}, // Right-to-left mark

    // Typographic punctuation
    {"ndash",  0x2013}, // –  En dash
    {"mdash",  0x2014}, // —  Em dash
    {"lsquo",  0x2018}, // ‘  Left single quotation mark
    {"rsquo",  0x2019}, // ’  Right single quotation mark
    {"sbquo",  0x201A}, // ‚  Single low-9 quotation mark
    {"ldquo",  0x201C}, // “  Left double quotation mark
    {"rdquo",  0x201D}, // ”  Right double quotation mark
    {"bdquo",  0x201E}, // „  Double low-9 quotation mark
    {"dagger", 0x2020}, // †  Dagger
    {"Dagger", 0x2021}, // ‡  Double dagger
    {"bull",   0x2022}, // •  Bullet
    {"hellip", 0x2026}, // …  Horizontal ellipsis
    {"permil", 0x2030}, // ‰  Per mille
    {"prime",  0x2032}, // ′  Prime
    {"Prime",  0x2033}, // ″  Double prime
    {"lsaquo", 0x2039}, // ‹  Single left angle quotation mark
    {"rsaquo", 0x203A}, // ›  Single right angle quotation mark
    {"oline",  0x203E}, // ‾  Overline
    {"frasl",  0x2044}, // ⁄  Fraction slash

    // Currency
    {"euro",   0x20AC}, // €  Euro sign

    // Mathematical operators and symbols
    {"weierp", 0x2118}, // ℘  Weierstrass p
    {"image",  0x2111}, // ℑ  Imaginary part
    {"real",   0x211C}, // ℜ  Real part
    {"trade",  0x2122}, // ™  Trademark
    {"alefsym",0x2135}, // ℵ  Alef symbol
    {"larr",   0x2190}, // ←  Left arrow
    {"uarr",   0x2191}, // ↑  Up arrow
    {"rarr",   0x2192}, // →  Right arrow
    {"darr",   0x2193}, // ↓  Down arrow
    {"harr",   0x2194}, // ↔  Left-right arrow
    {"crarr",  0x21B5}, // ↵  Carriage return arrow
    {"lArr",   0x21D0}, // ⇐  Left double arrow
    {"uArr",   0x21D1}, // ⇑  Up double arrow
    {"rArr",   0x21D2}, // ⇒  Right double arrow
    {"dArr",   0x21D3}, // ⇓  Down double arrow
    {"hArr",   0x21D4}, // ⇔  Left-right double arrow
    {"forall", 0x2200}, // ∀  For all
    {"part",   0x2202}, // ∂  Partial differential
    {"exist",  0x2203}, // ∃  There exists
    {"empty",  0x2205}, // ∅  Empty set
    {"nabla",  0x2207}, // ∇  Nabla
    {"isin",   0x2208}, // ∈  Element of
    {"notin",  0x2209}, // ∉  Not an element of
    {"ni",     0x220B}, // ∋  Contains as member
    {"prod",   0x220F}, // ∏  Product
    {"sum",    0x2211}, // ∑  Summation
    {"minus",  0x2212}, // −  Minus sign
    {"lowast", 0x2217}, // ∗  Asterisk operator
    {"radic",  0x221A}, // √  Square root
    {"prop",   0x221D}, // ∝  Proportional to
    {"infin",  0x221E}, // ∞  Infinity
    {"ang",    0x2220}, // ∠  Angle
    {"and",    0x2227}, // ∧  Logical AND
    {"or",     0x2228}, // ∨  Logical OR
    {"cap",    0x2229}, // ∩  Intersection
    {"cup",    0x222A}, // ∪  Union
    {"int",    0x222B}, // ∫  Integral
    {"there4", 0x2234}, // ∴  Therefore
    {"sim",    0x223C}, // ∼  Tilde operator
    {"cong",   0x2245}, // ≅  Approximately equal
    {"asymp",  0x2248}, // ≈  Almost equal
    {"ne",     0x2260}, // ≠  Not equal
    {"equiv",  0x2261}, // ≡  Equivalent to
    {"le",     0x2264}, // ≤  Less than or equal
    {"ge",     0x2265}, // ≥  Greater than or equal
    {"sub",    0x2282}, // ⊂  Subset
    {"sup",    0x2283}, // ⊃  Superset
    {"nsub",   0x2284}, // ⊄  Not a subset
    {"sube",   0x2286}, // ⊆  Subset or equal
    {"supe",   0x2287}, // ⊇  Superset or equal
    {"oplus",  0x2295}, // ⊕  Circled plus
    {"otimes", 0x2297}, // ⊗  Circled times
    {"perp",   0x22A5}, // ⊥  Perpendicular
    {"sdot",   0x22C5}, // ⋅  Dot operator

    // Miscellaneous technical symbols
    {"lceil",  0x2308}, // ⌈  Left ceiling
    {"rceil",  0x2309}, // ⌉  Right ceiling
    {"lfloor", 0x230A}, // ⌊  Left floor
    {"rfloor", 0x230B}, // ⌋  Right floor
    {"lang",   0x2329}, // 〈  Left angle bracket
    {"rang",   0x232A}, // 〉  Right angle bracket

    // Geometric shapes and card suits
    {"loz",    0x25CA}, // ◊  Lozenge
    {"spades", 0x2660}, // ♠  Spades
    {"clubs",  0x2663}, // ♣  Clubs
    {"hearts", 0x2665}, // ♥  Hearts
    {"diams",  0x2666}, // ♦  Diamonds
};

int htmlEntity(const char *name)
{
    for (const auto &named : htmlEntities)
        if (!strcmp(name, named.name)) return named.codepoint;
    return -1;
}

int utf8ToCodePoints(const char* utf8, int* out, int maxOutLen) {
    int i = 0;  // Index in utf8 input
    int j = 0;  // Index in output array

    while (utf8[i] && j < maxOutLen) {
        uint8_t c = (uint8_t)utf8[i];
        int codepoint = 0;
        int bytes = 0;

        if ((c & 0x80) == 0x00) {
            // 1-byte ASCII
            codepoint = c;
            bytes = 1;
        } else if ((c & 0xE0) == 0xC0) {
            // 2-byte UTF-8
            codepoint = (c & 0x1F) << 6;
            codepoint |= ((uint8_t)utf8[i+1] & 0x3F);
            bytes = 2;
        } else if ((c & 0xF0) == 0xE0) {
            // 3-byte UTF-8
            codepoint = (c & 0x0F) << 12;
            codepoint |= ((uint8_t)utf8[i+1] & 0x3F) << 6;
            codepoint |= ((uint8_t)utf8[i+2] & 0x3F);
            bytes = 3;
        } else if ((c & 0xF8) == 0xF0) {
            // 4-byte UTF-8
            codepoint = (c & 0x07) << 18;
            codepoint |= ((uint8_t)utf8[i+1] & 0x3F) << 12;
            codepoint |= ((uint8_t)utf8[i+2] & 0x3F) << 6;
            codepoint |= ((uint8_t)utf8[i+3] & 0x3F);
            bytes = 4;
        } else {
            // Invalid byte, skip
            i++;
            continue;
        }

        out[j++] = codepoint;
        i += bytes;
    }

    return j;  // Number of codepoints written
}

void decodeHtmlEntities(const std::vector<int>& input, std::vector<int>& output, bool keepSpaces, bool keepNewlines) {
    // Decoding never lengthens the text, so input and output may be one vector, decoded in
    // place: what is written never passes what is read.
    if (&input != &output) output.assign(input.size(), 0);
    size_t w = 0;
    auto put = [&](int cp) { output[w++] = cp; };

    size_t i = 0;
    bool lastWasSpace = false;
    // Collapsed spaces that held a source line break: between two East Asian wide characters
    // one is no space at all (CSS Text 3's segment break transformation).
    std::vector<size_t> segmentBreaks;
    // Handle white space as the white-space property asks: kept as is, or collapsed.
    auto space = [&](int cp) {
        if (cp == '\n' && !keepNewlines && !keepSpaces && w > 0 && lastWasSpace && output[w - 1] == ' ')
            segmentBreaks.push_back(w - 1);
        else if (cp == '\n' && !keepNewlines && !keepSpaces && !lastWasSpace)
            segmentBreaks.push_back(w);
        if (cp == 0x00A0) {
            put(cp);
            lastWasSpace = false;
        } else if (cp == '\r') {
        } else if (cp == '\n' && keepNewlines) {
            put('\n');
            lastWasSpace = true;
        } else if (keepSpaces) {
            put(cp == '\n' ? ' ' : cp);
            lastWasSpace = false;
        } else if (!lastWasSpace) {
            put(' ');
            lastWasSpace = true;
        }
    };

    while (i < input.size()) {
        // Handle HTML entities
        if (input[i] == '&') {
            // Collect characters until ';' or non-ASCII
            std::string entity;
            size_t j = i + 1;
            while (j < input.size() && input[j] != ';' && input[j] < 128) {
                entity.push_back(static_cast<char>(input[j]));
                j++;
            }

            if (j < input.size() && input[j] == ';') {
                int codepoint = -1;

                if (!entity.empty() && entity[0] == '#') {
                    // Numeric entity
                    if (entity.size() > 1 && (entity[1] == 'x' || entity[1] == 'X')) {
                        codepoint = std::strtol(entity.c_str() + 2, nullptr, 16);
                    } else {
                        codepoint = std::strtol(entity.c_str() + 1, nullptr, 10);
                    }
                } else {
                    // Named entity
                    codepoint = htmlEntity(entity.c_str());
                }

                if (codepoint != -1) {
                    if (codepoint == ' ' || codepoint == '\t' || codepoint == '\n' ||
                        codepoint == '\r' || codepoint == 0x00A0)
                    {
                        space(codepoint);
                    } else {
                        put(codepoint);
                        lastWasSpace = false;
                    }

                    i = j + 1;
                    continue;
                }
            }
        }

        int cp = input[i];

        if(cp==0xFEFF) //zero-width space
        {
            i++;
            continue;
        }

        if (cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == 0x00A0) {
            space(cp);
            i++;
            continue;
        }

        // Regular character
        put(cp);
        lastWasSpace = false;
        i++;
    }

    output.resize(w);

    // Drop each collapsed line break that stands between two East Asian wide characters,
    // from the last so the earlier positions stay put.
    for (auto at = segmentBreaks.rbegin(); at != segmentBreaks.rend(); ++at) {
        size_t k = *at;
        if (k > 0 && k + 1 < output.size() && output[k] == ' ' &&
            eastAsianWide(output[k - 1]) && eastAsianWide(output[k + 1]))
            output.erase(output.begin() + k);
    }
}

std::vector<int> decodeHtmlEntities(const std::vector<int>& input, bool keepSpaces, bool keepNewlines) {
    std::vector<int> output;
    decodeHtmlEntities(input, output, keepSpaces, keepNewlines);
    return output;
}



void utf8ToCodePoints(std::string_view utf8, std::vector<int>& codepoints) {
    codepoints.clear();
    codepoints.reserve(utf8.size()); // at most one code point per byte, in one allocation
    utf8ToCodePoints(utf8, codepoints, SIZE_MAX);
}

size_t utf8ToCodePoints(std::string_view utf8, std::vector<int>& codepoints, size_t most) {
    if (most != SIZE_MAX) {
        codepoints.clear();
        codepoints.reserve(std::min(most, utf8.size()));
    }
    // A sequence cut short by the end of the text reads zeros for its missing bytes.
    auto at = [&](size_t k) -> uint8_t { return k < utf8.size() ? static_cast<uint8_t>(utf8[k]) : 0; };

    size_t i = 0;
    while (i < utf8.size() && codepoints.size() < most) {
        uint8_t c = static_cast<uint8_t>(utf8[i]);
        int codepoint = 0;
        int bytes = 0;

        if ((c & 0x80) == 0x00) {
            // 1-byte ASCII
            codepoint = c;
            bytes = 1;
        } else if ((c & 0xE0) == 0xC0) {
            // 2-byte UTF-8
            codepoint = (c & 0x1F) << 6;
            codepoint |= (at(i+1) & 0x3F);
            bytes = 2;
        } else if ((c & 0xF0) == 0xE0) {
            // 3-byte UTF-8
            codepoint = (c & 0x0F) << 12;
            codepoint |= (at(i+1) & 0x3F) << 6;
            codepoint |= (at(i+2) & 0x3F);
            bytes = 3;
        } else if ((c & 0xF8) == 0xF0) {
            // 4-byte UTF-8
            codepoint = (c & 0x07) << 18;
            codepoint |= (at(i+1) & 0x3F) << 12;
            codepoint |= (at(i+2) & 0x3F) << 6;
            codepoint |= (at(i+3) & 0x3F);
            bytes = 4;
        } else {
            // Invalid UTF-8 byte, skip it
            i++;
            continue;
        }

        codepoints.push_back(codepoint);
        i += bytes;
    }
    return std::min(i, utf8.size());
}

std::vector<int> utf8ToCodePoints(const std::string& utf8) {
    std::vector<int> codepoints;
    utf8ToCodePoints(utf8, codepoints);
    return codepoints;
}

void ISO8859_1ToCodePoints(std::string_view input, std::vector<int>& codepoints) {
    codepoints.clear();
    codepoints.reserve(input.size());

    // Windows-1252 mappings for bytes 0x80–0x9F.
    static constexpr int windows1252[32] = {
        0x20AC, 0x0081, 0x201A, 0x0192, // 80–83
        0x201E, 0x2026, 0x2020, 0x2021, // 84–87
        0x02C6, 0x2030, 0x0160, 0x2039, // 88–8B
        0x0152, 0x008D, 0x017D, 0x008F, // 8C–8F
        0x0090, 0x2018, 0x2019, 0x201C, // 90–93
        0x201D, 0x2022, 0x2013, 0x2014, // 94–97
        0x02DC, 0x2122, 0x0161, 0x203A, // 98–9B
        0x0153, 0x009D, 0x017E, 0x0178  // 9C–9F
    };

    for (unsigned char c : input) {
        if (c >= 0x80 && c <= 0x9F) {
            codepoints.push_back(windows1252[c - 0x80]);
        } else {
            // Other bytes map directly, as in ISO-8859-1.
            codepoints.push_back(static_cast<int>(c));
        }
    }

}

std::vector<int> ISO8859_1ToCodePoints(const std::string& input) {
    std::vector<int> codepoints;
    ISO8859_1ToCodePoints(input, codepoints);
    return codepoints;
}

void Renderer::init(void)
{
    //framebuffer = (unsigned char*)malloc(EPD_WIDTH * EPD_HEIGHT / 8);
    //this->clearScreenBuffer();
    if (this->epd.Init() != 0) {
        ESP_LOGE(TAG, "e-Paper init failed");
        return;
    }

    ESP_LOGI(TAG, "e-Paper init");
}


void Renderer::renderChecker(void)
{
    for(long i=0;i<EPD_WIDTH/8;i++)
    {
        for(long j=0;j<EPD_HEIGHT;j++)
        {
            if(j%2==0) this->framebuffer[i*EPD_HEIGHT + j] = 0x00;
            else this->framebuffer[i*EPD_HEIGHT + j] = 0xFF;
        }
    }
}


// How far right a synthesized italic moves the row k rows above the baseline: a slope of
// one in four (14 degrees, near FreeType's 12), about the baseline as type is slanted, so a
// word's foot stays where its advances put it. Slanting about the middle of a tall line box
// moved the whole word left of its place, over the space before it.
static int syntheticSlant(int k)
{
    return k >= 0 ? k / 4 : -((3 - k) / 4);
}

int Renderer::drawCharacter(int x, int y, int UTF8Index, bool bold,bool italics, int size,bool color, bool uniFont)
{
    if(uniFont) // interface text: from Vera Sans or the icon font, at the size's real pixel size
    {
        bool realBold;
        const OutlineFont::Glyph *glyph = fontHandler.uiGlyph(UTF8Index, bold, FontHandler::UI_PIXELS*size, realBold);
        if(glyph)
        {
            // The glyph goes where Unifont's would: its origin one unit right of x, its
            // baseline three units above y.
            int originX = x + size;
            int baseline = y + 3*size;
            bool overstrike = bold && !realBold;
            for(int r=0;r<glyph->rows;r++)
            {
                int k = glyph->top - 1 - r; // row above the baseline
                int slant = italics ? k/4 : 0;
                for(int c=0;c<glyph->width;c++)
                {
                    if(!glyph->pixel(r,c)) continue;
                    for(int pass=0;pass<=overstrike;pass++) drawPixel(originX + glyph->left + c + slant + pass, baseline + k, color);
                }
            }
            return glyph->advance + overstrike;
        }
    }
    if(uniFont || fontHandler.uniFontEnabled || !fontHandler.checkCharExist(UTF8Index, bold, italics)) // draw the character from the Unifont fallback
    {
        // Unifont's 16-pixel cell has its top row at y+16 and its left column at x+1, with
        // the baseline 2 rows above the cell's bottom.
        const OutlineFont::Glyph &glyph = fontHandler.fallbackGlyph(UTF8Index);
        for(int r=0;r<glyph.rows;r++)
        {
            int j = 13 - (glyph.top - 1 - r); // row in the cell, from the top
            for(int c=0;c<glyph.width;c++)
            {
                if(!glyph.pixel(r,c)) continue;
                int coordx = x + (glyph.left + c + 1)*size;
                int coordy = y + (16-j)*size;

                if(italics && j<4) coordx+= size;
                if(italics && j>=8) coordx-= size;
                if(italics && j>=12) coordx-= size;

                this->drawRectangle(coordx,coordy,size,size,color);
            }
        }
        if(bold) this->drawCharacter(x+size,y,UTF8Index, false,italics,size,color,true);
        return glyph.advance*size;
    }
    else // draw the character from the book font
    {
        // As in a bitmap font, the glyph's rows count up from the font's descent at y. A
        // style the family has no face for is synthesized. Headings get a face at their
        // real size where there is one, and are drawn scaled up otherwise.
        bool realBold, realItalic;
        int scale;
        OutlineFont &face = fontHandler.bookFace(bold, italics, size, realBold, realItalic, scale);
        const OutlineFont::Glyph &glyph = face.glyph(UTF8Index);
        int descent = -face.descender;
        for(int r=0;r<glyph.rows;r++)
        {
            int j = descent + glyph.top - 1 - r;
            int italicsOffset = (italics && !realItalic) ? syntheticSlant(j - descent) : 0;
            for(int c=0;c<glyph.width;c++)
            {
                if(glyph.pixel(r,c)) drawRectangle(x+(glyph.left+c+italicsOffset)*scale,y+j*scale,scale,scale,color);
            }
        }
        if(bold && !realBold)
        {
            for(int r=0;r<glyph.rows;r++)
            {
                int j = descent + glyph.top - 1 - r;
                int italicsOffset = (italics && !realItalic) ? syntheticSlant(j - descent) : 0;
                for(int c=0;c<glyph.width;c++)
                    if(glyph.pixel(r,c)) drawRectangle(x+(glyph.left+c+italicsOffset+1)*scale,y+j*scale,scale,scale,color);
            }
        }
        return (glyph.advance + (bold && !realBold))*scale;
    }
}

void Renderer::drawOutlineGlyph(int x, int baseline, const OutlineFont::Glyph &glyph, bool overstrike, bool slanted, int scale,
                                bool color)
{
    if (!framebuffer) return;   // a page the board does not have (board.h)
    if (capturing.on) {
        // Each pixel's ink, the darker kept (white text, the lighter), into the capture.
        for (int r = 0; r < glyph.rows; r++) {
            int k = glyph.top - 1 - r;
            int slant = slanted ? syntheticSlant(k) : 0;
            for (int c = 0; c < glyph.width; c++) {
                int level = glyph.level(r, c);
                if (!level) continue;
                for (int pass = 0; pass <= overstrike; pass++)
                    for (int sy = 0; sy < scale; sy++)
                        for (int sx = 0; sx < scale; sx++)
                            if (uint8_t *at = capturing.at(x + (glyph.left + c + slant + pass) * scale + sx, baseline + k * scale + sy))
                                *at = color ? std::max<uint8_t>(*at, level) : std::min<uint8_t>(*at, 3 - level);
            }
        }
        return;
    }
    for (int r = 0; r < glyph.rows; r++)
    {
        int k = glyph.top - 1 - r; // row above the baseline
        int slant = slanted ? syntheticSlant(k) : 0;
        if (glyph.depth == 2)
        {
            // As inkLevel for each pixel, with the row's bit worked out once: a row of the
            // glyph is one bit of each byte row it crosses (drawLevel's layout), in the low
            // plane for dark gray and black and the high plane for light gray and black.
            int y = baseline + k;
            if (y < 0 || y >= EPD_WIDTH) continue;
            int bitY = (EPD_WIDTH - 1) - y;
            unsigned char bit = 1 << (7 - (bitY & 7));
            const uint8_t *bits = glyph.bits + r * glyph.pitch;
            for (int c = 0; c < glyph.width; c++)
            {
                int level = (bits[c >> 2] >> (6 - 2 * (c & 3))) & 3;
                if (!level) continue;
                for (int pass = 0; pass <= overstrike; pass++)
                {
                    int px = x + glyph.left + c + slant + pass;
                    if (px < 0 || px >= EPD_HEIGHT) continue;
                    unsigned char *low = framebuffer + (bitY >> 3) + ((EPD_HEIGHT - 1) - px) * (EPD_WIDTH / 8);
                    if (BOARD_ONE_PLANE) {
                        // The plane of the threshold: ink darkens to the level, white text
                        // lightens to its inverse (displayList.h).
                        if (color) { if (level >= threshold) *low |= bit; }
                        else if (3 - level < threshold) *low &= ~bit;
                        continue;
                    }
                    unsigned char *high = low + PLANE_BYTES;
                    int now = (*low & bit) ? ((*high & bit) ? 3 : 2) : ((*high & bit) ? 1 : 0);
                    int want = color ? std::max(now, level) : std::min(now, 3 - level);
                    if (want >= 2) *low |= bit; else *low &= ~bit;
                    if (want & 1) *high |= bit; else *high &= ~bit;
                }
            }
            continue;
        }
        if (scale == 1)
        {
            // As drawPixel for each inked pixel, with the row's bit and the empty bytes of the
            // glyph's row passed over once: drawing a pixel at a time through drawRectangle
            // was most of the time text took to draw.
            int y = baseline + k;
            if (y < 0 || y >= EPD_WIDTH) continue;
            int bitY = (EPD_WIDTH - 1) - y;
            unsigned char bit = 1 << (7 - (bitY & 7));
            unsigned char *column = framebuffer + (bitY >> 3);
            const uint8_t *bits = glyph.bits + r * glyph.pitch;
            for (int c = 0; c < glyph.width; c++)
            {
                uint8_t byte = bits[c >> 3];
                if (!byte) { c |= 7; continue; }
                if (!(byte & (0x80 >> (c & 7)))) continue;
                for (int pass = 0; pass <= overstrike; pass++)
                {
                    int px = x + glyph.left + c + slant + pass;
                    if (px < 0 || px >= EPD_HEIGHT) continue;
                    unsigned char *low = column + ((EPD_HEIGHT - 1) - px) * (EPD_WIDTH / 8);
                    if (color) { low[0] |= bit; if (!BOARD_ONE_PLANE) low[PLANE_BYTES] |= bit; }
                    else { low[0] &= ~bit; if (!BOARD_ONE_PLANE) low[PLANE_BYTES] &= ~bit; }
                }
            }
            continue;
        }
        // Its pixels as rectangles, which the display list has as the glyph itself.
        quietDrawing++;
        for (int c = 0; c < glyph.width; c++)
        {
            if (!glyph.level(r, c)) continue;
            for (int pass = 0; pass <= overstrike; pass++)
                drawRectangle(x + (glyph.left + c + slant + pass) * scale, baseline + k * scale, scale, scale, color);
        }
        quietDrawing--;
    }
}

int Renderer::shapedWidth(const std::vector<OutlineFont::Shaped> &glyphs, const FontHandler::TextStyle &style)
{
    bool realBold, realItalic;
    int scale;
    fontHandler.textFace(style, realBold, realItalic, scale);
    int32_t pen = 0; // in 64ths of a pixel
    for (const auto &g : glyphs) pen += g.advance;
    return ((pen + 32) >> 6) + (style.bold && !realBold);
}

int Renderer::drawShapedGlyphs(int x, int baseline, const std::vector<OutlineFont::Shaped> &glyphs,
                               const FontHandler::TextStyle &style, bool color)
{
    ProfileSpan span(PROFILE_TEXT);
    bool realBold, realItalic;
    int scale;
    OutlineFont &face = fontHandler.textFace(style, realBold, realItalic, scale);
    bool overstrike = style.bold && !realBold;
    // Each glyph at the pen, rounded to a pixel, plus its offset (a mark over its letter), up
    // being positive here as in HarfBuzz.
    int32_t pen = 0; // in 64ths of a pixel
    for (const auto &g : glyphs) {
        const OutlineFont::Glyph &glyph = face.glyphById(g.glyph, true);
        int gx = x + ((pen + g.xOffset + 32) >> 6), gy = baseline + ((g.yOffset + 32) >> 6);
        if (recordInto(framebuffer))
            DisplayList::glyph(&face, g.glyph, true, true, gx, gy, overstrike, style.italic && !realItalic, 1, color);
        drawOutlineGlyph(gx, gy, glyph, overstrike, style.italic && !realItalic, 1, color);
        pen += g.advance;
    }
    return ((pen + 32) >> 6) + overstrike;
}

int Renderer::drawTextCharacter(int x, int baseline, int index, const FontHandler::TextStyle &style, bool color)
{
    ProfileSpan span(PROFILE_TEXT);
    if (index == ' ' || index == 0x00A0) return fontHandler.textWidth(' ', style);
    if (index == 0x2003) return style.pixels > 0 ? style.pixels : fontHandler.currentFont.pixels; // an em space
    if (!fontHandler.hasTextGlyph(index, style))
    {
        // In the card's scalable family that has it, as it was measured (FontHandler::textWidth).
        FontHandler::TextStyle found = style;
        if (fontHandler.searchedStyle(index, found)) return drawTextCharacter(x, baseline, index, found, color);
        // Unifont's 16-pixel cell has its baseline 2 rows above its bottom.
        int scale = fontHandler.fallbackScale(style.pixels);
        const OutlineFont::Glyph &glyph = fontHandler.fallbackGlyph(index);
        for (int r = 0; r < glyph.rows; r++)
        {
            int k = glyph.top - 1 - r; // row above the baseline
            int slant = style.italic ? (k - 6) / 4 : 0;
            for (int c = 0; c < glyph.width; c++)
            {
                if (!glyph.pixel(r, c)) continue;
                for (int pass = 0; pass <= style.bold; pass++)
                    drawRectangle(x + (glyph.left + c + 1 + slant + pass) * scale, baseline + k * scale, scale, scale, color);
            }
        }
        return (glyph.advance + style.bold) * scale;
    }
    // A style the family has no face for is synthesized.
    bool realBold, realItalic;
    int scale;
    OutlineFont &face = fontHandler.textFace(style, realBold, realItalic, scale);
    // Text in gray, but a bitmap strike scaled up, drawn in whole pixels of its own.
    bool gray = scale == 1;
    const OutlineFont::Glyph &glyph = face.glyph(index, gray);
    bool overstrike = style.bold && !realBold;
    if (recordInto(framebuffer))
        DisplayList::glyph(&face, index, false, gray, x, baseline, overstrike, style.italic && !realItalic, scale, color);
    drawOutlineGlyph(x, baseline, glyph, overstrike, style.italic && !realItalic, scale, color);
    return (glyph.advance + overstrike) * scale;
}

void Renderer::drawText(int x, int y, int* text, int text_length, int size, bool* boldMask,bool* italicsMask)
{
    bool bold=false;
    bool italics=false;
    int currentCharacterX = x;
    for(int i=0;i<text_length;i++)
    {   
        if(boldMask) bold=boldMask[i];
        if(italicsMask) italics=italicsMask[i];
        currentCharacterX += this->drawCharacter(currentCharacterX,y,text[i],bold,italics,size);
    }
}

void Renderer::drawText(int x, int y, int* text, int text_length, int size, bool* boldMask,bool* italicsMask,bool color)
{
    bool bold=false;
    bool italics=false;
    int currentCharacterX = x;
    for(int i=0;i<text_length;i++)
    {   
        if(boldMask) bold=boldMask[i];
        if(italicsMask) italics=italicsMask[i];
        currentCharacterX += this->drawCharacter(currentCharacterX,y,text[i],bold,italics,size,color);
    }
}

void Renderer::drawText(int x, int y, int* text, int text_length, int size, bool bold,bool italics)
{
    int currentCharacterX = x;
    for(int i=0;i<text_length;i++)
    {   
        currentCharacterX += this->drawCharacter(currentCharacterX,y,text[i],bold,italics,size);
    }
}

int Renderer::textWidth(const std::string &utf8String, bool bold, int size)
{
    return uiTextWidth(utf8String, bold, FontHandler::UI_PIXELS*size);
}


// --- Interface text --------------------------------------------------------------------------
// Menus, notices, and the text over a book are set as a book's text is (TextSetter): each
// character in a face that has it, words shaped, and the line in the bidirectional
// algorithm's order. Only the style they start from differs: the menu font, or over a book
// its font; and the context is the interface's language.

static std::string toUtf8(const std::vector<int> &codes, size_t from, size_t to)
{
    std::string out;
    for (size_t i = from; i < to; i++) {
        uint32_t c = codes[i];
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) { out += (char)(0xC0 | c >> 6); out += (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { out += (char)(0xE0 | c >> 12); out += (char)(0x80 | (c >> 6 & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
        else { out += (char)(0xF0 | c >> 18); out += (char)(0x80 | (c >> 12 & 0x3F)); out += (char)(0x80 | (c >> 6 & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
    }
    return out;
}

FontHandler::TextStyle Renderer::uiStyle(int pixels, bool bold)
{
    FontHandler::TextStyle style;
    style.family = fontHandler.uiFamily;
    style.pixels = pixels;
    style.bold = bold;
    return style;
}

FontHandler::TextStyle Renderer::titleStyle(int pixels)
{
    FontHandler::TextStyle style;
    style.family = fontHandler.familyIndex(FontHandler::TITLE_FAMILY);
    style.pixels = pixels;
    return style;
}

FontHandler::TextStyle Renderer::bookTextStyle(bool bold)
{
    // In safe boot, without the book font, it is the menus' text at the book's size.
    if (!bookTextInBookFont()) return uiStyle(bookPixels(), bold);
    FontHandler::TextStyle style;
    style.family = FontHandler::BOOK_FAMILY;
    style.pixels = bookPixels();
    style.bold = bold;
    return style;
}

TextContext Renderer::interfaceContext(const FontHandler::TextStyle &style)
{
    // The interface's language, looked up again only when it changes.
    static std::string language;
    static int orthography = -1;
    if (language != Translation::current()) {
        language = Translation::current();
        orthography = Orthography::find(language.c_str());
    }
    TextContext context;
    context.language = language.c_str();
    context.orthography = orthography;
    const FontHandler::fontFamily *family = style.family >= 0 ? fontHandler.familyAt(style.family) : nullptr;
    context.fontClass = family && family->fontClass >= OutlineFont::SERIF && family->fontClass <= OutlineFont::MONOSPACE
                            ? family->fontClass : OutlineFont::SANS_SERIF;
    return context;
}

// The text's bidirectional classes, and whether any asks for the algorithm.
static bool textClasses(const std::vector<int> &codes, size_t from, size_t to, std::vector<Bidi::Class> &classes)
{
    bool bidi = false;
    classes.resize(to - from);
    for (size_t i = from; i < to; i++) {
        classes[i - from] = Bidi::classOf(codes[i]);
        bidi |= Bidi::needsResolving(classes[i - from]);
    }
    return bidi;
}

void Renderer::setText(const std::vector<int> &codes, const FontHandler::TextStyle &style, std::vector<TextCharacter> &chars)
{
    TextContext context = interfaceContext(style);
    size_t n = codes.size();
    std::vector<Bidi::Class> classes;
    if (textClasses(codes, 0, n, classes)) {
        // A paragraph of its own, its direction its first strong letter's (rules P2, P3).
        context.base = Bidi::firstStrongLevel(classes.data(), 0, n, 0);
        context.alwaysResolve = true;
    }
    chars.assign(n, TextCharacter());
    for (size_t k = 0; k < n; k++) {
        chars[k].index = codes[k];
        chars[k].style = style;
        text.chooseFace(chars[k], context);
        text.finish(chars[k]);
    }
    // Words, between spaces and where East Asian text may break, shaped as a book's are.
    std::vector<TextCharacter> rest;
    for (size_t a = 0; a < n;) {
        if (codes[a] == ' ') { a++; continue; }
        size_t b = a + 1;
        while (b < n && codes[b] != ' ' && !breakBetween(codes[b - 1], codes[b])) b++;
        rest.assign(chars.begin() + a + 1, chars.begin() + b);
        if (text.shapeWord(codes, a, b, context, chars[a], rest)) std::copy(rest.begin(), rest.end(), chars.begin() + a + 1);
        a = b;
    }
}

int Renderer::textLineWidth(const std::vector<TextCharacter> &chars)
{
    int width = 0;
    for (const TextCharacter &c : chars) width += text.width(c);
    return width;
}

bool Renderer::mirroring() const
{
    if (unmirrored || !Translation::rightToLeft()) return false;
    Device &device = Device::getInstance();
    // The menus, and the in-book menu over a book's page.
    return device.state == Device::State::Menu ||
           (device.state == Device::State::Reading && device.reader && device.reader->state == Reader::State::BookMarkMenu);
}

int Renderer::drawTextLine(int x, int baseline, const std::vector<int> &codes, const std::vector<TextCharacter> &chars, bool color, int direction)
{
    size_t n = chars.size();
    std::vector<Bidi::Class> classes;
    // Text of one direction is drawn as it is, unless the paragraph may be right to left,
    // where its marks are mirrored (rule L4).
    if (!textClasses(codes, 0, n, classes) && direction == 0) {
        for (const TextCharacter &c : chars) x += text.draw(x, baseline, c, false, color);
        return x;
    }
    std::vector<uint32_t> points(codes.begin(), codes.end());
    std::vector<uint8_t> levels(n);
    // Rules P2 and P3 find the direction from the first strong letter; with none, as in a
    // mark alone, it is the one given.
    bool strong = std::any_of(classes.begin(), classes.end(), [](Bidi::Class c) { return c == Bidi::L || c == Bidi::R || c == Bidi::AL; });
    int paragraph = Bidi::resolve(classes.data(), points.data(), n, strong ? -1 : direction, levels.data());
    Bidi::lineLevels(classes.data(), 0, n, paragraph, levels.data());
    std::vector<uint32_t> order;
    Bidi::visualOrder(levels.data(), 0, n, order);
    for (uint32_t i : order) x += text.draw(x, baseline, chars[i], levels[i] & 1, color);
    return x;
}

// The most characters of interface text a line is set for: more than any line holds, at the
// smallest size. Set whole, a long text made an array of all its characters (60 bytes each),
// 90 KB for a book's title of 1,500, and wrapping it set the rest again for each line. A
// text's width is its first LINE_MOST's, wider than any room; what is drawn past them would
// be past the page's edge.
static constexpr size_t LINE_MOST = 128;

int Renderer::textWidthIn(const std::string &utf8, const FontHandler::TextStyle &style)
{
    std::vector<int> codes;
    utf8ToCodePoints(utf8, codes, LINE_MOST);
    std::vector<TextCharacter> chars;
    setText(codes, style, chars);
    return textLineWidth(chars);
}

int Renderer::drawTextIn(int x, int baseline, const std::string &utf8, const FontHandler::TextStyle &style, bool color)
{
    std::vector<int> codes;
    utf8ToCodePoints(utf8, codes, LINE_MOST);
    std::vector<TextCharacter> chars;
    setText(codes, style, chars);
    if (!mirroring()) return drawTextLine(x, baseline, codes, chars, color);
    // Mirrored, the text's box is placed from the page's other side, and it reads right to
    // left unless its own letters say otherwise.
    int width = textLineWidth(chars);
    drawTextLine(mirrorX(x, width), baseline, codes, chars, color, 1);
    return x + width;
}

// Whether text may be cut before codes[i]: not before a mark or a variation selector, nor on
// either side of a joiner, so a letter keeps its marks.
static bool cuttable(const std::vector<int> &codes, size_t i)
{
    if (i == 0 || i >= codes.size()) return true;
    int c = codes[i];
    if (c == 0x200D || codes[i - 1] == 0x200D || (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0xE0100 && c <= 0xE01EF)) return false;
    switch (hb_unicode_general_category(hb_unicode_funcs_get_default(), c)) {
    case HB_UNICODE_GENERAL_CATEGORY_NON_SPACING_MARK: case HB_UNICODE_GENERAL_CATEGORY_SPACING_MARK:
    case HB_UNICODE_GENERAL_CATEGORY_ENCLOSING_MARK:
        return false;
    default:
        return true;
    }
}

std::string Renderer::fitText(const std::string &utf8, const FontHandler::TextStyle &style, int width)
{
    // Longer than a line could be, it is cut: only its beginning is read and set.
    std::vector<int> codes;
    utf8ToCodePoints(utf8, codes, LINE_MOST + 1);
    bool longer = codes.size() > LINE_MOST;
    if (longer) codes.resize(LINE_MOST);
    std::vector<TextCharacter> chars;
    setText(codes, style, chars);
    if (!longer && textLineWidth(chars) <= width) return utf8;
    int ellipsis = textWidthIn("…", style);
    // The longest beginning that fits with the ellipsis after it, cut where a letter keeps
    // its marks: first by the characters' widths (a shaped word's on its first character, so
    // a cut inside one is measured long), then set to be sure.
    size_t k = 0;
    int used = 0;
    while (k < chars.size() && used + text.width(chars[k]) + ellipsis <= width) used += text.width(chars[k++]);
    for (;; k--) {
        while (k > 0 && (!cuttable(codes, k) || codes[k - 1] == ' ')) k--;
        if (k == 0 || textWidthIn(toUtf8(codes, 0, k) + "…", style) <= width) break;
    }
    return toUtf8(codes, 0, k) + "…";
}

// Wrapped, the text is read a line's worth at a time (LINE_MOST and one more characters, from
// where the last line ended), and into at most as many lines as a page holds, the last ending
// in an ellipsis when the text goes on: a title of any length costs what a page shows.
std::vector<std::string> Renderer::wrapText(const std::string &utf8, const FontHandler::TextStyle &style, int width)
{
    const size_t mostLines = std::max(1, EPD_WIDTH / std::max(1, (int)style.pixels));
    std::string_view rest(utf8);
    std::vector<int> codes;
    std::vector<TextCharacter> chars;
    size_t n = 0;
    bool more = false;   // the text goes on past the characters read
    // The characters from where a line begins, as many as a line could hold and one more.
    auto read = [&]() {
        size_t bytes = utf8ToCodePoints(rest, codes, LINE_MOST + 1);
        n = codes.size();
        more = bytes < rest.size();
        return bytes;
    };
    // The width of codes[from, to), less the spaces it ends with; past LINE_MOST characters,
    // wider than any line, unmeasured.
    auto measure = [&](size_t from, size_t to) {
        while (to > from && codes[to - 1] == ' ') to--;
        if (to - from > LINE_MOST) return INT_MAX;
        std::vector<int> part(codes.begin() + from, codes.begin() + to);
        setText(part, style, chars);
        return textLineWidth(chars);
    };
    // Where a line may break before codes[i]: after spaces, and where East Asian text may
    // (2); as a last resort, between the clusters of a script written without spaces (1).
    auto opportunity = [&](size_t i) {
        if (i == 0 || i >= n) return 0;
        if ((codes[i - 1] == ' ' && codes[i] != ' ') || breakBetween(codes[i - 1], codes[i])) return 2;
        return TextSetter::clusterBoundary(codes[i - 1], codes[i]) ? 1 : 0;
    };
    // The bytes codes[0, k) took, as they are read again.
    auto bytesOf = [&](size_t k) {
        std::vector<int> again;
        size_t bytes = utf8ToCodePoints(rest, again, k);
        return std::max<size_t>(bytes, 1);
    };
    std::vector<std::string> lines;
    while (!rest.empty()) {
        read();
        size_t start = 0;
        while (start < n && codes[start] == ' ') start++;
        if (start >= n && !more) break;
        if (start > 0) {
            rest.remove_prefix(std::min(rest.size(), bytesOf(start)));
            continue;
        }
        if (n == 0) break;
        bool last = lines.size() + 1 >= mostLines;
        if (!more && measure(0, n) <= width) {
            lines.push_back(toUtf8(codes, 0, n));
            break;
        }
        if (last) {
            // The page holds no more: what is left, shortened, ends with an ellipsis. fitText
            // sets the line again itself, so the measured one's characters (a block of up to
            // LINE_MOST, 5.5 KB) go first.
            std::vector<TextCharacter>().swap(chars);
            lines.push_back(fitText(toUtf8(codes, 0, std::min(n, LINE_MOST)) + "…", style, width));
            break;
        }
        size_t word = 0, cluster = 0;
        for (size_t i = 1; i < n && i <= LINE_MOST; i++) {
            int kind = opportunity(i);
            if (!kind) continue;
            if (measure(0, i) > width) break;
            (kind == 2 ? word : cluster) = i;
        }
        size_t end = word ? word : cluster;
        if (!end) {
            // Not even the first word fits: it is shortened, as above.
            end = 1;
            while (end < n && opportunity(end) != 2) end++;
            std::vector<TextCharacter>().swap(chars);
            lines.push_back(fitText(toUtf8(codes, 0, end), style, width));
        } else {
            size_t kept = end;
            while (kept > 0 && codes[kept - 1] == ' ') kept--;
            lines.push_back(toUtf8(codes, 0, kept));
        }
        rest.remove_prefix(std::min(rest.size(), bytesOf(end)));
    }
    return lines;
}

int Renderer::uiTextWidth(const std::string &utf8String, bool bold, int pixels)
{
    return textWidthIn(utf8String, uiStyle(pixels, bold));
}

int Renderer::drawUiCharacter(int x, int baseline, int codepoint, int pixels, bool bold, bool color)
{
    return drawTextIn(x, baseline, toUtf8({codepoint}, 0, 1), uiStyle(pixels, bold), color) - x;
}

void Renderer::drawUiText(int x, int baseline, const std::string &utf8String, int pixels, bool bold, bool color)
{
    drawTextIn(x, baseline, utf8String, uiStyle(pixels, bold), color);
}

int Renderer::uiPixels()
{
    return std::max(8, Device::getInstance().deviceSettings.menuPixels);
}

int Renderer::bookPixels()
{
    return bookTextSize > 0 ? bookTextSize : std::max(8, fontHandler.currentFont.pixels);
}

std::string Renderer::fitUiText(std::string text, bool bold, int pixels, int width)
{
    return fitText(text, uiStyle(pixels, bold), width);
}

std::vector<std::string> Renderer::wrapUiText(const std::string &text, bool bold, int pixels, int width)
{
    return wrapText(text, uiStyle(pixels, bold), width);
}

bool Renderer::bookTextInBookFont()
{
    return !fontHandler.uniFontEnabled && fontHandler.outline.isOpen();
}

void Renderer::bookTextMetrics(int &ascender, int &descender, int &lineHeight)
{
    fontHandler.uiLineMetrics(bookPixels(), ascender, descender, lineHeight);
    if (bookTextInBookFont()) {
        ascender = fontHandler.outline.ascender;
        descender = fontHandler.outline.descender;
        lineHeight = fontHandler.outline.lineHeight;
    }
}

int Renderer::bookTextWidth(const std::string &utf8String, bool bold)
{
    return textWidthIn(utf8String, bookTextStyle(bold));
}

void Renderer::drawBookText(int x, int baseline, const std::string &utf8String, bool bold, bool color)
{
    drawTextIn(x, baseline, utf8String, bookTextStyle(bold), color);
}

std::string Renderer::fitBookText(std::string text, bool bold, int width)
{
    return fitText(text, bookTextStyle(bold), width);
}

int Renderer::faceTextWidth(OutlineFont &face, const std::string &utf8String)
{
    int width = 0;
    for (int c : utf8ToCodePoints(utf8String)) {
        if (c != ' ' && !face.hasGlyph(c)) return -1;
        width += face.advance(c);
    }
    return width;
}

int Renderer::drawFaceText(OutlineFont &face, int x, int baseline, const std::string &utf8String, bool color)
{
    std::vector<int> text = utf8ToCodePoints(utf8String);
    for (int c : text)
        if (c != ' ' && !face.hasGlyph(c)) return -1;
    if (mirroring()) x = mirrorX(x, faceTextWidth(face, utf8String));
    int start = x;
    for (int c : text) {
        const OutlineFont::Glyph &glyph = face.glyph(c, true);
        // Drawn again as drawOutlineGlyph draws it, which inks as inkLevel does.
        if (recordInto(framebuffer)) DisplayList::glyph(&face, c, false, true, x, baseline, false, false, 1, color);
        for (int r = 0; r < glyph.rows; r++)
            for (int col = 0; col < glyph.width; col++) {
                int level = glyph.level(r, col);
                if (level) inkLevel(x + glyph.left + col, baseline + glyph.top - 1 - r, level, color);
            }
        x += glyph.advance;
    }
    return x - start;
}

void Renderer::drawNamePicture(const FontHandler::NamePicture &picture, int x, int baseline, bool color)
{
    // Rows run down from the top, as a glyph's do: row r is at baseline + top - 1 - r.
    x = mirrorX(x + picture.left, picture.width) - picture.left;
    if (recordInto(framebuffer)) DisplayList::raw(x + picture.left, baseline + picture.top - picture.rows, picture.width, picture.rows);
    for (int r = 0; r < picture.rows; r++)
        for (int col = 0; col < picture.width; col++) {
            int level = picture.level(r, col);
            if (level) inkLevel(x + picture.left + col, baseline + picture.top - 1 - r, level, color);
        }
}

// Text in the status line. Over a book, it is set as the book's body text is, in the same
// face (Unifont, in safe boot), a little smaller than the text, as a printed book sets its
// folios; its height, which pagination counts on before any chapter is read, is the reader's
// font's at that size, a tall face. On menu pages, it is the interface font at the menu size.
struct StatusText {
    Renderer *renderer;
    bool book;
    int pixels, ascender, descender;
    FontHandler::TextStyle style;

    StatusText(Renderer *renderer, bool overBook) : renderer(renderer), book(overBook)
    {
        int lineHeight;
        pixels = overBook ? std::max(8, renderer->bookPixels() * 85 / 100) : renderer->uiPixels();
        if (book) {
            style.pixels = pixels;
            renderer->fontHandler.textMetrics(style, ascender, descender, lineHeight);
            style.family = renderer->fontHandler.statusFamily;
        }
        else renderer->fontHandler.uiLineMetrics(pixels, ascender, descender, lineHeight);
    }
    // Italics, over a book only (the menus' text is upright).
    FontHandler::TextStyle shaped(bool italic)
    {
        if (!book) return renderer->uiStyle(pixels, false);
        FontHandler::TextStyle shape = style;
        shape.italic = italic;
        return shape;
    }
    int width(const std::string &text, bool italic = false)
    {
        return renderer->textWidthIn(text, shaped(italic));
    }
    int draw(int x, int baseline, const std::string &text, bool color = true, bool italic = false)
    {
        return renderer->drawTextIn(x, baseline, text, shaped(italic), color);
    }
    // Draw the text outlined in white, to stand out over an image; returns where it ends.
    int drawOutlined(int x, int baseline, const std::string &text, bool italic = false)
    {
        draw(x - 1, baseline, text, false, italic);
        draw(x + 1, baseline, text, false, italic);
        draw(x, baseline - 1, text, false, italic);
        draw(x, baseline + 1, text, false, italic);
        return draw(x, baseline, text, true, italic);
    }
    // Returns the height of the digits, which the battery matches.
    int digitHeight()
    {
        FontHandler::TextStyle digits = shaped(false);
        if (!renderer->fontHandler.hasTextGlyph('0', digits)) return ascender * 3 / 4;
        bool realBold, realItalic;
        int scale;
        OutlineFont &face = renderer->fontHandler.textFace(digits, realBold, realItalic, scale);
        return face.glyph('0').top * scale;
    }
    int height() { return std::max(GLYPH_HEIGHT, ascender - descender + 2); }
};

int Renderer::statusHeight()
{
    return StatusText(this, true).height();
}

// A board of one page shows the menus' status line across its top, as the menus' bottom row
// holds ↩ and ⌄; on the Diptyx it is at the foot of the menus' second page, taking no room
// from the first.
int Renderer::menuStatusHeight()
{
    return BOARD_PAGES == 1 ? StatusText(this, false).height() : 0;
}

// Draw a message centered in a white band across the bottom of the page, like the notices
// over the engravings. width and height return the band's size.
// Standby's band, laid out as the power-off notice's is: across the bottom of the page, a rule
// along its top, its message, and below it a key over the power button, which leaves standby,
// named for what it does there.
void Renderer::drawStandbyBand(const std::string &message, int &width, int &height)
{
    int pixels = uiPixels(), ascender, descender, lineHeight;
    fontHandler.uiLineMetrics(pixels, ascender, descender, lineHeight);
    int pad = std::max(4, pixels / 2);
    int side = 2 * GLYPH_WIDTH;   // the notices' margin
    static const char *const key = "Resume";
    int keyWidth = uiTextWidth(key, true, pixels) + 4 * pad, keyHeight = lineHeight + 2 * pad;
    width = EPD_HEIGHT;
    height = 2 * pad + lineHeight + keyHeight + pad;
    drawRectangle(0, 0, width, height, false);
    drawRectangle(side, height - 1, width - 2 * side, 1, true);
    drawUiText((width - uiTextWidth(message, true, pixels)) / 2, height - pad - ascender, message, pixels, true);
    int x = POWER_BUTTON_X - keyWidth / 2;   // centered over the button, as power-off's key is
    drawPaddedBox(x, pad, keyWidth, keyHeight, 1, true);
    drawUiText(x + 2 * pad, 2 * pad - descender, key, pixels, true);
}

void Renderer::drawString(int x, int y,std::string textString, int size, bool bold,bool italics,bool color)
{
    int stringSize = (int) textString.length();
    int* intArray = new int[stringSize];
    int utf8StringSize = utf8ToCodePoints(textString.c_str(), intArray, stringSize);

    int currentCharacterX = x;
    for(int i=0;i<utf8StringSize;i++)
    {   
        currentCharacterX += this->drawCharacter(currentCharacterX,y,intArray[i],bold,italics,size,color);
    }
    delete[] intArray;
}

void Renderer::drawString(int x, int y, std::vector<int> intArray, int size, std::vector<int> boldMask,std::vector<int> italicsMask,bool color,bool uniFont)
{
    int currentCharacterX = x;
    for(int i=0;i<intArray.size();i++)
    {   
        currentCharacterX += this->drawCharacter(currentCharacterX,y,intArray[i],boldMask[i],italicsMask[i],size,color,uniFont);
    }
}


// As drawPixel over the rectangle, clipped to the page, a byte of eight rows at a time: a
// column of the page (one x) is a run of bytes (drawPixel's layout). A menu's highlight was
// 24,000 calls of drawPixel.
void Renderer::drawRectangle(int startx, int starty, int lengthx, int lengthy, bool ink)
{
    if (!framebuffer) return;
    int x0 = std::max(startx, 0), x1 = std::min(startx + lengthx, (int)EPD_HEIGHT);
    int y0 = std::max(starty, 0), y1 = std::min(starty + lengthy, (int)EPD_WIDTH);
    if (x0 >= x1 || y0 >= y1) return;
    if (recordInto(framebuffer)) DisplayList::rect(x0, y0, x1 - x0, y1 - y0, ink);
    // The rows as flipped rows, bits counted from the top of each byte.
    int first = (EPD_WIDTH - 1) - (y1 - 1), last = (EPD_WIDTH - 1) - y0;
    int firstByte = first >> 3, lastByte = last >> 3;
    unsigned char firstMask = 0xFF >> (first & 7), lastMask = (unsigned char)(0xFF << (7 - (last & 7)));
    for (int x = x0; x < x1; x++) {
        unsigned char *column = framebuffer + ((EPD_HEIGHT - 1) - x) * (EPD_WIDTH / 8);
        for (int b = firstByte; b <= lastByte; b++) {
            unsigned char mask = 0xFF;
            if (b == firstByte) mask &= firstMask;
            if (b == lastByte) mask &= lastMask;
            if (ink) { column[b] |= mask; if (!BOARD_ONE_PLANE) column[PLANE_BYTES + b] |= mask; }
            else { column[b] &= ~mask; if (!BOARD_ONE_PLANE) column[PLANE_BYTES + b] &= ~mask; }
        }
    }
}

void Renderer::drawPaddedBox(int startx, int starty, int lengthx, int lengthy, int padding, bool value)
{
    if (!value) {
        // Just fill the whole box
        drawUiRectangle(startx, starty, lengthx, lengthy, true);
    } else {
        // Draw the border as four strips
        // Top
        drawUiRectangle(startx, starty, lengthx, padding, true);
        // Bottom
        drawUiRectangle(startx, starty + lengthy - padding, lengthx, padding, true);
        // Left
        drawUiRectangle(startx, starty + padding, padding, lengthy - 2 * padding, true);
        // Right
        drawUiRectangle(startx + lengthx - padding, starty + padding, padding, lengthy - 2 * padding, true);
    }
}

void Renderer::drawBitmap(const Engraving *engraving)
{
    if (!engraving) return;
    ProfileSpan span(PROFILE_ENGRAVING);
    Art::Picture picture = engraving->picture;
    // A vignette's page fills the page from its top; the logo is centered across it, a little
    // above its middle, clear of a band below.
    if (Art::width(picture) >= EPD_HEIGHT) drawPicture(picture, 0, EPD_WIDTH - 1);
    else drawPicture(picture, (EPD_HEIGHT - Art::width(picture)) / 2, EPD_WIDTH * 3 / 5 + Art::height(picture) / 2);
}

void Renderer::drawBitmap(const Engraving *engraving, int x, int top)
{
    if (engraving) drawPicture(engraving->picture, x, top);
}

void Renderer::drawInset(const Engraving *engraving)
{
    // A menu without one, such as a level of the font picker, leaves the right page empty.
    if (!engraving) return;
    drawBitmap(engraving, (EPD_HEIGHT - INSET_WIDTH) / 2, (EPD_WIDTH + INSET_HEIGHT) / 2);
}

void Renderer::drawPixel(int x, int y, bool ink)
{
    if (!framebuffer) return;
    if (x < 0 || x >= EPD_HEIGHT) return;
    if (y < 0 || y >= EPD_WIDTH) return;

    int flippedX = (EPD_HEIGHT - 1) - x;
    int flippedY = (EPD_WIDTH  - 1) - y;

    int byteLoc = (flippedY / 8) + flippedX * (EPD_WIDTH / 8);
    int bitLoc = 7 - (flippedY % 8);

    if (capturing.on) {
        if (uint8_t *level = capturing.at(x, y)) *level = ink ? 3 : 0;
        return;
    }
    if (recordInto(framebuffer)) DisplayList::rect(x, y, 1, 1, ink);
    // Both planes: black or white.
    if (ink) {
        framebuffer[byteLoc] |= (1 << bitLoc);
        if (!BOARD_ONE_PLANE) framebuffer[PLANE_BYTES + byteLoc] |= (1 << bitLoc);
    } else {
        framebuffer[byteLoc] &= ~(1 << bitLoc);
        if (!BOARD_ONE_PLANE) framebuffer[PLANE_BYTES + byteLoc] &= ~(1 << bitLoc);
    }
}

void Renderer::moveRowsDown(int from, int to, int rows)
{
    if (!framebuffer) return;
    if (recordInto(framebuffer)) DisplayList::moveRows(from, to, rows);
    // Page row p is the framebuffer's row EPD_WIDTH - p (drawImage).
    for (int p = to - 1; p >= from; p--)
        for (int x = 0; x < EPD_HEIGHT; x++) drawLevel(x, EPD_WIDTH - (p + rows), levelAt(x, EPD_WIDTH - p));
    for (int p = from; p < from + rows && p < to + rows; p++)
        for (int x = 0; x < EPD_HEIGHT; x++) drawLevel(x, EPD_WIDTH - p, 0);
}

void Renderer::copyRect(const unsigned char *source, int sourceX, int sourceY, int width, int height, int x, int y)
{
    unsigned char *target = framebuffer;
    if (!target || !source) return;
    // A picture's pixels, which the display list keeps as drawn.
    if (recordInto(target)) DisplayList::raw(x, EPD_WIDTH - (y + height) + 1, width, height);   // drawPixel's y
    for (int r = 0; r < height; r++)
        for (int c = 0; c < width; c++) {
            framebuffer = const_cast<unsigned char *>(source);
            int level = levelAt(sourceX + c, EPD_WIDTH - (sourceY + r));
            framebuffer = target;
            if (level) drawLevel(x + c, EPD_WIDTH - (y + r), level);
        }
    framebuffer = target;
}

int Renderer::levelAt(int x, int y) const
{
    if (!framebuffer || x < 0 || x >= EPD_HEIGHT || y < 0 || y >= EPD_WIDTH) return 0;
    int flippedX = (EPD_HEIGHT - 1) - x;
    int flippedY = (EPD_WIDTH  - 1) - y;
    int byteLoc = (flippedY / 8) + flippedX * (EPD_WIDTH / 8);
    unsigned char bit = 1 << (7 - (flippedY % 8));
    // One plane holds whether the pixel reaches the threshold, as if black.
    if (BOARD_ONE_PLANE) return (framebuffer[byteLoc] & bit) ? 3 : 0;
    bool low = framebuffer[byteLoc] & bit, high = framebuffer[PLANE_BYTES + byteLoc] & bit;
    return low ? (high ? 3 : 2) : (high ? 1 : 0);
}

void Renderer::inkLevel(int x, int y, int level, bool color)
{
    if (level <= 0) return;
    if (BOARD_ONE_PLANE) {
        // The threshold's plane alone: darkened to the level, or lightened to its inverse.
        if (color ? level >= threshold : 3 - level < threshold) drawLevel(x, y, color ? 3 : 0);
        return;
    }
    int now = levelAt(x, y);
    drawLevel(x, y, color ? std::max(now, level) : std::min(now, 3 - level));
}

void Renderer::drawLevel(int x, int y, int level)
{
    if (!framebuffer) return;
    if (x < 0 || x >= EPD_HEIGHT) return;
    if (y < 0 || y >= EPD_WIDTH) return;
    if (capturing.on) {
        if (uint8_t *at = capturing.at(x, y)) *at = (uint8_t)level;
        return;
    }
    int flippedX = (EPD_HEIGHT - 1) - x;
    int flippedY = (EPD_WIDTH  - 1) - y;
    int byteLoc = (flippedY / 8) + flippedX * (EPD_WIDTH / 8);
    unsigned char bit = 1 << (7 - (flippedY % 8));
    if (BOARD_ONE_PLANE) {
        if (level >= threshold) framebuffer[byteLoc] |= bit; else framebuffer[byteLoc] &= ~bit;
        return;
    }
    // Low plane: dark gray and black; high plane: light gray and black.
    bool low = level >= 2, high = level == 1 || level == 3;
    if (low) framebuffer[byteLoc] |= bit; else framebuffer[byteLoc] &= ~bit;
    if (high) framebuffer[PLANE_BYTES + byteLoc] |= bit; else framebuffer[PLANE_BYTES + byteLoc] &= ~bit;
}

// A bookmarked page's dog-ear, the page's top right corner folded down and curling up, drawn
// for the board's panel by art/dogear.5c (make_art.py; its size in art/dogears): a width
// and a height (two bytes each, least significant first), then a byte a pixel, rows from the
// top, its top right pixel on the page's. A byte's low two bits are an ink, 0 white to 3
// black, and the next two what it does: 0 nothing, 1 the page's pixel replaced (the flap,
// and the corner folded away, so no text shows through them), 2 darkened to the ink (the
// shadow, which the text shows through). Removing the mark draws the page again.
#if defined(DIPTYX_BOARD_X3)
extern const uint8_t dogEar[] asm("_binary_dogear_x3_bin_start");
#else
extern const uint8_t dogEar[] asm("_binary_dogear_diptyx_bin_start");
#endif

void Renderer::drawBookMark(unsigned char* framebuffer,bool ink)
{
    this->framebuffer = framebuffer;
    if (!ink || !framebuffer) return;
    if (recordInto(framebuffer)) DisplayList::dogEar();
    drawDogEar();
}

void Renderer::drawDogEar()
{
    int width = dogEar[0] | dogEar[1] << 8, height = dogEar[2] | dogEar[3] << 8;
    const uint8_t *pixel = dogEar + 4;
    for (int r = 0; r < height; r++)
        for (int c = 0; c < width; c++, pixel++) {
            int x = EPD_HEIGHT - width + c, y = EPD_WIDTH - 1 - r;   // y counts up from the bottom
            int level = *pixel & 3;
            switch (*pixel >> 2 & 3) {
            case 1:
                drawLevel(x, y, level);
                break;
            case 2:
                inkLevel(x, y, level, true);
                break;
            default:
                break;
            }
        }
}

void Renderer::drawPicture(Art::Picture picture, int x, int top)
{
    if (recordInto(framebuffer)) DisplayList::picture(picture, x, top);
    paintPicture(picture, x, top);
}

void Renderer::paintPicture(Art::Picture picture, int x, int top)
{
    const uint8_t *end, *run = pictureData(picture, &end);
    int width = run[0] | run[1] << 8, height = run[2] | run[3] << 8;
    int column = 0, row = 0;
    for (run += 4; run < end && row < height; run++) {
        int level = *run >> 6, length = (*run & 63) + 1;
        for (int i = 0; i < length; i++) {
            if (level) drawLevel(x + column, top - row, level);
            if (++column == width) {
                column = 0;
                row++;
            }
        }
    }
}

void Renderer::drawPageOverlay(unsigned char* framebuffer,int currentPage,int totalPages,bool pageEstimated,bool totalEstimated)
{
    this->framebuffer = framebuffer;
    if(!framebuffer || totalPages < 2 || fullBleed.count(framebuffer)) return;
    // The parts, each upright or in italics.
    std::vector<std::pair<std::string, bool>> parts;
    if(!Device::getInstance().deviceSettings.showPagePercentage)
        parts = {{std::to_string(currentPage), pageEstimated}, {"/", false}, {std::to_string(totalPages), totalEstimated}};
    else
        parts = {{std::to_string(((currentPage-1)*100) / (totalPages-1)) + "%", pageEstimated || totalEstimated}};
    StatusText text(this, true);
    int width = 0;
    for(const auto &[part, italic] : parts) width += text.width(part, italic);
    int x = (EPD_HEIGHT - width) / 2;
    for(const auto &[part, italic] : parts) x = text.drawOutlined(x, 1 - text.descender, part, italic);
}

void Renderer::drawVoltage(unsigned char* framebuffer,float voltage)
{
    this->framebuffer = framebuffer;
    if (!framebuffer) return;
    std::string voltageString = std::to_string(voltage).substr(0, 4) + "V";
    int voltageStringLength = voltageString.length();
    int coordx = EPD_HEIGHT - GLYPH_WIDTH/2 -  (GLYPH_WIDTH*(voltageStringLength/2+4));
    int coordy = 0;
    this->drawString(coordx,coordy,voltageString,1,false,false);
}

void Renderer::drawBattery(unsigned char* framebuffer,int level,bool overBook)
{
    this->framebuffer = framebuffer;
    if (!framebuffer || fullBleed.count(framebuffer)) return;
    // Over a book, the status line is the book's and keeps its places. Over the menus in a
    // right-to-left interface, its items are mirrored as the menus are: each in the place
    // across from its own, the battery still drawn as it is.
    struct Unmirrored {
        Renderer *r;
        bool on;
        Unmirrored(Renderer *r, bool on) : r(r), on(on) { if (on) r->unmirrored++; }
        ~Unmirrored() { if (on) r->unmirrored--; }
    } unmirror(this, overBook);
    auto rectangle = [&](int x, int y, int w, int h, bool ink) { drawUiRectangle(x, y, w, h, ink); };
    bool flip = mirroring();
    StatusText text(this, overBook);
    int pixels = text.pixels;
    // Over the menus of a board of one page, the line is across the top (menuStatusHeight).
    int band = text.height();
    int base = !overBook && BOARD_PAGES == 1 ? EPD_WIDTH - band : 0;
    int baseline = base + 1 - text.descender;
    // The battery is as tall as the percentage's digits and twice as wide, centered on them.
    int digits = text.digitHeight();
    const int height = std::max(9, digits), width = 2 * height, nub = std::max(2, height / 5);
    std::string levelString = std::to_string(level) + "%";
    // On USB power, a plug; while a computer is using the card (a 9P mount, an MTP session),
    // the USB trident. Both take the wider's room, drawn at its right, so the change moves
    // nothing.
    std::string mark = Ninep::inUse() || Mtp::inUse() ? "\uE1E0" : "🔌";
    // At the right, from the edge inward, equally spaced: the percentage, a battery filled
    // to the level, when USB is connected, the USB mark, and while Bluetooth runs, its
    // rune. Over
    // a menu, while Wi-Fi is online, its signal follows, a dot under three arcs filled as
    // far as its strength, and ⇅ while the web server runs.
    Device::usbState usb = Device::getInstance().usb_state;
    bool battery = Device::getInstance().deviceSettings.displayBattery;
    bool plugged = battery && usb == Device::usbState::Charging;
    bool wifi = !overBook && Wifi::online();
    bool serving = wifi && WebServer::running();
    int fan = std::min(band - 2, std::max(9, digits * 5 / 4)); // the arcs' outer radius
    int fanHalf = (int)(fan * 0.7072f + 0.5f);                 // and half their width
    int space = std::max(3, digits / 3);
    int x = EPD_HEIGHT - GLYPH_WIDTH/2;
    int levelX = 0, batteryX = 0, markX = 0, fanX = 0, servingX = 0;
    auto place = [&](int itemWidth) { x -= itemWidth; int at = x; x -= space; return at; };
    if (battery) {
        levelX = place(text.width(levelString));
        batteryX = place(width + nub);
    }
    if (plugged) {
        int slot = std::max(uiTextWidth("\uE1E0", false, pixels), uiTextWidth("🔌", false, pixels));
        markX = place(slot) + slot - uiTextWidth(mark, false, pixels);
    }
    // While Bluetooth runs (listening for a keyboard or connected to one), its rune.
    bool bluetooth = Bluetooth::running();
    int bluetoothX = 0;
    if (bluetooth) bluetoothX = place(uiTextWidth("\uE1A7", false, pixels));
    if (wifi) fanX = place(2 * fanHalf + 1) + fanHalf;
    if (serving) servingX = place(uiTextWidth("⇅", false, pixels));
    // Cleared from the leftmost the items reached when last drawn on this page too: an item
    // gone (the USB mark on unplugging) moves the rest right, and the place it left would
    // otherwise keep the old drawing (a second Bluetooth rune).
    // By frame, in a fixed table: a map made its nodes in whichever mode first drew a page.
    // Room for every frame (the reader's three spreads and the menus' pages).
    static struct { const unsigned char *frame; int left; } lastLeft[8];
    auto *last = std::find_if(std::begin(lastLeft), std::end(lastLeft), [&](const auto &l) { return l.frame == framebuffer; });
    int clearFrom = last == std::end(lastLeft) ? x : std::min(x, last->left);
    if (last == std::end(lastLeft))
        last = std::find_if(std::begin(lastLeft), std::end(lastLeft), [](const auto &l) { return l.frame == nullptr; });
    if (last == std::end(lastLeft)) last = std::begin(lastLeft);   // more frames than kept: the first's place
    *last = {framebuffer, x};
    rectangle(clearFrom, base, EPD_HEIGHT - clearFrom, band, false);
    if (serving) drawUiText(servingX, baseline, "⇅", pixels, false);
    if (wifi) {
        // The arcs span a right angle, opening upward from the dot, each pixel inked by
        // its distance from the dot's center. An arc beyond the signal's strength is gray,
        // every other pixel.
        int cx = fanX, y = baseline;
        int strength = Wifi::signalLevel(Wifi::lastRssi());
        float dot = fan * 0.2f, spacing = (fan - dot) / 3, gap = spacing * 0.4f;
        for (int dy = 0; dy < fan; dy++)
            for (int dx = -fan; dx <= fan; dx++) {
                float px = dx, py = dy + 0.5f, r = sqrtf(px * px + py * py);
                bool ink = r <= dot;
                for (int k = 1; k <= 3 && !ink && std::fabs(px) <= py + 0.5f; k++) {
                    float outer = dot + k * spacing, inner = outer - spacing + gap;
                    if (r >= inner && r <= outer) ink = k <= strength || (dx + dy) % 2 == 0;
                }
                if (ink) drawPixel(flip ? EPD_HEIGHT - 1 - (cx + dx) : cx + dx, y + dy, true);
            }
    }
    std::string clock = overBook ? "" : Device::getInstance().resting ? _("Standby") : Device::getInstance().clockText();
    if (!clock.empty()) {
        int clockWidth = text.width(clock);
        rectangle((EPD_HEIGHT - clockWidth) / 2 - GLYPH_WIDTH/2, base, clockWidth + GLYPH_WIDTH, band, false);
        text.draw((EPD_HEIGHT - clockWidth) / 2, baseline, clock);
    }
    int sunlightWidth = uiTextWidth("☼", false, pixels) + GLYPH_WIDTH;
    rectangle(0, base, sunlightWidth, band, false);
    if (battery) {
        text.draw(levelX, baseline, levelString);
        int y = baseline + (digits - height) / 2;
        // The battery, body and nub, in its place, mirrored or not, drawn the same way round.
        if (flip) batteryX = mirrorX(batteryX, width + nub);
        drawRectangle(batteryX, y, width, height, true);
        drawRectangle(batteryX + 1, y + 1, width - 2, height - 2, false);
        drawRectangle(batteryX + 2, y + 2, (width - 4) * std::min(std::max(level, 0), 100) / 100, height - 4, true);
        drawRectangle(batteryX + width, y + height / 4, nub, height - 2 * (height / 4), true);
    }
    if (plugged) drawUiText(markX, baseline, mark, pixels, false);
    if (bluetooth) drawUiText(bluetoothX, baseline, "\uE1A7", pixels, false);
    if(Device::getInstance().deviceSettings.sunlightMode) drawUiCharacter(GLYPH_WIDTH/2, baseline, 0x263C, pixels, false); // ☼
}

void Renderer::clearScreenBuffer(void)
{
    if (!framebuffer) return;
    if (DisplayList::recording(framebuffer)) DisplayList::clear();
    fullBleed.erase(this->framebuffer);
    for(int i=0;i<FRAME_BYTES;i++)
    {
        this->framebuffer[i] = 0x00;
    }
}

void Renderer::clearScreenBuffer(unsigned char* framebuffer)
{
    if (!framebuffer) return;
    if (DisplayList::recording(framebuffer)) DisplayList::clear();
    fullBleed.erase(framebuffer);
    for(int i=0;i<FRAME_BYTES;i++)
    {
        framebuffer[i] = 0x00;
    }
}

void Renderer::drawClearScreen(bool screenID)
{
    epd.Clear(screenID);
}

void Renderer::drawScreen(bool screenID)
{
    ESP_LOGE(TAG, "drawing screenbuffer");
    epd.DisplayPicture(screenID, this->framebuffer);
}

void Renderer::drawImage(Image& image,int startX, int startY)
{
    // Dithering allocates too; a picture that runs out of memory is left out of the page.
    try {
        drawImageUnguarded(image, startX, startY);
    } catch (const std::bad_alloc &) {
        Memory::report(image.path().c_str(), "out of memory drawing; the picture is left out");
    }
}

void Renderer::drawImageUnguarded(Image& image,int startX, int startY)
{
    if (!framebuffer) return;
    if (image.imageData.empty() || image.imageWidth == 0 || image.imageHeight == 0) {
    ESP_LOGE(TAG, "No image data available for drawing");
    return;
    }
    int w = image.imageWidth;
    int h = image.imageHeight;
    if (w >= EPD_HEIGHT && h >= EPD_WIDTH) fullBleed.insert(this->framebuffer);
    imagePixels += (long)w * h;
    // As drawLevel(x + startX, EPD_WIDTH - y - startY, level) for each pixel, clipped once:
    // a column of the image is a run of bits in one row of the frame's bytes, its pixel y at
    // bit y + startY - 1 of the row.
    const uint8_t *pixels = image.imageData.data();
    int firstX = std::max(0, -startX), endX = std::min(w, EPD_HEIGHT - startX);
    int firstY = std::max(0, 1 - startY), endY = std::min(h, EPD_WIDTH - startY + 1);
    // Kept as drawn, in black and white (Image::floydSteinbergDither), in every plane.
    if (recordInto(framebuffer)) DisplayList::raw(startX, EPD_WIDTH - startY - h + 1, w, h);   // drawPixel's y
    for (int x = firstX; x < endX; x++)
    {
        unsigned char *low = framebuffer + ((EPD_HEIGHT - 1) - (x + startX)) * (EPD_WIDTH / 8);
        if (BOARD_ONE_PLANE) {
            for (int y = firstY; y < endY; y++) {
                int bitY = y + startY - 1;
                unsigned char bit = 1 << (7 - (bitY & 7));
                if (255 - pixels[x + y * w] >= 128) low[bitY >> 3] |= bit; else low[bitY >> 3] &= ~bit;
            }
            continue;
        }
        unsigned char *high = low + PLANE_BYTES;
        for (int y = firstY; y < endY; y++)
        {
            int bitY = y + startY - 1;
            unsigned char bit = 1 << (7 - (bitY & 7));
            // The dither's levels: white 255, light gray 170, dark gray 85, black 0; the low
            // plane holds dark gray and black, the high plane light gray and black.
            int level = (255 - pixels[x + y * w] + 42) / 85;
            if (level >= 2) low[bitY >> 3] |= bit; else low[bitY >> 3] &= ~bit;
            if (level & 1) high[bitY >> 3] |= bit; else high[bitY >> 3] &= ~bit;
        }
    }
}


void Renderer::beginPicture(int startX, int startY, int w, int h)
{
    if (!framebuffer) return;
    if (w >= EPD_HEIGHT && h >= EPD_WIDTH) fullBleed.insert(this->framebuffer);
    imagePixels += (long)w * h;
    if (recordInto(framebuffer)) DisplayList::raw(startX, EPD_WIDTH - startY - h + 1, w, h);   // drawPixel's y
}

// As drawImageUnguarded sets a picture's pixel (x, row): the frame's row for column
// x + startX, at bit row + startY - 1.
void Renderer::drawPictureRow(int startX, int startY, int row, const uint8_t *levels, int w)
{
    if (!framebuffer) return;
    int bitY = row + startY - 1;
    if (bitY < 0 || bitY >= EPD_WIDTH) return;
    unsigned char bit = 1 << (7 - (bitY & 7));
    int firstX = std::max(0, -startX), endX = std::min(w, EPD_HEIGHT - startX);
    for (int x = firstX; x < endX; x++) {
        unsigned char *low = framebuffer + ((EPD_HEIGHT - 1) - (x + startX)) * (EPD_WIDTH / 8) + (bitY >> 3);
        if (BOARD_ONE_PLANE) {
            if (255 - levels[x] >= 128) *low |= bit; else *low &= ~bit;
            continue;
        }
        int level = (255 - levels[x] + 42) / 85;
        if (level >= 2) *low |= bit; else *low &= ~bit;
        if (level & 1) low[PLANE_BYTES] |= bit; else low[PLANE_BYTES] &= ~bit;
    }
}

void Renderer::fillPicture(int startX, int startY, int w, int h, uint8_t level)
{
    if (w <= 0 || h <= 0) return;
    std::vector<uint8_t> row(w, level);
    for (int y = 0; y < h; y++) drawPictureRow(startX, startY, y, row.data(), w);
}

void Renderer::deepSleep(void)
{
    epd.DeepSleep(true);
    epd.DeepSleep(false);
}

void Renderer::drawScreenPartial(bool screenID,int partialMinX,int partialMinY,int partialMaxX,int partialMaxY)
{
    ESP_LOGE(TAG, "drawing partial screenbuffer");
    epd.DisplayPicturePartial(screenID, this->framebuffer, partialMinX, partialMinY, partialMaxX, partialMaxY);
}

void Renderer::progressBarSpan(int &x, int &width)
{
    width = EPD_HEIGHT - 4*GLYPH_WIDTH;
    x = (EPD_HEIGHT - width)/2;
}

void Renderer::drawProgressBar(int y,int percent)
{
    // A bar filled to percent, as wide as a notice and two thirds as tall as the menu text.
    int startX, width;
    progressBarSpan(startX, width);
    int height = std::max(8, uiPixels() * 2 / 3);
    drawRectangle(startX, y, width, height, true);
    drawRectangle(startX + 1, y + 1, width - 2, height - 2, false);
    drawRectangle(startX + 2, y + 2, (width - 4) * std::min(std::max(percent, 0), 100) / 100, height - 4, true);
}

