#include "styleHandler.h"
#include <cstdlib>
#include <cmath>
#include <sstream>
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

Style::Style()
{
    pixels = Device::getInstance().renderer->fontHandler.currentFont.pixels;
    bold = Device::getInstance().renderSettings.fontBold;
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
    mono = parent->mono;
    smallCaps = parent->smallCaps;
    transform = parent->transform;
    whiteSpace = parent->whiteSpace;
    align = parent->align;
    indent = parent->indent;
    listStyle = parent->listStyle;
    left = parent->left;
    right = parent->right;
    rise = parent->rise;
    paragraph = parent->paragraph;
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

// The values a margin or padding shorthand gives top, right, bottom, and left
static void boxValues(const std::string &value, std::string sides[4])
{
    std::istringstream in(value);
    std::string part[4];
    int n = 0;
    while (n < 4 && in >> part[n]) n++;
    if (n == 0) return;
    sides[0] = part[0];
    sides[1] = n > 1 ? part[1] : part[0];
    sides[2] = n > 2 ? part[2] : part[0];
    sides[3] = n > 3 ? part[3] : sides[1];
}

void Style::apply(const StyleMap &declarations, bool block)
{
    // Apply the font size first, since other lengths are in its ems.
    auto found = declarations.find("font-size");
    if (found != declarations.end()) pixels = fontPixels(found->second, parentPixels ? parentPixels : pixels);
    // text a line can hold, which % margins and indents are relative to
    int lineWidth = EPD_HEIGHT - left - right;

    std::string margin[4], padding[4];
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
            // the generic family, or a monospace face named for itself
            mono = value.find("monospace") != std::string::npos || value.find("courier") != std::string::npos ||
                   value.find("mono") != std::string::npos || value.find("consolas") != std::string::npos ||
                   value.find("menlo") != std::string::npos;
        } else if (property == "font-variant" || property == "font-variant-caps") {
            smallCaps = value.find("small-caps") != std::string::npos;
        } else if (property == "text-transform") {
            transform = value == "uppercase" ? TRANSFORM_UPPERCASE : value == "lowercase" ? TRANSFORM_LOWERCASE :
                        value == "capitalize" ? TRANSFORM_CAPITALIZE : TRANSFORM_NONE;
        } else if (property == "text-align") {
            if (value == "left" || value == "start") align = LEFT_ALIGN;
            else if (value == "center") align = CENTERED;
            else if (value == "right" || value == "end") align = RIGHT_ALIGN;
            else if (value == "justify") align = JUSTIFIED;
        } else if (property == "text-indent") {
            if (cssLength(value, pixels, lineWidth, length)) indent = length;
        } else if (property == "white-space") {
            whiteSpace = value == "pre" || value == "pre-wrap" ? WHITE_SPACE_PRE : value == "pre-line" ? WHITE_SPACE_PRE_LINE : WHITE_SPACE_NORMAL;
        } else if (property == "vertical-align") {
            int parent = parentPixels ? parentPixels : pixels;
            if (value == "super") rise += parent * 2 / 5;
            else if (value == "sub") rise -= parent / 5;
            else if (cssLength(value, pixels, pixels, length)) rise += length;
        } else if (property == "display") {
            display = value == "none" ? DISPLAY_NONE : value == "inline" || value == "inline-block" ? DISPLAY_INLINE :
                      value == "block" || value == "list-item" || value == "table" || value == "table-row" ||
                      value == "table-cell" ? DISPLAY_BLOCK : display;
        } else if (property == "list-style-type" || property == "list-style") {
            static const struct { const char *name; ListStyle style; } styles[] = {
                {"none", LIST_NONE}, {"disc", LIST_DISC}, {"circle", LIST_CIRCLE}, {"square", LIST_SQUARE},
                {"decimal", LIST_DECIMAL}, {"lower-alpha", LIST_LOWER_ALPHA}, {"lower-latin", LIST_LOWER_ALPHA},
                {"upper-alpha", LIST_UPPER_ALPHA}, {"upper-latin", LIST_UPPER_ALPHA},
                {"lower-roman", LIST_LOWER_ROMAN}, {"upper-roman", LIST_UPPER_ROMAN},
            };
            std::istringstream words(value);
            std::string word;
            while (words >> word)
                for (const auto &style : styles)
                    if (word == style.name) listStyle = style.style;
        } else if (property == "margin") {
            boxValues(value, margin);
        } else if (property == "padding") {
            boxValues(value, padding);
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
        } else if (property == "width") {
            width = translateWidth(value, width);
        } else if (property == "height") {
            height = translateHeight(value, height);
        }
    }

    if (!block) return;
    // Add up a block's margins and padding. The vertical ones collapse with its neighbors'
    // as the content parser spaces blocks.
    int sides[4] = {0, 0, 0, 0};
    for (int side = 0; side < 4; side++)
    {
        int length;
        if (!margin[side].empty() && cssLength(margin[side], pixels, lineWidth, length)) sides[side] += length;
        if (!padding[side].empty() && cssLength(padding[side], pixels, lineWidth, length)) sides[side] += length;
    }
    marginTop = std::max(0, sides[0]);
    marginBottom = std::max(0, sides[2]);
    // Keep at least half the page for text.
    left = std::max(0, std::min(left + sides[3], EPD_HEIGHT / 4));
    right = std::max(0, std::min(right + sides[1], EPD_HEIGHT / 4));
}

int Style::translateDimension(const std::string& value, int parentValue) {
    if (value.empty()) return -1;

    //this->dimensionsSet = true;
    // Trim whitespace
    std::string valStr = value;
    while (!valStr.empty() && isspace(valStr.front())) valStr.erase(valStr.begin());
    while (!valStr.empty() && isspace(valStr.back())) valStr.pop_back();
    if(valStr.empty()) return -1;

    // Handle pixels
    size_t pxPos = valStr.find("px");
    if(pxPos != std::string::npos) {
        std::string numberPart = valStr.substr(0, pxPos);
        char* endPtr = nullptr;
        long val = std::strtol(numberPart.c_str(), &endPtr, 10);
        if(endPtr != numberPart.c_str() && *endPtr == '\0') return static_cast<int>(val);
        return -1; // fallback
    }

    //Handle -em units
    size_t emPos = valStr.find("em");
    if(emPos != std::string::npos) {
        std::string numberPart = valStr.substr(0, emPos);
        char* endPtr = nullptr;
        double val = std::strtod(numberPart.c_str(), &endPtr);
        if(endPtr != numberPart.c_str()) {
            return static_cast<int>(std::round(val*pixels));
        }
        return pixels; // fallback
    }

    // Handle percentage
    size_t percentPos = valStr.find("%");
    if(percentPos != std::string::npos) {
        std::string numberPart = valStr.substr(0, percentPos);
        char* endPtr = nullptr;
        double val = std::strtod(numberPart.c_str(), &endPtr);
        if(endPtr != numberPart.c_str()) {
            return static_cast<int>(std::round(val / 100.0 * parentValue));
        }
        return parentValue; // fallback
    }

    // Fallback numeric value
    char* endPtr = nullptr;
    long val = std::strtol(valStr.c_str(), &endPtr, 10);
    if(endPtr != valStr.c_str() && *endPtr == '\0') return static_cast<int>(val);

    return -1; // default
}

int Style::translateHeight(const std::string& value, int parentValue)
{
    int newHeight = translateDimension(value,parentValue);
    if(newHeight==-1) return parentValue;
    else
    {
        this->heightSet=true;
        return newHeight;
    }
}

int Style::translateWidth(const std::string& value, int parentValue)
{
    int newWidth = translateDimension(value,parentValue);
    if(newWidth==-1) return parentValue;
    else
    {
        this->widthSet=true;
        return newWidth;
    }
}
