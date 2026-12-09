#include <cmath>
#include "ninep.h"
#include "renderer.h"
#include "engravings.h"
#include "esp_log.h"
#include <string>
#include <vector>
#include <cstdint>
#include <unordered_map>
#include <cctype>
#include <algorithm>
#include "device.h"
#include "wifi.h"
#include "webServer.h"



static const char *TAG = "renderer";


static const std::unordered_map<std::string, int> htmlEntities = {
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
    output.clear();
    output.reserve(input.size()); // decoding never lengthens the text

    size_t i = 0;
    bool lastWasSpace = false;
    // Handle white space as the white-space property asks: kept as is, or collapsed.
    auto space = [&](int cp) {
        if (cp == 0x00A0) {
            output.push_back(cp);
            lastWasSpace = false;
        } else if (cp == '\r') {
        } else if (cp == '\n' && keepNewlines) {
            output.push_back('\n');
            lastWasSpace = true;
        } else if (keepSpaces) {
            output.push_back(cp == '\n' ? ' ' : cp);
            lastWasSpace = false;
        } else if (!lastWasSpace) {
            output.push_back(' ');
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
                    auto it = htmlEntities.find(entity);
                    if (it != htmlEntities.end()) {
                        codepoint = it->second;
                    }
                }

                if (codepoint != -1) {
                    if (codepoint == ' ' || codepoint == '\t' || codepoint == '\n' ||
                        codepoint == '\r' || codepoint == 0x00A0)
                    {
                        space(codepoint);
                    } else {
                        output.push_back(codepoint);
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
        output.push_back(cp);
        lastWasSpace = false;
        i++;
    }

}

std::vector<int> decodeHtmlEntities(const std::vector<int>& input, bool keepSpaces, bool keepNewlines) {
    std::vector<int> output;
    decodeHtmlEntities(input, output, keepSpaces, keepNewlines);
    return output;
}



void utf8ToCodePoints(std::string_view utf8, std::vector<int>& codepoints) {
    codepoints.clear();
    // A sequence cut short by the end of the text reads zeros for its missing bytes.
    auto at = [&](size_t k) -> uint8_t { return k < utf8.size() ? static_cast<uint8_t>(utf8[k]) : 0; };
    codepoints.reserve(utf8.size()); // at most one code point per byte, in one allocation

    size_t i = 0;
    while (i < utf8.size()) {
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
        int height = face.ascender + descent;
        for(int r=0;r<glyph.rows;r++)
        {
            int j = descent + glyph.top - 1 - r;
            int italicsOffset = (italics && !realItalic) ? (j-height/2)/2 : 0;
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
                int italicsOffset = (italics && !realItalic) ? (j-height/2)/2 : 0;
                for(int c=0;c<glyph.width;c++)
                    if(glyph.pixel(r,c)) drawRectangle(x+(glyph.left+c+italicsOffset+1)*scale,y+j*scale,scale,scale,color);
            }
        }
        return (glyph.advance + (bold && !realBold))*scale;
    }
}

int Renderer::drawTextCharacter(int x, int baseline, int index, const FontHandler::TextStyle &style, bool color)
{
    if (index == ' ' || index == 0x00A0) return fontHandler.textWidth(' ', style);
    if (index == 0x2003) return style.pixels > 0 ? style.pixels : fontHandler.currentFont.pixels; // an em space
    if (!fontHandler.hasTextGlyph(index, style))
    {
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
    const OutlineFont::Glyph &glyph = face.glyph(index);
    int height = face.ascender - face.descender;
    bool overstrike = style.bold && !realBold;
    for (int r = 0; r < glyph.rows; r++)
    {
        int k = glyph.top - 1 - r; // row above the baseline
        int slant = (style.italic && !realItalic) ? (k - face.descender - height / 2) / 2 : 0;
        for (int c = 0; c < glyph.width; c++)
        {
            if (!glyph.pixel(r, c)) continue;
            for (int pass = 0; pass <= overstrike; pass++)
                drawRectangle(x + (glyph.left + c + slant + pass) * scale, baseline + k * scale, scale, scale, color);
        }
    }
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

// Characters no interface font has come from Unifont, scaled by whole pixels to about the
// size.
static int fallbackScale(int pixels)
{
    return std::max(1, (pixels + 8) / 16);
}

int Renderer::uiTextWidth(const std::string &utf8String, bool bold, int pixels)
{
    int width = 0;
    for(int codepoint : utf8ToCodePoints(utf8String))
    {
        bool realBold;
        const OutlineFont::Glyph *glyph = fontHandler.uiGlyph(codepoint, bold, pixels, realBold);
        width += glyph ? glyph->advance + (bold && !realBold) : fontHandler.fallbackWidth(codepoint)*fallbackScale(pixels);
    }
    return width;
}

int Renderer::drawUiCharacter(int x, int baseline, int codepoint, int pixels, bool bold, bool color)
{
    bool realBold;
    const OutlineFont::Glyph *glyph = fontHandler.uiGlyph(codepoint, bold, pixels, realBold);
    if(glyph)
    {
        bool overstrike = bold && !realBold;
        for(int r=0;r<glyph->rows;r++)
            for(int c=0;c<glyph->width;c++)
                if(glyph->pixel(r,c))
                    for(int pass=0;pass<=overstrike;pass++) drawPixel(x + glyph->left + c + pass, baseline + glyph->top - 1 - r, color);
        return glyph->advance + overstrike;
    }
    const OutlineFont::Glyph &fallback = fontHandler.fallbackGlyph(codepoint);
    int scale = fallbackScale(pixels);
    for(int r=0;r<fallback.rows;r++)
        for(int c=0;c<fallback.width;c++)
            if(fallback.pixel(r,c)) drawRectangle(x + (fallback.left + c)*scale, baseline + (fallback.top - 1 - r)*scale, scale, scale, color);
    return fontHandler.fallbackWidth(codepoint)*scale;
}

void Renderer::drawUiText(int x, int baseline, const std::string &utf8String, int pixels, bool bold, bool color)
{
    for(int codepoint : utf8ToCodePoints(utf8String)) x += drawUiCharacter(x, baseline, codepoint, pixels, bold, color);
}

int Renderer::uiPixels()
{
    return std::max(8, Device::getInstance().deviceSettings.menuPixels);
}

int Renderer::bookPixels()
{
    return std::max(8, fontHandler.currentFont.pixels);
}

std::string Renderer::fitUiText(std::string text, bool bold, int pixels, int width)
{
    if (uiTextWidth(text, bold, pixels) <= width) return text;
    while (!text.empty() && uiTextWidth(text + "…", bold, pixels) > width) {
        // Drop the last whole UTF-8 character: its continuation bytes, then its lead byte.
        while (!text.empty() && (text.back() & 0xC0) == 0x80) text.pop_back();
        if (!text.empty()) text.pop_back();
    }
    return text + "…";
}

std::vector<std::string> Renderer::wrapUiText(const std::string &text, bool bold, int pixels, int width)
{
    std::vector<std::string> lines;
    std::string line;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find(' ', start);
        if (end == std::string::npos) end = text.size();
        std::string word = text.substr(start, end - start);
        std::string candidate = line.empty() ? word : line + " " + word;
        if (!line.empty() && uiTextWidth(candidate, bold, pixels) > width) {
            lines.push_back(line);
            line = word;
        }
        else line = candidate;
        start = end + 1;
    }
    if (!line.empty()) lines.push_back(line);
    for (auto &l : lines) l = fitUiText(l, bold, pixels, width); // a word wider than the line
    return lines;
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

// Returns the book font's glyph for a character, or nullptr to use the interface fonts.
// overstrike says whether bold must be synthesized.
static const OutlineFont::Glyph *bookTextGlyph(Renderer *renderer, int codepoint, bool bold, bool &overstrike)
{
    overstrike = false;
    if (!renderer->bookTextInBookFont()) return nullptr;
    bool realBold, realItalic;
    OutlineFont &face = renderer->fontHandler.outlineFace(bold, false, realBold, realItalic);
    if (!face.hasGlyph(codepoint)) return nullptr;
    overstrike = bold && !realBold;
    return &face.glyph(codepoint);
}

int Renderer::bookTextWidth(const std::string &utf8String, bool bold)
{
    int width = 0;
    for (int codepoint : utf8ToCodePoints(utf8String)) {
        bool overstrike;
        const OutlineFont::Glyph *glyph = bookTextGlyph(this, codepoint, bold, overstrike);
        if (glyph) width += glyph->advance + overstrike;
        else {
            bool realBold;
            const OutlineFont::Glyph *ui = fontHandler.uiGlyph(codepoint, bold, bookPixels(), realBold);
            width += ui ? ui->advance + (bold && !realBold) : fontHandler.fallbackWidth(codepoint) * fallbackScale(bookPixels());
        }
    }
    return width;
}

void Renderer::drawBookText(int x, int baseline, const std::string &utf8String, bool bold, bool color)
{
    for (int codepoint : utf8ToCodePoints(utf8String)) {
        bool overstrike;
        const OutlineFont::Glyph *glyph = bookTextGlyph(this, codepoint, bold, overstrike);
        if (!glyph) { x += drawUiCharacter(x, baseline, codepoint, bookPixels(), bold, color); continue; }
        for (int r = 0; r < glyph->rows; r++)
            for (int c = 0; c < glyph->width; c++)
                if (glyph->pixel(r, c))
                    for (int pass = 0; pass <= overstrike; pass++) drawPixel(x + glyph->left + c + pass, baseline + glyph->top - 1 - r, color);
        x += glyph->advance + overstrike;
    }
}

std::string Renderer::fitBookText(std::string text, bool bold, int width)
{
    if (bookTextWidth(text, bold) <= width) return text;
    while (!text.empty() && bookTextWidth(text + "…", bold) > width) {
        while (!text.empty() && (text.back() & 0xC0) == 0x80) text.pop_back();
        if (!text.empty()) text.pop_back();
    }
    return text + "…";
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
    int width(const std::string &text)
    {
        if (!book) return renderer->uiTextWidth(text, false, pixels);
        int width = 0;
        for (int codepoint : utf8ToCodePoints(text)) width += renderer->fontHandler.textWidth(codepoint, style);
        return width;
    }
    void draw(int x, int baseline, const std::string &text, bool color = true)
    {
        if (!book) {
            renderer->drawUiText(x, baseline, text, pixels, false, color);
            return;
        }
        for (int codepoint : utf8ToCodePoints(text)) x += renderer->drawTextCharacter(x, baseline, codepoint, style, color);
    }
    // Draw the text outlined in white, to stand out over an image.
    void drawOutlined(int x, int baseline, const std::string &text)
    {
        draw(x - 1, baseline, text, false);
        draw(x + 1, baseline, text, false);
        draw(x, baseline - 1, text, false);
        draw(x, baseline + 1, text, false);
        draw(x, baseline, text);
    }
    // Returns the height of the digits, which the battery matches.
    int digitHeight()
    {
        if (book) {
            if (!renderer->fontHandler.hasTextGlyph('0', style)) return ascender * 3 / 4;
            bool realBold, realItalic;
            int scale;
            OutlineFont &face = renderer->fontHandler.textFace(style, realBold, realItalic, scale);
            return face.glyph('0').top * scale;
        }
        bool realBold;
        const OutlineFont::Glyph *glyph = renderer->fontHandler.uiGlyph('0', false, pixels, realBold);
        return glyph ? glyph->top : ascender * 3 / 4;
    }
    int height() { return std::max(GLYPH_HEIGHT, ascender - descender + 2); }
};

int Renderer::statusHeight()
{
    return StatusText(this, true).height();
}

// Draw a message centered in a white band across the bottom of the page, like the notices
// over the engravings. width and height return the band's size.
void Renderer::drawStandbyBand(const std::string &message, int &width, int &height)
{
    int pixels = uiPixels(), ascender, descender, lineHeight;
    fontHandler.uiLineMetrics(pixels, ascender, descender, lineHeight);
    int pad = std::max(4, pixels / 2);
    width = EPD_HEIGHT;
    height = lineHeight + 2 * pad;
    drawRectangle(0, 0, width, height, false);
    drawUiText((width - uiTextWidth(message, true, pixels)) / 2, height - pad - ascender, message, pixels, true);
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


void Renderer::drawRectangle(int startx, int starty, int lengthx, int lengthy, bool ink)
{
    for(long i=0;i<lengthx;i++)
    {
        for(long j=0;j<lengthy;j++)
        {
            int coordx = startx + i;
            int coordy = starty + j;
            this->drawPixel(coordx,coordy,ink);
        }
    }
}

void Renderer::drawPaddedBox(int startx, int starty, int lengthx, int lengthy, int padding, bool value)
{
    if (!value) {
        // Just fill the whole box
        drawRectangle(startx, starty, lengthx, lengthy, true);
    } else {
        // Draw the border as four strips
        // Top
        drawRectangle(startx, starty, lengthx, padding, true);
        // Bottom
        drawRectangle(startx, starty + lengthy - padding, lengthx, padding, true);
        // Left
        drawRectangle(startx, starty + padding, padding, lengthy - 2 * padding, true);
        // Right
        drawRectangle(startx + lengthx - padding, starty + padding, padding, lengthy - 2 * padding, true);
    }
}

void Renderer::drawBitmap(const uint8_t *bits)
{
    for (int row = 0; row < EPD_WIDTH; row++)
        for (int x = 0; x < EPD_HEIGHT; x++)
            drawPixel(x, EPD_WIDTH - 1 - row, bits[row * (EPD_HEIGHT / 8) + x / 8] & (0x80 >> (x % 8)));
}

void Renderer::drawBitmap(const uint8_t *bits, int x, int top, int width, int height)
{
    for (int row = 0; row < height; row++)
        for (int column = 0; column < width; column++)
            drawPixel(x + column, top - row, bits[row * (width / 8) + column / 8] & (0x80 >> (column % 8)));
}

void Renderer::drawInset(const uint8_t *bits)
{
    drawBitmap(bits, (EPD_HEIGHT - INSET_WIDTH) / 2, (EPD_WIDTH + INSET_HEIGHT) / 2, INSET_WIDTH, INSET_HEIGHT);
}

void Renderer::drawPixel(int x, int y, bool ink)
{
    if (x < 0 || x >= EPD_HEIGHT) return;
    if (y < 0 || y >= EPD_WIDTH) return;

    int flippedX = (EPD_HEIGHT - 1) - x;
    int flippedY = (EPD_WIDTH  - 1) - y;

    int byteLoc = (flippedY / 8) + flippedX * (EPD_WIDTH / 8);
    int bitLoc = 7 - (flippedY % 8);

    if (ink)
        framebuffer[byteLoc] |= (1 << bitLoc);
    else
        framebuffer[byteLoc] &= ~(1 << bitLoc);
}

void Renderer::drawBookMark(unsigned char* framebuffer,bool ink)
{
    this->framebuffer = framebuffer;
    int size = 50;
    for(int x=0;x<size;x++)
    {
        for(int y=0;y<size;y++)
        {
            if(y<x) drawPixel(x+EPD_HEIGHT-size,EPD_WIDTH-y,ink);
        }
    }

}

void Renderer::drawPageOverlay(unsigned char* framebuffer,int currentPage,int totalPages)
{
    this->framebuffer = framebuffer;
    std::string pageString;
    if(totalPages < 2 || fullBleed.count(framebuffer)) return;
    if(!Device::getInstance().deviceSettings.showPagePercentage) pageString = std::to_string(currentPage) + "/" + std::to_string(totalPages);
    else pageString = std::to_string(((currentPage-1)*100) / (totalPages-1)) + "%";
    StatusText text(this, true);
    text.drawOutlined((EPD_HEIGHT - text.width(pageString)) / 2, 1 - text.descender, pageString);
}

void Renderer::drawVoltage(unsigned char* framebuffer,float voltage)
{
    this->framebuffer = framebuffer;
    std::string voltageString = std::to_string(voltage).substr(0, 4) + "V";
    int voltageStringLength = voltageString.length();
    int coordx = EPD_HEIGHT - GLYPH_WIDTH/2 -  (GLYPH_WIDTH*(voltageStringLength/2+4));
    int coordy = 0;
    this->drawString(coordx,coordy,voltageString,1,false,false);
}

void Renderer::drawBattery(unsigned char* framebuffer,int level,bool overBook)
{
    this->framebuffer = framebuffer;
    if (fullBleed.count(framebuffer)) return;
    StatusText text(this, overBook);
    int pixels = text.pixels;
    int band = text.height(), baseline = 1 - text.descender;
    // The battery is as tall as the percentage's digits and twice as wide, centered on them.
    int digits = text.digitHeight();
    const int height = std::max(9, digits), width = 2 * height, nub = std::max(2, height / 5);
    std::string levelString = std::to_string(level) + "%";
    // On USB power, a plug; while a computer is using the card, the USB trident.
    std::string mark = Ninep::inUse() ? "\uE1E0" : "🔌";
    // At the right, from the edge inward, equally spaced: the percentage, a battery filled
    // to the level, and, when USB is connected, the USB mark. Over
    // a menu, while Wi-Fi is online, its signal follows, a dot under three arcs filled as
    // far as its strength, and ⇅ while the web server runs.
    Device::usbState usb = Device::getInstance().usb_state;
    bool battery = Device::getInstance().deviceSettings.displayBattery;
    bool plugged = battery && (usb == Device::usbState::Charging || usb == Device::usbState::Query);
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
    if (plugged) markX = place(uiTextWidth(mark, false, pixels));
    if (wifi) fanX = place(2 * fanHalf + 1) + fanHalf;
    if (serving) servingX = place(uiTextWidth("⇅", false, pixels));
    drawRectangle(x, 0, EPD_HEIGHT - x, band, false);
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
                if (ink) drawPixel(cx + dx, y + dy, true);
            }
    }
    std::string clock = overBook ? "" : Device::getInstance().clockText();
    if (!clock.empty()) {
        int clockWidth = text.width(clock);
        drawRectangle((EPD_HEIGHT - clockWidth) / 2 - GLYPH_WIDTH/2, 0, clockWidth + GLYPH_WIDTH, band, false);
        text.draw((EPD_HEIGHT - clockWidth) / 2, baseline, clock);
    }
    int sunlightWidth = uiTextWidth("☼", false, pixels) + GLYPH_WIDTH;
    drawRectangle(0, 0, sunlightWidth, band, false);
    if (battery) {
        text.draw(levelX, baseline, levelString);
        int y = baseline + (digits - height) / 2;
        drawRectangle(batteryX, y, width, height, true);
        drawRectangle(batteryX + 1, y + 1, width - 2, height - 2, false);
        drawRectangle(batteryX + 2, y + 2, (width - 4) * std::min(std::max(level, 0), 100) / 100, height - 4, true);
        drawRectangle(batteryX + width, y + height / 4, nub, height - 2 * (height / 4), true);
    }
    if (plugged) drawUiText(markX, baseline, mark, pixels, false);
    if(Device::getInstance().deviceSettings.sunlightMode) drawUiCharacter(GLYPH_WIDTH/2, baseline, 0x263C, pixels, false); // ☼
}

void Renderer::clearScreenBuffer(void)
{
    fullBleed.erase(this->framebuffer);
    for(int i=0;i<EPD_WIDTH*EPD_HEIGHT/8;i++)
    {
        this->framebuffer[i] = 0x00;
    }
}

void Renderer::clearScreenBuffer(unsigned char* framebuffer)
{
    fullBleed.erase(framebuffer);
    for(int i=0;i<EPD_WIDTH*EPD_HEIGHT/8;i++)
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
    if (image.imageData.empty() || image.imageWidth == 0 || image.imageHeight == 0) {
    ESP_LOGE(TAG, "No image data available for drawing");
    return;
    }
    int w = image.imageWidth;
    int h = image.imageHeight;
    if (w >= EPD_HEIGHT && h >= EPD_WIDTH) fullBleed.insert(this->framebuffer);
    std::vector<uint8_t> pixels = image.imageData;
    for(int x=0;x<w;x++)
    {
        for(int y=0;y<h;y++)
        {
            bool pixelVal = !(pixels[x+y*w]>250);
            this->drawPixel(x+startX,EPD_WIDTH-y-startY,pixelVal);
        }

    }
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

