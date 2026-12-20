#include "styleHandler.h"
#include <cstdlib>
#include <cmath>
#include "split.h"
#include <algorithm>
#include <device.h>

// The CSS pixel is 1/96 inch, and the point 1/72.
static const double CSS_PX = FontHandler::PANEL_DPI / 96;
static const double CSS_PT = FontHandler::PANEL_DPI / 72;

static std::string lower(std::string s)
{
    for (char &c : s) c = tolower((unsigned char)c);
    return s;
}

bool cssLength(const std::string &value, int emPixels, int base, int &pixels)
{
    std::string v = lower(trim(value));
    if (v == "0" || v == "auto") {
        pixels = 0;
        return true;
    }
    char *end = nullptr;
    double number = strtod(v.c_str(), &end);
    if (end == v.c_str()) return false;
    std::string unit = trim(end);
    double result;
    if (unit == "em") result = number * emPixels;
    else if (unit == "rem") result = number * Device::getInstance().renderer->fontHandler.currentFont.pixels;
    else if (unit == "ex") result = number * emPixels / 2;
    else if (unit == "%") result = number * base / 100;
    // The viewport is the page.
    else if (unit == "vh") result = number * EPD_WIDTH / 100;
    else if (unit == "vw") result = number * EPD_HEIGHT / 100;
    else if (unit == "vmin") result = number * std::min(EPD_WIDTH, EPD_HEIGHT) / 100;
    else if (unit == "vmax") result = number * std::max(EPD_WIDTH, EPD_HEIGHT) / 100;
    else if (unit == "px") result = number * CSS_PX;
    else if (unit == "pt") result = number * CSS_PT;
    else if (unit == "pc") result = number * 12 * CSS_PT;
    else if (unit == "in") result = number * FontHandler::PANEL_DPI;
    else if (unit == "cm") result = number * FontHandler::PANEL_DPI / 2.54;
    else if (unit == "mm") result = number * FontHandler::PANEL_DPI / 25.4;
    else return false;
    pixels = (int)lround(result);
    return true;
}

int Style::bookLanguage = -1;

void Style::resolveAlign()
{
    if (textAlign == START_ALIGN) align = startAlign();
    else if (textAlign == END_ALIGN) align = direction == DIRECTION_RTL ? LEFT_ALIGN : RIGHT_ALIGN;
    else align = textAlign;
}

Style::Style()
{
    pixels = Device::getInstance().renderer->fontHandler.currentFont.pixels;
    bold = Device::getInstance().renderSettings.fontBold;
    language = bookLanguage;
}

Style::Style(const Style *parent)
{
    if (!parent) {
        *this = Style();
        return;
    }
    pixels = parent->pixels;
    bold = parent->bold;
    italic = parent->italic;
    fontClass = parent->fontClass;
    namedFamily = parent->namedFamily;
    bodyClass = parent->bodyClass;
    smallCaps = parent->smallCaps;
    transform = parent->transform;
    whiteSpace = parent->whiteSpace;
    textAlign = parent->textAlign;
    direction = parent->direction;
    paragraphDirection = parent->paragraphDirection;
    align = parent->align;
    indent = parent->indent;
    listStyle = parent->listStyle;
    left = parent->left;
    right = parent->right;
    letterSpacing = parent->letterSpacing;
    contextLeft = parent->contextLeft;
    contextRight = parent->contextRight;
    rise = parent->rise;
    lineHeightFactor = parent->lineHeightFactor;
    lineHeightPixels = parent->lineHeightPixels;
    paragraph = parent->paragraph;
    hyphens = parent->hyphens;
    language = parent->language;
    containerWidth = parent->contentWidth ? parent->contentWidth : parent->containerWidth;
    width = parent->width;
    height = parent->height;
    parentPixels = parent->pixels;
}

// This returns the font size a value sets, relative to the parent's.
static int fontPixels(const std::string &value, int parent)
{
    int base = Device::getInstance().renderer->fontHandler.currentFont.pixels;
    static const struct { const char *name; double scale; bool relative; } keywords[] = {
        {"xx-small", 0.6, false}, {"x-small", 0.75, false}, {"small", 0.89, false},
        {"medium", 1, false}, {"large", 1.2, false}, {"x-large", 1.5, false},
        {"xx-large", 2, false}, {"smaller", 0.83, true}, {"larger", 1.2, true},
    };
    std::string v = lower(trim(value));
    for (const auto &keyword : keywords)
        if (v == keyword.name) return lround((keyword.relative ? parent : base) * keyword.scale);
    int pixels;
    if (cssLength(v, parent, parent, pixels) && pixels > 0) return pixels;
    return parent;
}

// This returns the class a family's name says it is, when the card lacks the family. It
// knows the common names and aliases of serif, sans serif, and monospaced faces, and words
// such as "Sans" in a name; otherwise it returns NO_CLASS.
static int aliasClass(const std::string &family)
{
    static const struct { const char *name; int fontClass; } aliases[] = {
        {"sans", OutlineFont::SANS_SERIF}, {"sans serif", OutlineFont::SANS_SERIF}, {"sansserif", OutlineFont::SANS_SERIF},
        {"helvetica", OutlineFont::SANS_SERIF}, {"arial", OutlineFont::SANS_SERIF}, {"verdana", OutlineFont::SANS_SERIF},
        {"tahoma", OutlineFont::SANS_SERIF}, {"frutiger", OutlineFont::SANS_SERIF}, {"futura", OutlineFont::SANS_SERIF},
        {"gill sans", OutlineFont::SANS_SERIF}, {"optima", OutlineFont::SANS_SERIF}, {"calibri", OutlineFont::SANS_SERIF},
        {"roman", OutlineFont::SERIF}, {"times", OutlineFont::SERIF}, {"times new roman", OutlineFont::SERIF},
        {"georgia", OutlineFont::SERIF}, {"garamond", OutlineFont::SERIF}, {"palatino", OutlineFont::SERIF},
        {"palatino linotype", OutlineFont::SERIF}, {"book antiqua", OutlineFont::SERIF}, {"baskerville", OutlineFont::SERIF},
        {"caslon", OutlineFont::SERIF}, {"minion", OutlineFont::SERIF}, {"bookman", OutlineFont::SERIF},
        {"century", OutlineFont::SERIF}, {"cambria", OutlineFont::SERIF}, {"charter", OutlineFont::SERIF},
        {"mono", OutlineFont::MONOSPACE}, {"courier", OutlineFont::MONOSPACE}, {"courier new", OutlineFont::MONOSPACE},
        {"consolas", OutlineFont::MONOSPACE}, {"menlo", OutlineFont::MONOSPACE}, {"monaco", OutlineFont::MONOSPACE},
        {"lucida console", OutlineFont::MONOSPACE}, {"source code pro", OutlineFont::MONOSPACE},
        {"fira code", OutlineFont::MONOSPACE}, {"inconsolata", OutlineFont::MONOSPACE}, {"typewriter", OutlineFont::MONOSPACE},
        {"fixed", OutlineFont::MONOSPACE},
    };
    for (const auto &alias : aliases)
        if (family == alias.name) return alias.fontClass;
    // A family may be named for its kind: "... Mono", "... Sans", "... Serif", "... Roman".
    bool sans = false, serif = false, mono = false, roman = false;
    forEachWord(family, [&](std::string_view word) {
        sans |= word == "sans" || word == "sans-serif";
        serif |= word == "serif";
        mono |= word == "mono" || word == "monospace" || word == "monospaced";
        roman |= word == "roman";
    });
    if (mono) return OutlineFont::MONOSPACE;
    if (sans) return OutlineFont::SANS_SERIF;
    if (serif || roman) return OutlineFont::SERIF;
    return FontHandler::NO_CLASS;
}

// This finds a free font, which the card may have, made to stand in for a common one. Google's
// Tinos, Arimo, and Cousine (the designs Liberation 2 came from), Carlito, Caladea, and
// Gelasio, and URW's base 35, match their originals metric for metric; the fonts page
// offers Google's TrueType builds, hinted by ttfautohint, as URW's and Liberation's own
// hints set letters unevenly on a 1-bit panel, and Liberation and Nimbus are kept after them
// for cards that have those (Debian's fonts-liberation and fonts-urw-base35). EB Garamond,
// Libre Baskerville, Jost for Futura, and DejaVu Sans (fonts-dejavu, Vera's descendant) or
// Vera Sans for the wide humanist sans serifs, Verdana and Tahoma, match them by design.
// The card's real Georgia, Verdana, or Tahoma (ttf-mscorefonts-installer, fonts-wine) is
// found by name first.
static int substitute(FontHandler &fonts, const std::string &family)
{
    static const struct { const char *name; const char *substitutes[3]; } table[] = {
        {"helvetica", {"arimo", "nimbus sans", "liberation sans"}},
        {"arial", {"arimo", "liberation sans", "nimbus sans"}},
        {"helvetica neue", {"arimo", "nimbus sans", "liberation sans"}},
        {"helveticaneue", {"arimo", "nimbus sans", "liberation sans"}},
        {"helvetica neue lt", {"arimo", "nimbus sans", "liberation sans"}},
        {"nimbus sans l", {"nimbus sans", "arimo", "liberation sans"}},
        {"times", {"tinos", "nimbus roman", "liberation serif"}},
        {"times new roman", {"tinos", "liberation serif", "nimbus roman"}},
        {"nimbus roman no9 l", {"nimbus roman", "tinos", "liberation serif"}},
        {"courier", {"cousine", "nimbus mono ps", "liberation mono"}},
        {"courier new", {"cousine", "liberation mono", "nimbus mono ps"}},
        {"nimbus mono l", {"nimbus mono ps", "cousine", "liberation mono"}},
        {"calibri", {"carlito", nullptr, nullptr}}, {"cambria", {"caladea", nullptr, nullptr}},
        {"palatino", {"p052", nullptr, nullptr}}, {"palatino linotype", {"p052", nullptr, nullptr}},
        {"book antiqua", {"p052", nullptr, nullptr}}, {"palatino lt std", {"p052", nullptr, nullptr}},
        {"georgia", {"gelasio", nullptr, nullptr}},
        {"garamond", {"eb garamond", nullptr, nullptr}}, {"adobe garamond pro", {"eb garamond", nullptr, nullptr}},
        {"verdana", {"dejavu sans", "bitstream vera sans", nullptr}},
        {"tahoma", {"dejavu sans", "bitstream vera sans", nullptr}},
        {"charis", {"charis sil", nullptr, nullptr}},
        {"baskerville", {"libre baskerville", nullptr, nullptr}}, {"futura", {"jost*", "jost", nullptr}},
        {"century schoolbook", {"c059", nullptr, nullptr}}, {"century schoolbook l", {"c059", nullptr, nullptr}},
        {"new century schoolbook", {"c059", nullptr, nullptr}}, {"bookman", {"urw bookman", nullptr, nullptr}},
        {"itc bookman", {"urw bookman", nullptr, nullptr}}, {"avant garde", {"urw gothic", nullptr, nullptr}},
        {"itc avant garde gothic", {"urw gothic", nullptr, nullptr}}, {"zapf chancery", {"z003", nullptr, nullptr}},
    };
    for (const auto &entry : table)
        if (family == entry.name)
            for (const char *name : entry.substitutes)
                if (name) {
                    int found = fonts.findFamily(name);
                    if (found >= 0) return found;
                }
    return -1;
}

// This finds the generic family and the font a font-family list asks for, falling back
// through it as CSS does. The font is the first entry naming a font the book or the card
// has, or a free font made to stand in for it. Failing that, the generic family is that of
// the first entry whose kind is known, by its name or as a generic family.
static void fontFamilies(const std::string &value, int &fontClass, int &named)
{
    FontHandler &fonts = Device::getInstance().renderer->fontHandler;
    fontClass = FontHandler::NO_CLASS;
    named = -1;
    std::vector<std::string> list;
    forEachField(value, ',', [&](std::string_view field) {
        std::string family = trim(std::string(field));
        if (family.size() >= 2 && (family[0] == '"' || family[0] == '\'')) family = family.substr(1, family.size() - 2);
        list.push_back(family);
    });
    for (const auto &name : list) {
        int found = fonts.findFamily(name);
        if (found >= 0 && !fonts.familyUsable(found)) found = -1;
        if (found < 0) found = substitute(fonts, name);
        if (found >= 0) {
            named = found;
            fontClass = fonts.familyAt(found)->fontClass;
            return;
        }
    }
    for (const auto &name : list) {
        if (name == "monospace") { fontClass = OutlineFont::MONOSPACE; return; }
        if (name == "serif") { fontClass = OutlineFont::SERIF; return; }
        if (name == "sans-serif") { fontClass = OutlineFont::SANS_SERIF; return; }
        fontClass = aliasClass(name);
        if (fontClass != FontHandler::NO_CLASS) return;
    }
}

void Style::apply(const StyleMap &declarations, bool block)
{
    // Apply the font size first, since other lengths are in its ems.
    auto found = declarations.find("font-size");
    if (found != declarations.end()) pixels = fontPixels(found->second, parentPixels ? parentPixels : pixels);
    // The width a line can hold is what % margins, indents, and widths are relative to: the
    // column's, or an enclosing block's set width when that is narrower. (Text inside such a
    // block still wraps to the column: books set widths for wide screens.)
    int lineWidth = EPD_HEIGHT - 2 * pageMargin() - left - right;
    if (containerWidth > 0) lineWidth = std::min(lineWidth, containerWidth);

    std::string margin[4], padding[4];
    // The logical sides (margin-inline-start, and so on), set on the physical sides by the
    // direction once it is known; the reader's style sheet gives lists' indents this way.
    std::string marginStart, marginEnd, paddingStart, paddingEnd;
    for (const auto &[property, rawValue] : declarations)
    {
        std::string value = lower(trim(rawValue));
        int length;
        if (property == "font-weight") {
            if (value == "bold" || value == "bolder") bold = 1;
            else if (value == "normal" || value == "lighter") bold = Device::getInstance().renderSettings.fontBold;
            else if (isdigit((unsigned char)value[0])) bold = atoi(value.c_str()) >= 600 ? 1 : Device::getInstance().renderSettings.fontBold;
        } else if (property == "font-style") {
            italic = value == "italic" || value == "oblique";
        } else if (property == "font-family") {
            fontFamilies(value, fontClass, namedFamily);
        } else if (property == "font-variant" || property == "font-variant-caps") {
            smallCaps = value.find("small-caps") != std::string::npos;
        } else if (property == "text-transform") {
            transform = value == "uppercase" ? TRANSFORM_UPPERCASE : value == "lowercase" ? TRANSFORM_LOWERCASE :
                        value == "capitalize" ? TRANSFORM_CAPITALIZE : TRANSFORM_NONE;
        } else if (property == "text-align") {
            if (value == "left") textAlign = LEFT_ALIGN;
            else if (value == "start") textAlign = START_ALIGN;
            else if (value == "center") textAlign = CENTERED;
            else if (value == "right") textAlign = RIGHT_ALIGN;
            else if (value == "end") textAlign = END_ALIGN;
            else if (value == "justify") textAlign = JUSTIFIED;
        } else if (property == "direction") {
            if (value == "rtl") direction = DIRECTION_RTL;
            else if (value == "ltr") direction = DIRECTION_LTR;
        } else if (property == "text-indent") {
            if (cssLength(value, pixels, lineWidth, length)) indent = length;
        } else if (property == "line-height") {
            char *end = nullptr;
            double number = strtod(value.c_str(), &end);
            if (value == "normal") {
                lineHeightFactor = 0;
                lineHeightPixels = -1;
            } else if (end != value.c_str() && trim(end).empty()) {
                if (number >= 0) { lineHeightFactor = (int)lround(number * SPACING_ONE); lineHeightPixels = 0; }
            } else if (cssLength(value, pixels, pixels, length) && length >= 0) {
                lineHeightPixels = length;
                lineHeightFactor = 0;
            }
        } else if (property == "hyphens" || property == "-webkit-hyphens" || property == "-epub-hyphens" ||
                   property == "-moz-hyphens" || property == "-ms-hyphens") {
            hyphens = value == "none" ? HYPHENS_NONE : value == "auto" ? HYPHENS_AUTO : HYPHENS_MANUAL;
        } else if (property == "adobe-hyphenate") {
            // Adobe's own property, in older EPUBs: none, or auto (also "explicit", manual)
            hyphens = value == "none" ? HYPHENS_NONE : value == "auto" ? HYPHENS_AUTO : HYPHENS_MANUAL;
        } else if (property == "white-space") {
            whiteSpace = value == "pre" || value == "pre-wrap" ? WHITE_SPACE_PRE : value == "pre-line" ? WHITE_SPACE_PRE_LINE : WHITE_SPACE_NORMAL;
        } else if (property == "vertical-align") {
            int parent = parentPixels ? parentPixels : pixels;
            pictureAlign = value == "middle" ? ALIGN_MIDDLE : value == "text-top" ? ALIGN_TEXT_TOP :
                           value == "text-bottom" ? ALIGN_TEXT_BOTTOM : value == "top" ? ALIGN_TOP :
                           value == "bottom" ? ALIGN_BOTTOM : ALIGN_BASELINE;
            if (value == "super") rise += parent * 2 / 5;
            else if (value == "sub") rise -= parent / 5;
            else if (cssLength(value, pixels, pixels, length)) rise += length;
        } else if (property == "page-break-before" || property == "break-before" ||
                   property == "page-break-after" || property == "break-after") {
            bool page = value == "always" || value == "page" || value == "left" || value == "right" ||
                        value == "recto" || value == "verso";
            if (property.find("before") != std::string::npos) {
                breakBefore = page;
                breakSide = value == "left" || value == "verso" ? 1 : value == "right" || value == "recto" ? 2 : 0;
            }
            else breakAfter = page;
        } else if (property == "break-inside" || property == "page-break-inside") {
            keepTogether = value == "avoid" || value == "avoid-page";
        } else if (property == "display") {
            display = value == "none" ? DISPLAY_NONE : value == "inline" ? DISPLAY_INLINE : value == "inline-block" ? DISPLAY_INLINE_BLOCK :
                      value == "block" || value == "list-item" || value == "table" || value == "table-row" ||
                      value == "table-cell" ? DISPLAY_BLOCK : display;
        } else if (property == "float") {
            floatSide = value == "left" || value == "inline-start" ? FLOAT_LEFT :
                        value == "right" || value == "inline-end" ? FLOAT_RIGHT :
                        value == "top" || value == "block-start" ? FLOAT_TOP :
                        value == "bottom" || value == "block-end" ? FLOAT_BOTTOM :
                        value == "snap-block" || value.rfind("snap-block(", 0) == 0 ? FLOAT_SNAP :
                        value == "snap-inline" || value.rfind("snap-inline(", 0) == 0 ? FLOAT_SNAP_INLINE : FLOAT_NONE;
            // snap-block is snap-block(2em, near), and snap-inline snap-inline(2em, near).
            snapLength = "2em";
            snapEdge = 0;
            size_t open = value.find('(');
            if ((floatSide == FLOAT_SNAP || floatSide == FLOAT_SNAP_INLINE) && open != std::string::npos) {
                std::string args = value.substr(open + 1, value.rfind(')') - open - 1);
                size_t comma = args.find(',');
                auto trim = [](std::string s) {
                    s.erase(0, s.find_first_not_of(" \t"));
                    s.erase(s.find_last_not_of(" \t") + 1);
                    return s;
                };
                snapLength = trim(args.substr(0, comma));
                std::string edge = comma == std::string::npos ? "" : trim(args.substr(comma + 1));
                snapEdge = edge == "start" || edge == "left" ? 1 : edge == "end" || edge == "right" ? 2 : 0;
            }
        } else if (property == "shape-image-threshold") {
            char *end = nullptr;
            double v = strtod(value.c_str(), &end);
            if (end && *end == '%') v /= 100;
            if (end != value.c_str()) shapeThreshold = (int)lround(std::clamp(v, 0.0, 1.0) * 255);
        } else if (property == "letter-spacing") {
            // Kept in 64ths of a pixel: a book's 0.045em is less than a pixel, and rounding
            // each character's to one would spread its text half as wide again.
            char *end = nullptr;
            double amount = strtod(value.c_str(), &end);
            std::string unit = end ? std::string(end) : "";
            if (value == "normal") letterSpacing = 0;
            else if (end != value.c_str() && (unit == "em" || unit == "rem")) letterSpacing = (int)lround(amount * pixels * 64);
            else if (end != value.c_str() && (unit == "px" || amount == 0)) letterSpacing = (int)lround(amount * 64);
            else if (cssLength(value, pixels, pixels, length)) letterSpacing = length * 64;
        } else if (property == "float-offset") {
            floatOffset = value;
        } else if (property == "float-defer") {
            // A page float set later: so many pages on, or on the page it is reached on.
            floatDefer = value == "none" ? 0 : value == "last" ? -1 : atoi(value.c_str());
        } else if (property == "initial-letter" || property == "-webkit-initial-letter") {
            // normal | <number> [<integer> | drop | raise]
            initialLetter = initialSink = 0;
            std::string size, sink;
            int n = 0;
            forEachWord(value, [&](std::string_view word) {
                if (n == 0) size = word;
                else if (n == 1) sink = word;
                n++;
            });
            char *end = nullptr;
            double lines = size.empty() ? 0 : strtod(size.c_str(), &end);
            if (end && *end == 0 && lines >= 1) {
                initialLetter = (int)lround(lines * 100);
                if (sink.empty() || sink == "drop") initialSink = (int)lines;
                else if (sink == "raise") initialSink = 1;
                else if (isdigit((unsigned char)sink[0])) initialSink = std::max(1, atoi(sink.c_str()));
                else initialLetter = 0;
            }
        } else if (property == "float-reference") {
            floatPage = value == "page";
        } else if (property == "shape-outside" || property == "-webkit-shape-outside") {
            shapeOutside = value;
        } else if (property == "shape-margin" || property == "-webkit-shape-margin") {
            shapeMargin = value;
        } else if (property == "clear") {
            clear = value == "left" || value == "inline-start" ? CLEAR_LEFT :
                    value == "right" || value == "inline-end" ? CLEAR_RIGHT :
                    value == "both" ? CLEAR_BOTH : CLEAR_NONE;
        } else if (property == "list-style-type" || property == "list-style") {
            static const struct { const char *name; ListStyle style; } styles[] = {
                {"none", LIST_NONE}, {"disc", LIST_DISC}, {"circle", LIST_CIRCLE}, {"square", LIST_SQUARE},
                {"decimal", LIST_DECIMAL}, {"lower-alpha", LIST_LOWER_ALPHA}, {"lower-latin", LIST_LOWER_ALPHA},
                {"upper-alpha", LIST_UPPER_ALPHA}, {"upper-latin", LIST_UPPER_ALPHA},
                {"lower-roman", LIST_LOWER_ROMAN}, {"upper-roman", LIST_UPPER_ROMAN},
            };
            forEachWord(value, [&](std::string_view word) {
                for (const auto &style : styles)
                    if (word == style.name) listStyle = style.style;
            });
        } else if (property == "margin-top") {
            margin[0] = value;
        } else if (property == "margin-right") {
            margin[1] = value;
        } else if (property == "margin-bottom") {
            margin[2] = value;
        } else if (property == "margin-left") {
            margin[3] = value;
        } else if (property == "padding-top") {
            padding[0] = value;
        } else if (property == "padding-right") {
            padding[1] = value;
        } else if (property == "padding-bottom") {
            padding[2] = value;
        } else if (property == "padding-left") {
            padding[3] = value;
        } else if (property == "margin-inline-start") {
            marginStart = value;
        } else if (property == "margin-inline-end") {
            marginEnd = value;
        } else if (property == "padding-inline-start") {
            paddingStart = value;
        } else if (property == "padding-inline-end") {
            paddingEnd = value;
        } else if (property == "width" || property == "max-width") {
            int length;
            if (cssLength(value, pixels, lineWidth, length) && length > 0) {
                if (property == "width") width = length, widthSet = true;
                else maxWidth = length;
            }
        } else if (property == "height" || property == "max-height") {
            // A % height is of the page's height.
            int length;
            if (cssLength(value, pixels, EPD_WIDTH, length) && length > 0) {
                if (property == "height") height = length, heightSet = true;
                else maxHeight = length;
            }
        }
    }

    // An initial letter is set at the start of its lines, which run beside it.
    if (initialLetter && floatSide == FLOAT_NONE) floatSide = FLOAT_LEFT;
    resolveAlign();
    // The logical sides on the physical ones: start is the right in right-to-left text. The
    // cascade does not record which origin each value came from, so a physical value given
    // for the same side wins (a book's padding-left: 0 over the reader's list indent).
    int startSide = direction == DIRECTION_RTL ? 1 : 3, endSide = 4 - startSide;
    if (!marginStart.empty() && margin[startSide].empty()) margin[startSide] = marginStart;
    if (!marginEnd.empty() && margin[endSide].empty()) margin[endSide] = marginEnd;
    if (!paddingStart.empty() && padding[startSide].empty()) padding[startSide] = paddingStart;
    if (!paddingEnd.empty() && padding[endSide].empty()) padding[endSide] = paddingEnd;
    if (!block) return;
    if (widthSet) contentWidth = width;
    autoLeft = margin[3] == "auto";
    autoRight = margin[1] == "auto";
    // Add up a block's margins and padding. The vertical ones collapse with its neighbors'
    // as the content parser spaces blocks.
    int sides[4] = {0, 0, 0, 0};
    for (int side = 0; side < 4; side++)
    {
        int length;
        if (!margin[side].empty() && cssLength(margin[side], pixels, lineWidth, length)) sides[side] += length;
        if (!padding[side].empty() && cssLength(padding[side], pixels, lineWidth, length)) {
            sides[side] += length;
            ownPadding[side] = std::max(0, length);
        }
    }
    marginTop = std::max(0, sides[0]);
    marginBottom = std::max(0, sides[2]);
    floatTop = sides[0];
    floatBottom = sides[2];
    // Keep at least half the page for text.
    int parentLeft = left, parentRight = right;
    // Within its formatting context: the page, or a float's box.
    int context = EPD_HEIGHT - contextLeft - contextRight;
    left = std::max(contextLeft, std::min(left + sides[3], contextLeft + context / 4));
    right = std::max(contextRight, std::min(right + sides[1], contextRight + context / 4));
    ownLeft = left - parentLeft;
    ownRight = right - parentRight;
}

int Style::pageMargin()
{
    return lround(Device::getInstance().renderSettings.marginsHorizontal * FontHandler::PANEL_DPI / (72 * SPACING_ONE));
}
