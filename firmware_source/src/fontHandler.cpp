#include <cmath>
#include "fontHandler.h"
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

// Vera Sans is built in as a book family so there is always a scalable font to read in.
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
    {"unifont-ui.otb", unifont_ui_otb_start, unifont_ui_otb_end}, // UniFont as an interface font
};

// Open a book font: a font on the card, read as glyphs need it, so a font of any size can be
// used and none takes PSRAM (laying out a book reads only advances, and drawn glyphs are
// cached); or a built-in font in place.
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
    fam.stylePaths[0] = std::string(BUILTIN) + "Vera.ttf";
    fam.stylePaths[1] = std::string(BUILTIN) + "VeraBd.ttf";
    fam.stylePaths[2] = std::string(BUILTIN) + "VeraIt.ttf";
    fam.stylePaths[3] = std::string(BUILTIN) + "VeraBI.ttf";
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

OutlineFont *FontHandler::monoFace(bool bold, bool italic, bool &realBold, bool &realItalic)
{
    int wanted = bold + 2 * italic;
    // Try the exact style, then the italic face, then the bold one, then the regular one.
    for (int style : {wanted, wanted & 2, wanted & 1, 0})
    {
        if (monoPaths[style].empty()) continue;
        if (!monoStyles[style])
        {
            monoStyles[style] = std::make_unique<OutlineFont>();
            OutlineFont &face = *monoStyles[style];
            int pixels = currentFont.pixels;
            if (openFontPath(face, monoPaths[style]) && !face.isScalable())
            {
                int nearest = 0; // a bitmap font at its strike nearest the book's size
                for (int strike : face.strikeSizes())
                    if (!nearest || abs(strike - pixels) < abs(nearest - pixels)) nearest = strike;
                pixels = nearest;
            }
            if (!face.isOpen() || !face.setPixelSize(pixels))
            {
                ESP_LOGE(TAG, "Could not load %s", monoPaths[style].c_str());
                monoPaths[style].clear();
                monoStyles[style].reset();
                continue;
            }
        }
        realBold = style & 1;
        realItalic = style & 2;
        return monoStyles[style].get();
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
    OutlineFont *base = text.mono ? monoFace(text.bold, text.italic, realBold, realItalic) : nullptr;
    bool mono = base != nullptr;
    if (!base) base = &outlineFace(text.bold, text.italic, realBold, realItalic);
    drawScale = 1;
    int pixels = text.pixels > 0 ? text.pixels : currentFont.pixels;
    if (pixels == currentFont.pixels) return *base;
    OutlineFont *sized = sizedFace(*base, mono ? monoScaled : scaledFaces, realBold + 2 * realItalic, pixels);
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
    for (auto &path : monoPaths) path.clear();
    for (int style = 0; style < 4; style++)
        for (const char *ext : {".ttf", ".otf"})
        {
            std::string name = std::string("monospace") + suffixes[style] + ext;
            for (const auto &fileName : fileNames)
                if (strcasecmp(fileName.c_str(), name.c_str()) == 0) monoPaths[style] = "/sdcard/fonts/" + fileName;
        }
    if (!monoPaths[0].empty())
    {
        ESP_LOGI(TAG, "Monospace font from %s", monoPaths[0].c_str());
        return;
    }
    for (auto &path : monoPaths) path.clear();
    monoPaths[0] = std::string(BUILTIN) + "VeraMono.ttf";
    monoPaths[1] = std::string(BUILTIN) + "VeraMoBd.ttf";
    monoPaths[2] = std::string(BUILTIN) + "VeraMoIt.ttf";
    monoPaths[3] = std::string(BUILTIN) + "VeraMoBI.ttf";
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

    fontFamily uniFont;
    uniFont.name = "UniFont";
    uniFont.strikes = {UNIFONT_PIXELS};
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
    findMonoFonts(outlineFiles);

    // A file named like an interface font replaces it.
    for (auto &uiFontEntry : uiFonts) {
        if (std::find(outlineFiles.begin(), outlineFiles.end(), uiFontEntry.fileName) == outlineFiles.end()) continue;
        uiFontEntry.overridePath = std::string(fontsDir) + "/" + uiFontEntry.fileName;
        uiFontEntry.sizes.clear();
        uiFontEntry.base.reset();
        ESP_LOGI(TAG, "Interface font from %s", uiFontEntry.overridePath.c_str());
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
void FontHandler::indexOutlineFonts(const std::vector<std::string> &fileNames) {
    struct Face { std::string path, family, style; bool bold, italic, setsText; std::vector<int> strikes; };
    std::vector<Face> faces;
    int done = 0;
    for (const auto &fileName : fileNames) {
        // Fonts are the first tenth of the boot splash's progress.
        if (Device::getInstance().notificationHandler)
            Device::getInstance().notificationHandler->drawSplashProgress(10 * done++ / std::max<size_t>(1, fileNames.size()));
        Face face;
        face.path = "/sdcard/fonts/" + fileName;
        if (!OutlineFont::describe(face.path, face.family, face.style, face.bold, face.italic, face.setsText, face.strikes)) {
            ESP_LOGW(TAG, "Not a usable font: %s", face.path.c_str());
            continue;
        }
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
        if (style == 0) {
            for (const auto &other : faces)
                if (other.family == face.family) fam.stylePaths[other.bold + 2 * other.italic] = other.path;
        }
        fam.strikes = face.strikes;
        std::sort(fam.strikes.begin(), fam.strikes.end());
        families.push_back(fam);
        printf("Indexed font: %s (%s)\n", fam.name.c_str(), face.path.c_str());
    }
}

void FontHandler::loadFont(int family, int pixels) {
    forgetTextFace();
    scaledFaces.clear();
    monoScaled.clear();
    outline.close();
    for (auto &style : outlineStyles) style.reset();
    for (auto &style : monoStyles) style.reset();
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
    currentFont.family = fam.name;
    for (int style = 0; style < 4; style++) currentFont.stylePaths[style] = fam.stylePaths[style];
    currentFont.pixels = pixels;
    currentFont.decipoints = lround(pixels * 720 / PANEL_DPI);
    for (auto [offered, decipoints] : fam.sizes())
        if (offered == pixels) currentFont.decipoints = decipoints;
    currentFont.lineHeight = outline.lineHeight;
    printf("Loaded font: %s at %d px\n", fam.stylePaths[0].c_str(), pixels);
}
