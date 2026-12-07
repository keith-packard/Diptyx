#include <cmath>
#include "fontHandler.h"
#include "bookFontCache.h"
#include "device.h"
#include "notificationHandler.h"
#include "esp_log.h"
#include <stdio.h>
#include <string>
#include <vector>
#include <algorithm>
#include <dirent.h>
#include <strings.h>
#include <strings.h>
#include <sys/stat.h>
#include <map>
#include <sstream>
#include "esp_app_desc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"


static const char *TAG = "fontHandler";

// These are the fonts built into the firmware: Vera Sans and Vera Sans Mono, the icon font
// built by make_ui_fonts.py, and the subset of Unifont it builds for other scripts.
extern "C" {
extern const uint8_t vera_ttf_start[] asm("_binary_Vera_ttf_start");
extern const uint8_t vera_ttf_end[] asm("_binary_Vera_ttf_end");
extern const uint8_t verabd_ttf_start[] asm("_binary_VeraBd_ttf_start");
extern const uint8_t verabd_ttf_end[] asm("_binary_VeraBd_ttf_end");
extern const uint8_t verait_ttf_start[] asm("_binary_VeraIt_ttf_start");
extern const uint8_t verait_ttf_end[] asm("_binary_VeraIt_ttf_end");
extern const uint8_t verabi_ttf_start[] asm("_binary_VeraBI_ttf_start");
extern const uint8_t verabi_ttf_end[] asm("_binary_VeraBI_ttf_end");
extern const uint8_t veramono_ttf_start[] asm("_binary_VeraMono_ttf_start");
extern const uint8_t veramono_ttf_end[] asm("_binary_VeraMono_ttf_end");
extern const uint8_t veramobd_ttf_start[] asm("_binary_VeraMoBd_ttf_start");
extern const uint8_t veramobd_ttf_end[] asm("_binary_VeraMoBd_ttf_end");
extern const uint8_t veramoit_ttf_start[] asm("_binary_VeraMoIt_ttf_start");
extern const uint8_t veramoit_ttf_end[] asm("_binary_VeraMoIt_ttf_end");
extern const uint8_t veramobi_ttf_start[] asm("_binary_VeraMoBI_ttf_start");
extern const uint8_t veramobi_ttf_end[] asm("_binary_VeraMoBI_ttf_end");
extern const uint8_t verase_ttf_start[] asm("_binary_VeraSe_ttf_start");
extern const uint8_t verase_ttf_end[] asm("_binary_VeraSe_ttf_end");
extern const uint8_t verasebd_ttf_start[] asm("_binary_VeraSeBd_ttf_start");
extern const uint8_t verasebd_ttf_end[] asm("_binary_VeraSeBd_ttf_end");
extern const uint8_t dejavuseit_ttf_start[] asm("_binary_DejaVuSeIt_ttf_start");
extern const uint8_t dejavuseit_ttf_end[] asm("_binary_DejaVuSeIt_ttf_end");
extern const uint8_t dejavusebi_ttf_start[] asm("_binary_DejaVuSeBI_ttf_start");
extern const uint8_t dejavusebi_ttf_end[] asm("_binary_DejaVuSeBI_ttf_end");
extern const uint8_t ui_icons_ttf_start[] asm("_binary_ui_icons_ttf_start");
extern const uint8_t ui_icons_ttf_end[] asm("_binary_ui_icons_ttf_end");
extern const uint8_t unifont_ui_otb_start[] asm("_binary_unifont_ui_otb_start");
extern const uint8_t unifont_ui_otb_end[] asm("_binary_unifont_ui_otb_end");
}

FontHandler::UiFont FontHandler::uiFonts[3] = {
    {"Vera.ttf", vera_ttf_start, vera_ttf_end, "", "", nullptr, {}},
    {"VeraBd.ttf", verabd_ttf_start, verabd_ttf_end, "", "", nullptr, {}},
    {"ui-icons.ttf", ui_icons_ttf_start, ui_icons_ttf_end, "", "", nullptr, {}},
};

// Outline fonts offer whole point sizes from MIN_POINTS to MAX_POINTS, stepping by two above
// STEP_POINTS. Bitmap fonts offer their strikes' sizes. At MAX_POINTS an em is 138 px, and a
// line of the 480 px page holds about three words.
static const int MIN_POINTS = 6, STEP_POINTS = 24, MAX_POINTS = 72;

// These foundries begin many family names ("ITC Garamond", "Bitstream Vera Sans"). Others
// are left alone. In "Monotype Corsiva" or "Stempel Garamond" the foundry names the cut,
// and "AR PL" or "MS" are vendor codes that leave a worse name behind.
static const char *const FOUNDRIES[] = {"Adobe", "Bitstream", "ITC", "Linotype", "URW"};

std::string FontHandler::displayName(const std::string &family)
{
    for (const char *foundry : FOUNDRIES) {
        std::string prefix = std::string(foundry) + " ";
        if (family.size() > prefix.size() && family.compare(0, prefix.size(), prefix) == 0) return family.substr(prefix.size());
    }
    return family;
}

std::string FontHandler::sizeName(int decipoints)
{
    std::string name = std::to_string(decipoints / 10);
    if (decipoints % 10) name += "." + std::to_string(decipoints % 10);
    return name + " pt";
}

// This returns whole point sizes naming a bitmap font's strikes (ascending pixel sizes).
// Adjacent strikes can be about half a point apart, so each gets the whole size nearest its
// own that keeps the names distinct and increasing, as near as possible overall.
static std::vector<int> strikePoints(const std::vector<int> &strikes)
{
    // This holds the least total distance naming the strikes so far, by the last one's name.
    std::map<int, std::pair<double, std::vector<int>>> best = {{0, {0.0, {}}}};
    for (int pixels : strikes) {
        double points = pixels * 72 / FontHandler::PANEL_DPI;
        std::map<int, std::pair<double, std::vector<int>>> next;
        for (int name = std::max(1, (int)floor(points) - 3); name <= (int)ceil(points) + 3; name++)
            for (const auto &[last, named] : best) {
                if (name <= last) continue;
                double distance = named.first + fabs(name - points);
                auto it = next.find(name);
                if (it == next.end() || distance < it->second.first) {
                    next[name] = {distance, named.second};
                    next[name].second.push_back(name);
                }
            }
        best = std::move(next);
    }
    auto nearest = std::min_element(best.begin(), best.end(), [](const auto &a, const auto &b) { return a.second.first < b.second.first; });
    return nearest == best.end() ? std::vector<int>() : nearest->second.second;
}

// This returns a font's sizes: each offered point size for an outline font, or its strikes
// for a bitmap font.
static std::vector<std::pair<int, int>> pixelsAndDecipoints(const std::vector<int> &strikes)
{
    std::vector<std::pair<int, int>> sizes;
    if (strikes.empty())
        for (int points = MIN_POINTS; points <= MAX_POINTS; points += points < STEP_POINTS ? 1 : 2) sizes.push_back({(int)lround(points * FontHandler::PANEL_DPI / 72), points * 10});
    std::vector<int> points = strikePoints(strikes);
    for (size_t i = 0; i < strikes.size() && i < points.size(); i++) sizes.push_back({strikes[i], points[i] * 10});
    return sizes;
}

std::vector<std::pair<int, int>> FontHandler::fontFamily::sizes() const
{
    return pixelsAndDecipoints(strikes);
}

int FontHandler::fontFamily::nearestPixels(int pixels) const
{
    int nearest = 0;
    for (auto [offered, decipoints] : sizes())
        if (!nearest || abs(offered - pixels) < abs(nearest - pixels)) nearest = offered;
    return nearest;
}

// Vera Sans is built in as a book family so there is always a scalable font to read in, and
// Vera Serif so that serif text, a book's generic serif, has a well-hinted face of its kind
// on any card. Vera Serif has no italics, so DejaVu Serif's, which extend it, serve, cut to
// Vera's characters and hinted to match its color (make_serif_italics.py).
// Book fonts name it with a path of BUILTIN plus the file name.
static const char BUILTIN[] = "builtin:";
static const struct { const char *fileName; const uint8_t *start, *end; } builtinFonts[] = {
    {"Vera.ttf", vera_ttf_start, vera_ttf_end},
    {"VeraBd.ttf", verabd_ttf_start, verabd_ttf_end},
    {"VeraIt.ttf", verait_ttf_start, verait_ttf_end},
    {"VeraBI.ttf", verabi_ttf_start, verabi_ttf_end},
    {"VeraMono.ttf", veramono_ttf_start, veramono_ttf_end}, // Vera Sans Mono, for monospace text
    {"VeraMoBd.ttf", veramobd_ttf_start, veramobd_ttf_end},
    {"VeraMoIt.ttf", veramoit_ttf_start, veramoit_ttf_end},
    {"VeraMoBI.ttf", veramobi_ttf_start, veramobi_ttf_end},
    {"VeraSe.ttf", verase_ttf_start, verase_ttf_end}, // Vera Serif, for serif text the card has no font for
    {"VeraSeBd.ttf", verasebd_ttf_start, verasebd_ttf_end},
    {"DejaVuSeIt.ttf", dejavuseit_ttf_start, dejavuseit_ttf_end}, // its italics, from DejaVu Serif
    {"DejaVuSeBI.ttf", dejavusebi_ttf_start, dejavusebi_ttf_end},
    {"unifont-ui.otb", unifont_ui_otb_start, unifont_ui_otb_end}, // UniFont as an interface font
};

// Open a book font: a font on the card, or one of the book's own fonts in the cache, read
// as glyphs need it, so a font of any size can be used and none takes PSRAM (laying out a
// book reads only advances, and drawn glyphs are cached); or a built-in font in place.
static bool openFontPath(OutlineFont &font, const std::string &path)
{
    if (path.rfind(BUILTIN, 0) != 0) return font.openStream(path);
    for (const auto &builtin : builtinFonts)
        if (path == std::string(BUILTIN) + builtin.fileName) return font.openMemory(builtin.start, builtin.end - builtin.start);
    return false;
}

int FontHandler::familyIndex(const std::string &name)
{
    int builtin = 0;
    for (int i = 0; i < (int)families.size(); i++) {
        if (families[i].name == name) return i;
        if (families[i].name == BUILTIN_FAMILY) builtin = i;
    }
    return builtin;
}

void FontHandler::addBuiltinFamily()
{
    bool onCard = std::any_of(families.begin(), families.end(), [](const fontFamily &f) { return f.name == BUILTIN_FAMILY; });
    if (onCard) return; // the card's copy takes precedence
    fontFamily fam;
    fam.name = BUILTIN_FAMILY;
    fam.fontClass = OutlineFont::SANS_SERIF;
    fam.stylePaths[0] = std::string(BUILTIN) + "Vera.ttf";
    fam.stylePaths[1] = std::string(BUILTIN) + "VeraBd.ttf";
    fam.stylePaths[2] = std::string(BUILTIN) + "VeraIt.ttf";
    fam.stylePaths[3] = std::string(BUILTIN) + "VeraBI.ttf";
    families.push_back(fam);
}

void FontHandler::addBuiltinSerif()
{
    // A card's Vera Serif, which has no italics, takes the built-in ones.
    for (fontFamily &f : families)
        if (f.name == BUILTIN_SERIF) {
            if (f.stylePaths[2].empty()) f.stylePaths[2] = std::string(BUILTIN) + "DejaVuSeIt.ttf";
            if (f.stylePaths[3].empty()) f.stylePaths[3] = std::string(BUILTIN) + "DejaVuSeBI.ttf";
            return;
        }
    fontFamily fam;
    fam.name = BUILTIN_SERIF;
    fam.fontClass = OutlineFont::SERIF;
    fam.stylePaths[0] = std::string(BUILTIN) + "VeraSe.ttf";
    fam.stylePaths[1] = std::string(BUILTIN) + "VeraSeBd.ttf";
    fam.stylePaths[2] = std::string(BUILTIN) + "DejaVuSeIt.ttf";
    fam.stylePaths[3] = std::string(BUILTIN) + "DejaVuSeBI.ttf";
    families.push_back(fam);
}

// An interface font at a pixel size: a face of the chosen family, else a file in
// /sdcard/fonts of the same name, else the built-in font. The file is read once, and each
// size shares it.
OutlineFont *FontHandler::uiFont(UiFont &font, int pixels)
{
    std::unique_ptr<OutlineFont> &face = font.sizes[pixels];
    if (!face)
    {
        face = std::make_unique<OutlineFont>();
        const std::string &path = !font.familyPath.empty() ? font.familyPath : font.overridePath;
        if (!path.empty() && !font.base)
        {
            font.base = std::make_unique<OutlineFont>();
            if (!openFontPath(*font.base, path)) font.base->close();
        }
        // A bitmap font is used at its strike nearest the size.
        int size = pixels;
        if (font.base && font.base->isOpen() && !font.base->isScalable())
        {
            int best = -1;
            for (int strike : font.base->strikeSizes())
                if (best < 0 || abs(strike - pixels) < abs(best - pixels)) best = strike;
            if (best > 0) size = best;
        }
        bool opened = font.base && font.base->isOpen() && face->openShared(*font.base) && face->setPixelSize(size);
        if (!opened && !(face->openMemory(font.start, font.end - font.start) && face->setPixelSize(pixels)))
            ESP_LOGE(TAG, "Could not open the interface font %s", font.fileName);
    }
    return face.get();
}

void FontHandler::setUiFamily(const std::string &family)
{
    std::string regular, bold;
    if (family == "UniFont") regular = std::string(BUILTIN) + "unifont-ui.otb";
    else for (const auto &fam : families)
        if (fam.name == family) {
            regular = fam.stylePaths[0];
            bold = fam.stylePaths[1];
        }
    uiBoldSynthetic = !regular.empty() && bold.empty();
    uiFonts[0].familyPath = regular;
    uiFonts[1].familyPath = bold.empty() ? regular : bold;
    for (int i = 0; i < 2; i++) {
        uiFonts[i].sizes.clear();
        uiFonts[i].base.reset();
    }
    ESP_LOGI(TAG, "Interface text in %s", regular.empty() ? "Vera Sans" : regular.c_str());
}

void FontHandler::uiLineMetrics(int pixels, int &ascender, int &descender, int &lineHeight)
{
    OutlineFont *text = uiFont(uiFonts[0], pixels);
    ascender = text->ascender;
    descender = text->descender;
    lineHeight = text->lineHeight;
}

const OutlineFont::Glyph *FontHandler::uiGlyph(int index, bool bold, int pixels, bool &realBold)
{
    OutlineFont *text = uiFont(uiFonts[bold ? 1 : 0], pixels);
    if (text->hasGlyph(index))
    {
        realBold = bold && !uiBoldSynthetic;
        return &text->glyph(index);
    }
    OutlineFont *icons = uiFont(uiFonts[2], pixels);
    realBold = false;
    if (icons->hasGlyph(index)) return &icons->glyph(index);
    return nullptr;
}

// Unifont's glyphs are 16 pixels tall, and 8 or 16 pixels wide.
static const int UNIFONT_PIXELS = 16;

void FontHandler::openEmbeddedFallbacks()
{
    for (auto font : {std::make_pair(unifont_ui_otb_start, unifont_ui_otb_end)})
    {
        auto fallback = std::make_unique<OutlineFont>();
        if (fallback->openMemory(font.first, font.second - font.first) && fallback->setPixelSize(UNIFONT_PIXELS))
        {
            fallbacks.push_back(std::move(fallback));
            embeddedFallbacks++;
        }
    }
}

const OutlineFont::Glyph &FontHandler::fallbackGlyph(int index)
{
    if (fallbacks.empty()) openEmbeddedFallbacks();
    for (auto &fallback : fallbacks)
        if (fallback->hasGlyph(index)) return fallback->glyph(index);
    // When no font has the character, this returns the last fallback's .notdef box.
    static OutlineFont::Glyph none;
    return fallbacks.empty() ? none : fallbacks.back()->glyph(index);
}

int FontHandler::fallbackWidth(int index)
{
    return fallbackGlyph(index).advance;
}

OutlineFont &FontHandler::outlineFace(bool bold, bool italic, bool &realBold, bool &realItalic)
{
    int wanted = bold + 2 * italic;
    // Try the exact style, then the italic face (italics change letterforms), then the bold one.
    for (int style : {wanted, wanted & 2, wanted & 1})
    {
        if (style == 0 || currentFont.stylePaths[style].empty()) continue;
        if (!outlineStyles[style])
        {
            outlineStyles[style] = std::make_unique<OutlineFont>();
            if (!openFontPath(*outlineStyles[style], currentFont.stylePaths[style]) ||
                !outlineStyles[style]->setPixelSize(currentFont.pixels))
            {
                currentFont.stylePaths[style].clear(); // unusable: synthesize the style instead
                outlineStyles[style].reset();
                continue;
            }
        }
        realBold = style & 1;
        realItalic = style & 2;
        return *outlineStyles[style];
    }
    realBold = realItalic = false;
    return outline;
}

OutlineFont &FontHandler::bookFace(bool bold, bool italic, int size, bool &realBold, bool &realItalic, int &drawScale)
{
    TextStyle style;
    style.pixels = currentFont.pixels * std::max(1, size);
    style.bold = bold;
    style.italic = italic;
    return textFace(style, realBold, realItalic, drawScale);
}

OutlineFont *FontHandler::sizedFace(OutlineFont &base, std::map<std::pair<int, int>, std::unique_ptr<OutlineFont>> &sized, int style, int pixels)
{
    std::unique_ptr<OutlineFont> &face = sized[{style, pixels}];
    if (!face)
    {
        face = std::make_unique<OutlineFont>();
        if (!base.isScalable())
        {
            // Use the strike nearest the size, if it is near enough (within a fifth).
            int nearest = 0;
            for (int strike : base.strikeSizes())
                if (abs(strike - pixels) < abs(nearest - pixels)) nearest = strike;
            pixels = abs(nearest - pixels) * 5 <= pixels ? nearest : 0;
        }
        if (!pixels || !face->openShared(base) || !face->setPixelSize(pixels)) face->close();
    }
    return face->isOpen() ? face.get() : nullptr;
}

OutlineFont *FontHandler::setFace(Faces &faces, bool bold, bool italic, bool &realBold, bool &realItalic)
{
    int wanted = bold + 2 * italic;
    // Try the exact style, then the italic face, then the bold one, then the regular one.
    for (int style : {wanted, wanted & 2, wanted & 1, 0})
    {
        if (faces.paths[style].empty()) continue;
        if (!faces.styles[style])
        {
            faces.styles[style] = std::make_unique<OutlineFont>();
            OutlineFont &face = *faces.styles[style];
            int pixels = currentFont.pixels;
            if (openFontPath(face, faces.paths[style]) && !face.isScalable())
            {
                int nearest = 0; // a bitmap font at its strike nearest the book's size
                for (int strike : face.strikeSizes())
                    if (!nearest || abs(strike - pixels) < abs(nearest - pixels)) nearest = strike;
                pixels = nearest;
            }
            if (!face.isOpen() || !face.setPixelSize(pixels))
            {
                ESP_LOGE(TAG, "Could not load %s", faces.paths[style].c_str());
                faces.paths[style].clear();
                faces.styles[style].reset();
                continue;
            }
        }
        realBold = style & 1;
        realItalic = style & 2;
        return faces.styles[style].get();
    }
    return nullptr;
}

OutlineFont &FontHandler::textFace(const TextStyle &text, bool &realBold, bool &realItalic, int &drawScale)
{
    if (lastFace.face && lastFace.style == text) {
        realBold = lastFace.realBold;
        realItalic = lastFace.realItalic;
        drawScale = lastFace.drawScale;
        return *lastFace.face;
    }
    OutlineFont &face = chooseTextFace(text, realBold, realItalic, drawScale);
    lastFace = {&face, text, realBold, realItalic, drawScale};
    return face;
}

OutlineFont &FontHandler::chooseTextFace(const TextStyle &text, bool &realBold, bool &realItalic, int &drawScale)
{
    // Text in a family other than the book font's uses the monospace faces, or that family's.
    Faces *faces = nullptr;
    if (text.family == MONO_FAMILY) faces = &mono;
    else if (text.family >= 0 && text.family != bookFamily && familyAt(text.family)) {
        faces = &familyFaces[text.family];
        if (faces->paths[0].empty())
            for (int style = 0; style < 4; style++) faces->paths[style] = familyAt(text.family)->stylePaths[style];
    }
    OutlineFont *base = faces ? setFace(*faces, text.bold, text.italic, realBold, realItalic) : nullptr;
    if (!base) faces = nullptr;
    if (!base) base = &outlineFace(text.bold, text.italic, realBold, realItalic);
    drawScale = 1;
    int pixels = text.pixels > 0 ? text.pixels : currentFont.pixels;
    if (pixels == currentFont.pixels) return *base;
    OutlineFont *sized = sizedFace(*base, faces ? faces->scaled : scaledFaces, realBold + 2 * realItalic, pixels);
    if (sized) return *sized;
    // A bitmap font without a strike near the size draws larger text scaled up.
    drawScale = std::max(1, (pixels + currentFont.pixels / 2) / currentFont.pixels);
    return *base;
}

bool FontHandler::hasTextGlyph(int index, const TextStyle &style)
{
    if (uniFontEnabled) return false;
    bool realBold, realItalic;
    int drawScale;
    return textFace(style, realBold, realItalic, drawScale).hasGlyph(index);
}

int FontHandler::genericFamily(int fontClass)
{
    if (fontClass == OutlineFont::MONOSPACE) return MONO_FAMILY;
    if (bookFamily >= 0 && bookFamily < (int)families.size() && families[bookFamily].fontClass == fontClass) return BOOK_FAMILY;
    if (fontClass == OutlineFont::SANS_SERIF) {
        int sans = familyIndex(""); // Vera Sans, built in or the card's copy
        return sans == bookFamily ? BOOK_FAMILY : sans;
    }
    // Vera Serif, the card's or the built-in one, else the first serif family.
    int chosen = findFamily(BUILTIN_SERIF);
    for (int i = 0; chosen < 0 && i < (int)families.size(); i++)
        if (families[i].fontClass == fontClass && !families[i].stylePaths[0].empty()) chosen = i;
    return chosen < 0 || chosen == bookFamily ? BOOK_FAMILY : chosen;
}

int FontHandler::runFamily(int fontClass, int named, int bodyClass, int usage)
{
    if (usage == USE_ALL) return fontClass == OutlineFont::MONOSPACE ? MONO_FAMILY : BOOK_FAMILY;
    if (usage == USE_BODY) {
        // Text of the body's kind is in the reader's font, and text of another kind in a face
        // of its own kind, so code and a sans serif heading in a serif book stand out.
        int body = bodyClass;
        if (body == NO_CLASS && bookFamily >= 0 && bookFamily < (int)families.size()) body = families[bookFamily].fontClass;
        if (fontClass == NO_CLASS || fontClass == body) return BOOK_FAMILY;
        return genericFamily(fontClass);
    }
    if (named >= 0) return named == bookFamily ? BOOK_FAMILY : named;
    return fontClass == NO_CLASS ? BOOK_FAMILY : genericFamily(fontClass);
}

const FontHandler::fontFamily *FontHandler::familyAt(int index) const
{
    if (index >= 0 && index < (int)families.size()) return &families[index];
    if (index >= EMBEDDED_FAMILY && index - EMBEDDED_FAMILY < (int)embeddedFamilies.size()) return &embeddedFamilies[index - EMBEDDED_FAMILY];
    return nullptr;
}

// Each card family a book sets text in is read whole into PSRAM. Families kept for every
// book would fill PSRAM, so a book's faces, from the card and from the book, are released
// when another book is opened, along with the files the book's own faces read from. So are
// the book font's faces at the other sizes the book's styles asked for: kept for every book,
// they grew with each new size across a library.
void FontHandler::useBook(const std::string &book)
{
    forgetTextFace();
    statusFamily = BOOK_FAMILY;
    if (book == currentBook) return;
    familyFaces.clear();
    scaledFaces.clear();
    mono.scaled.clear();
    embeddedFamilies.clear();
    BookFontCache::closeFiles();
    currentBook = book;
}

void FontHandler::addEmbeddedFace(const std::string &book, const std::string &family, bool bold, bool italic,
                                  const std::string &path, int fontClass)
{
    useBook(book);
    auto known = std::find_if(embeddedFamilies.begin(), embeddedFamilies.end(),
                              [&](const fontFamily &f) { return strcasecmp(f.fontName.c_str(), family.c_str()) == 0; });
    if (known == embeddedFamilies.end()) {
        fontFamily fam;
        fam.name = fam.label = fam.fontName = family;
        fam.fontClass = fontClass;
        embeddedFamilies.push_back(fam);
        known = embeddedFamilies.end() - 1;
    }
    int style = bold + 2 * italic;
    if (known->stylePaths[style] == path) return;
    known->stylePaths[style] = path;
    if (style == 0 || known->stylePaths[0].empty()) known->stylePaths[0] = path;
    // A face replacing another in this family's slots is opened again when next used.
    familyFaces.erase(EMBEDDED_FAMILY + (int)(known - embeddedFamilies.begin()));
    ESP_LOGI(TAG, "The book's font %s: %s%s%s", path.c_str(), family.c_str(), bold ? " bold" : "", italic ? " italic" : "");
}

int FontHandler::findFamily(const std::string &name)
{
    for (int i = 0; i < (int)embeddedFamilies.size(); i++)
        if (strcasecmp(embeddedFamilies[i].fontName.c_str(), name.c_str()) == 0) return EMBEDDED_FAMILY + i;
    for (int i = 0; i < (int)families.size(); i++)
        if (strcasecmp(families[i].name.c_str(), name.c_str()) == 0 || strcasecmp(families[i].label.c_str(), name.c_str()) == 0 ||
            strcasecmp(families[i].fontName.c_str(), name.c_str()) == 0) return i;
    return -1;
}

int FontHandler::fallbackScale(int pixels) const
{
    if (pixels <= 0 || pixels <= currentFont.pixels) return 1;
    return std::max(1, (pixels + currentFont.pixels / 2) / currentFont.pixels);
}

int FontHandler::textWidth(int index, const TextStyle &style)
{
    if (uniFontEnabled) return (fallbackWidth(index) + style.bold) * fallbackScale(style.pixels);
    bool realBold, realItalic;
    int drawScale;
    OutlineFont &face = textFace(style, realBold, realItalic, drawScale);
    if (!face.hasGlyph(index)) return (fallbackWidth(index) + style.bold) * fallbackScale(style.pixels);
    return (face.advance(index) + (style.bold && !realBold)) * drawScale;
}

void FontHandler::textMetrics(const TextStyle &style, int &ascender, int &descender, int &lineHeight)
{
    if (uniFontEnabled)
    {
        int scale = fallbackScale(style.pixels);
        ascender = 14 * scale;
        descender = -2 * scale;
        lineHeight = UNIFONT_PIXELS * scale;
        return;
    }
    bool realBold, realItalic;
    int drawScale;
    OutlineFont &face = textFace(style, realBold, realItalic, drawScale);
    ascender = face.ascender * drawScale;
    descender = face.descender * drawScale;
    lineHeight = face.lineHeight * drawScale;
}

// Monospace text is set in the card's monospace.ttf or monospace.otf, with its
// monospace-bold, monospace-italic, and monospace-bolditalic faces where present (other
// styles are synthesized). Without them it is set in the built-in Vera Sans Mono.
void FontHandler::findMonoFonts(const std::vector<std::string> &fileNames)
{
    static const char *const suffixes[4] = {"", "-bold", "-italic", "-bolditalic"};
    for (auto &path : mono.paths) path.clear();
    for (int style = 0; style < 4; style++)
        for (const char *ext : {".ttf", ".otf"})
        {
            std::string name = std::string("monospace") + suffixes[style] + ext;
            for (const auto &fileName : fileNames)
                if (strcasecmp(fileName.c_str(), name.c_str()) == 0) mono.paths[style] = "/sdcard/fonts/" + fileName;
        }
    if (!mono.paths[0].empty())
    {
        ESP_LOGI(TAG, "Monospace font from %s", mono.paths[0].c_str());
        return;
    }
    for (auto &path : mono.paths) path.clear();
    mono.paths[0] = std::string(BUILTIN) + "VeraMono.ttf";
    mono.paths[1] = std::string(BUILTIN) + "VeraMoBd.ttf";
    mono.paths[2] = std::string(BUILTIN) + "VeraMoIt.ttf";
    mono.paths[3] = std::string(BUILTIN) + "VeraMoBI.ttf";
}

int FontHandler::getFontCharWidth(int index, bool bold, bool italic, int size)
{
    if(uniFontEnabled) return (fallbackWidth(index) + bold) * size;
    bool realBold, realItalic;
    int drawScale;
    OutlineFont &face = bookFace(bold, italic, size, realBold, realItalic, drawScale);
    if(!face.hasGlyph(index)) return (fallbackWidth(index) + bold) * size;
    return (face.advance(index) + (bold && !realBold)) * drawScale;
}

int FontHandler::getLineHeight()
{
    if(uniFontEnabled) return UNIFONT_PIXELS;
    return currentFont.lineHeight;
}

bool FontHandler::checkCharExist(int index, bool bold, bool italic)
{
    if(uniFontEnabled) return true;
    bool realBold, realItalic;
    return outlineFace(bold, italic, realBold, realItalic).hasGlyph(index);
}


void FontHandler::indexFonts() {
    forgetTextFace();
    families.clear();
    // Indexing again, after fonts arrive while the device runs, replaces the card's fallbacks,
    // which come before the built-in ones in the chain.
    fallbacks.erase(fallbacks.begin(), fallbacks.end() - embeddedFallbacks);

    fontFamily uniFont;
    uniFont.name = "UniFont";
    uniFont.strikes = {UNIFONT_PIXELS};
    uniFont.fontClass = OutlineFont::SANS_SERIF;
    families.push_back(uniFont);


    const char *fontsDir = "/sdcard/fonts";
    DIR *dir = opendir(fontsDir);
    if (!dir && errno == ENOENT && mkdir(fontsDir, 0755) == 0) {
        ESP_LOGI(TAG, "Created fonts directory: %s", fontsDir);
        dir = opendir(fontsDir);
    }
    if (!dir) ESP_LOGE(TAG, "Could not open fonts directory %s (errno=%d)", fontsDir, errno);

    std::vector<std::string> outlineFiles;
    struct dirent *entry;
    while (dir && (entry = readdir(dir)) != nullptr) {
        std::string fname(entry->d_name);

        // skip . and ..
        if (fname == "." || fname == "..") continue;

        std::string ext = fname.size() > 4 ? fname.substr(fname.size() - 4) : "";
        for (char &c : ext) c = tolower(c);
        if (ext == ".ttf" || ext == ".otf" || ext == ".otb" || ext == ".pfb" || ext == ".pfa") outlineFiles.push_back(fname);
        else if (fname.size() > 5 && fname.substr(fname.size() - 5) == ".yaff")
            ESP_LOGW(TAG, "%s: YAFF fonts are no longer read; convert them with convert_yaff_fonts.py", fname.c_str());
    }

    if (dir) closedir(dir);

    // Sort by name, so unifont comes before unifont_upper in the fallback chain.
    std::sort(outlineFiles.begin(), outlineFiles.end());
    indexOutlineFonts(outlineFiles);
    addBuiltinFamily();
    addBuiltinSerif();
    findMonoFonts(outlineFiles);

    // A file named like an interface font replaces it.
    for (auto &uiFontEntry : uiFonts) {
        bool onCard = std::find(outlineFiles.begin(), outlineFiles.end(), uiFontEntry.fileName) != outlineFiles.end();
        std::string path = onCard ? std::string(fontsDir) + "/" + uiFontEntry.fileName : std::string();
        if (path == uiFontEntry.overridePath) continue;
        uiFontEntry.overridePath = path;
        uiFontEntry.sizes.clear();
        uiFontEntry.base.reset();
        if (onCard) ESP_LOGI(TAG, "Interface font from %s", path.c_str());
    }

    // The menu shows families without their foundry, unless that makes two names the same
    // ("ITC Symbol Std" and "Symbol Std" are different designs), and lists them by that name.
    for (auto &fam : families) {
        fam.label = displayName(fam.name);
        for (const auto &other : families)
            if (&other != &fam && (other.name == fam.label || displayName(other.name) == fam.label)) fam.label = fam.name;
    }
    std::sort(families.begin(), families.end(),
              [](const fontFamily &a, const fontFamily &b) { return strcasecmp(a.label.c_str(), b.label.c_str()) < 0; });

    printf("Indexed %zu families from %s\n", families.size(), fontsDir);
}


// Fonts are grouped into families by the family name in the font. The family is listed as
// its regular face (neither bold nor italic, by the font's style), offered at each of the
// point sizes above, or at its strikes' sizes if it is a bitmap font. Its other faces serve
// bold and italic text. A face whose family has no regular one is
// listed on its own, with its style in the name. Unifont instead joins the fallback
// chain, ahead of the built-in subsets.
// The font index records what describing each font file found, so boot opens only fonts
// that are new or changed. Its first line names its format and the firmware that wrote it.
// Then each file has a line of tab-separated fields: its name, size, and time, whether it
// describes as a font, and, if so, its family, style, bold, italic, setsText, class, and
// strikes. Boot writes it beside the book data when anything changed.
#define FONT_INDEX_MAGIC "DIPTYX-FONTS 1"

struct FontIndexEntry {
    long size = 0;
    long long mtime = 0;
    bool usable = false;
    std::string family, style;
    bool bold = false, italic = false, setsText = false;
    int fontClass = OutlineFont::SERIF;
    std::vector<int> strikes;
};

static std::string fontIndexPath()
{
    return std::string(Device::getInstance().deviceSettings.storeDataOnSD ? "/sdcard/book_data" : "/littlefs/books") + "/fonts.idx";
}

static std::map<std::string, FontIndexEntry> readFontIndex()
{
    std::map<std::string, FontIndexEntry> index;
    FILE *f = fopen(fontIndexPath().c_str(), "r");
    if (!f) return index;
    char firmware[9];
    esp_app_get_elf_sha256(firmware, sizeof(firmware));
    std::string header = std::string(FONT_INDEX_MAGIC " ") + firmware + "\n";
    char line[512];
    if (!fgets(line, sizeof line, f) || header != line) {
        fclose(f);
        return index;
    }
    while (fgets(line, sizeof line, f)) {
        std::vector<std::string> fields;
        std::stringstream in(std::string(line).substr(0, strcspn(line, "\n")));
        std::string field;
        while (std::getline(in, field, '\t')) fields.push_back(field);
        if (fields.size() < 4) continue;
        FontIndexEntry entry;
        entry.size = atol(fields[1].c_str());
        entry.mtime = atoll(fields[2].c_str());
        entry.usable = fields[3] == "1";
        if (entry.usable) {
            if (fields.size() < 10) continue;
            entry.family = fields[4];
            entry.style = fields[5];
            entry.bold = fields[6] == "1";
            entry.italic = fields[7] == "1";
            entry.setsText = fields[8] == "1";
            entry.fontClass = atoi(fields[9].c_str());
            if (fields.size() > 10) {
                std::stringstream strikes(fields[10]);
                std::string strike;
                while (std::getline(strikes, strike, ',')) if (!strike.empty()) entry.strikes.push_back(atoi(strike.c_str()));
            }
        }
        index[fields[0]] = entry;
    }
    fclose(f);
    return index;
}

static void writeFontIndex(const std::map<std::string, FontIndexEntry> &index)
{
    std::string path = fontIndexPath(), temp = path + ".tmp";
    FILE *f = fopen(temp.c_str(), "w");
    if (!f) return;
    char firmware[9];
    esp_app_get_elf_sha256(firmware, sizeof(firmware));
    bool ok = fprintf(f, FONT_INDEX_MAGIC " %s\n", firmware) > 0;
    for (const auto &[name, entry] : index) {
        std::string strikes;
        for (int strike : entry.strikes) strikes += (strikes.empty() ? "" : ",") + std::to_string(strike);
        ok = ok && fprintf(f, "%s\t%ld\t%lld\t%d\t%s\t%s\t%d\t%d\t%d\t%d\t%s\n", name.c_str(), entry.size, entry.mtime,
                           entry.usable, entry.family.c_str(), entry.style.c_str(), entry.bold, entry.italic, entry.setsText,
                           entry.fontClass, strikes.c_str()) > 0;
    }
    ok = fclose(f) == 0 && ok;
    if (ok) {
        unlink(path.c_str());
        ok = rename(temp.c_str(), path.c_str()) == 0;
    }
    if (!ok) unlink(temp.c_str());
    ESP_LOGI(TAG, "Wrote the font index: %d files", (int)index.size());
}

void FontHandler::indexOutlineFonts(const std::vector<std::string> &fileNames) {
    struct Face { std::string path, family, style; bool bold, italic, setsText; std::vector<int> strikes; int fontClass; };
    std::vector<Face> faces;
    std::map<std::string, FontIndexEntry> cached = readFontIndex(), index;
    int done = 0;
    for (const auto &fileName : fileNames) {
        // Fonts are the first tenth of the boot splash's progress.
        if (Device::getInstance().notificationHandler)
            Device::getInstance().notificationHandler->drawSplashProgress(10 * done++ / std::max<size_t>(1, fileNames.size()));
        Face face;
        face.path = "/sdcard/fonts/" + fileName;
        struct stat st;
        if (stat(face.path.c_str(), &st) != 0) continue;
        FontIndexEntry entry;
        auto known = cached.find(fileName);
        if (known != cached.end() && known->second.size == (long)st.st_size && known->second.mtime == (long long)st.st_mtime) {
            entry = known->second;
        } else {
            entry.size = st.st_size;
            entry.mtime = st.st_mtime;
            entry.usable = OutlineFont::describe(face.path, entry.family, entry.style, entry.bold, entry.italic,
                                                 entry.setsText, entry.strikes, entry.fontClass);
        }
        index[fileName] = entry;
        if (!entry.usable) {
            ESP_LOGW(TAG, "Not a usable font: %s", face.path.c_str());
            continue;
        }
        face.family = entry.family;
        face.style = entry.style;
        face.bold = entry.bold;
        face.italic = entry.italic;
        face.setsText = entry.setsText;
        face.strikes = entry.strikes;
        face.fontClass = entry.fontClass;
        if (face.family.rfind("Unifont", 0) == 0) {
            if (fallbacks.empty()) openEmbeddedFallbacks();
            auto fallback = std::make_unique<OutlineFont>();
            // Unifont is read from the card as needed; the files are too large to keep in memory.
            if (fallback->openFile(face.path) && fallback->setPixelSize(UNIFONT_PIXELS)) {
                fallbacks.insert(fallbacks.end() - embeddedFallbacks, std::move(fallback));
                ESP_LOGI(TAG, "Fallback font: %s", face.path.c_str());
            }
            continue;
        }
        if (!face.setsText) {
            ESP_LOGI(TAG, "Not listing %s, which cannot set Latin text", face.path.c_str());
            continue;
        }
        faces.push_back(face);
    }
    bool changed = index.size() != cached.size();
    for (const auto &[name, entry] : index) {
        auto known = cached.find(name);
        changed |= known == cached.end() || known->second.size != entry.size || known->second.mtime != entry.mtime;
    }
    if (changed) writeFontIndex(index);
    for (const auto &face : faces) {
        int style = face.bold + 2 * face.italic;
        bool hasRegular = std::any_of(faces.begin(), faces.end(), [&](const Face &other) {
            return other.family == face.family && !other.bold && !other.italic;
        });
        if (style != 0 && hasRegular) continue; // served through the family's regular face
        fontFamily fam;
        fam.name = style == 0 ? face.family : face.family + " " + face.style;
        if (std::any_of(families.begin(), families.end(), [&](const fontFamily &other) { return other.name == fam.name; })) {
            ESP_LOGW(TAG, "Not listing %s: %s is already listed", face.path.c_str(), fam.name.c_str());
            continue;
        }
        fam.stylePaths[0] = face.path;
        fam.stylePaths[style] = face.path; // a face without its regular one serves its own style too
        fam.fontName = face.family;
        if (style == 0) {
            for (const auto &other : faces)
                if (other.family == face.family) fam.stylePaths[other.bold + 2 * other.italic] = other.path;
        }
        fam.strikes = face.strikes;
        fam.fontClass = face.fontClass;
        std::sort(fam.strikes.begin(), fam.strikes.end());
        families.push_back(fam);
        static const char *const classes[] = {"serif", "sans serif", "monospace"};
        printf("Indexed font: %s (%s), %s\n", fam.name.c_str(), face.path.c_str(), classes[fam.fontClass]);
    }
}

void FontHandler::loadFont(int family, int pixels) {
    forgetTextFace();
    scaledFaces.clear();
    mono.scaled.clear();
    familyFaces.clear();
    outline.close();
    for (auto &style : outlineStyles) style.reset();
    for (auto &style : mono.styles) style.reset();
    bookFamily = -1;
    uniFontEnabled = true;
    currentFont = font();
    currentFont.family = "UniFont";
    currentFont.lineHeight = currentFont.pixels = UNIFONT_PIXELS;
    currentFont.decipoints = lround(UNIFONT_PIXELS * 720 / PANEL_DPI);
    if (family < 0 || family >= (int)families.size() || families[family].stylePaths[0].empty()) return;
    const fontFamily &fam = families[family];
    pixels = fam.nearestPixels(pixels);
    if (!openFontPath(outline, fam.stylePaths[0]) || !outline.setPixelSize(pixels)) {
        ESP_LOGE(TAG, "Could not load %s; using Unifont", fam.stylePaths[0].c_str());
        outline.close();
        return;
    }
    uniFontEnabled = false;
    bookFamily = family;
    currentFont.family = fam.name;
    for (int style = 0; style < 4; style++) currentFont.stylePaths[style] = fam.stylePaths[style];
    currentFont.pixels = pixels;
    currentFont.decipoints = lround(pixels * 720 / PANEL_DPI);
    for (auto [offered, decipoints] : fam.sizes())
        if (offered == pixels) currentFont.decipoints = decipoints;
    currentFont.lineHeight = outline.lineHeight;
    printf("Loaded font: %s at %d px\n", fam.stylePaths[0].c_str(), pixels);
}
