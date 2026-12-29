#include "cacheStats.h"
#include "allocation.h"
#include "displayList.h"
#include <array>
#include <cinttypes>
#include <cmath>
#include <climits>
#include <cstring>
#include "renderer.h"
#include "fontHandler.h"
#include "orthography.h"
#include "translation.h"
#include <hb.h>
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
#include <unordered_map>
#include <unordered_set>
#include "split.h"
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
extern const uint8_t didymus_bold_ttf_start[] asm("_binary_Didymus_Bold_ttf_start");
extern const uint8_t didymus_bold_ttf_end[] asm("_binary_Didymus_Bold_ttf_end");
}

FontHandler::UiFont FontHandler::uiFonts[3] = {
    {"Vera.ttf", vera_ttf_start, vera_ttf_end, "", "", nullptr, {}},
    {"VeraBd.ttf", verabd_ttf_start, verabd_ttf_end, "", "", nullptr, {}},
    {"ui-icons.ttf", ui_icons_ttf_start, ui_icons_ttf_end, "", "", nullptr, {}},
};

// Outline fonts offer whole point sizes from MIN_POINTS to MAX_POINTS, stepping by two above
// STEP_POINTS. Bitmap fonts offer their strikes' sizes. At MAX_POINTS an em is an inch, and a
// line of the Diptyx's 3.5 inch page holds about three words.
static const int MIN_POINTS = 6, STEP_POINTS = 24, MAX_POINTS = 72;

// These foundries begin many family names ("ITC Garamond", "Bitstream Vera Sans"). Others
// are left alone. In "Monotype Corsiva" or "Stempel Garamond" the foundry names the cut,
// and "AR PL" or "MS" are vendor codes that leave a worse name behind.
static const char *const FOUNDRIES[] = {"Adobe", "Bitstream", "ITC", "Linotype", "URW"};

std::string FontHandler::displayName(const std::string &family)
{
    // URW's base 35 clones go by the code names URW gave them in 2016 (from their old gsfonts
    // file names), which say nothing to a reader; the menus show older names: URW's own, or
    // a plain word, not the trademarks the originals are known by (Palatino, Century
    // Schoolbook, Zapf Chancery), which URW dropped and TeX Gyre avoided (Pagella, Schola,
    // Chorus). The fonts and settings keep their real names.
    static const struct { const char *code, *shown; } urw[] = {
        {"P052", "Palladio"}, {"C059", "Schoolbook"}, {"Z003", "Chancery"},
    };
    for (const auto &name : urw)
        if (family == name.code || family.rfind(std::string(name.code) + " ", 0) == 0) return name.shown;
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
    {"Didymus-Bold.ttf", didymus_bold_ttf_start, didymus_bold_ttf_end}, // the menus' titles
};

size_t FontHandler::titleFaceBytes()
{
    for (const auto &font : builtinFonts)
        if (strcmp(font.fileName, TITLE_FILE) == 0) return (size_t)(font.end - font.start);
    return 0;
}

// Open a book font: a font on the card, or one of the book's own fonts in the cache, read
// as glyphs need it, so a font of any size can be used and none takes PSRAM (laying out a
// book reads only advances, and drawn glyphs are cached); or a built-in font in place.
// A book's own font, by its path in the book, written out to the card when first opened.
static const char BOOK_FONT[] = "book:";

bool FontHandler::openFontPath(OutlineFont &font, const std::string &path)
{
    if (path.rfind(BOOK_FONT, 0) == 0) {
        int fontClass;
        std::string cached = bookFont(path.substr(strlen(BOOK_FONT)), fontClass);
        return !cached.empty() && font.openStream(cached);
    }
    if (path.rfind(BUILTIN, 0) != 0) return font.openStream(path);
    for (const auto &builtin : builtinFonts)
        if (path == std::string(BUILTIN) + builtin.fileName) return font.openMemory(builtin.start, builtin.end - builtin.start);
    return false;
}

OutlineFont *FontHandler::previewFace(int family, int capHeight)
{
    if (family < 0 || family >= (int)families.size() || capHeight <= 0) return nullptr;
    for (auto &preview : previews)
        if (preview.family == family && preview.capHeight == capHeight) {
            preview.used = ++previewUse;
            return preview.font.get();
        }
    const fontFamily &fam = families[family];
    if (fam.stylePaths[0].empty() || !fam.strikes.empty()) return nullptr;
    auto font = std::make_unique<OutlineFont>();
    if (!openFontPath(*font, fam.stylePaths[0]) || !font->isScalable()) return nullptr;
    int units = font->capHeightUnits(), em = font->unitsPerEm();
    if (units <= 0 || em <= 0) return nullptr;
    int pixels = std::max(4, std::min(96, (capHeight * em + units / 2) / units));
    if (!font->setPixelSize(pixels)) return nullptr;
    if (previews.size() >= 12) {
        auto oldest = std::min_element(previews.begin(), previews.end(),
                                       [](const Preview &a, const Preview &b) { return a.used < b.used; });
        previews.erase(oldest);
    }
    previews.push_back({family, capHeight, ++previewUse, std::move(font)});
    return previews.back().font.get();
}

// fonts.names: a line naming its format, then for each picture a line of tab-separated
// fields (family, text, cap height, size, time, left, top, width, rows) and its levels' bytes.
#define NAME_PICTURES_MAGIC "DIPTYX-NAMES 2\n" // 2: pictures with glyphs that failed are discarded

static std::string namePicturesPath()
{
    return std::string(Device::getInstance().deviceSettings.storeDataOnSD ? "/sdcard/book_data" : "/littlefs/books") + "/fonts.names";
}

void FontHandler::readNamePictures()
{
    namePicturesRead = true;
    FILE *f = fopen(namePicturesPath().c_str(), "rb");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    if (!f) return;
    char line[512];
    if (fgets(line, sizeof line, f) && strcmp(line, NAME_PICTURES_MAGIC) == 0) {
        while (fgets(line, sizeof line, f)) {
            std::vector<std::string> fields;
            forEachField(std::string_view(line, strcspn(line, "\n")), '\t', [&](std::string_view field) { fields.emplace_back(field); });
            if (fields.size() != 9) break;
            NamePicture picture;
            picture.family = fields[0];
            picture.text = fields[1];
            picture.capHeight = atoi(fields[2].c_str());
            picture.size = atol(fields[3].c_str());
            picture.mtime = atoll(fields[4].c_str());
            picture.left = atoi(fields[5].c_str());
            picture.top = atoi(fields[6].c_str());
            picture.width = atoi(fields[7].c_str());
            picture.rows = atoi(fields[8].c_str());
            if (picture.width <= 0 || picture.rows <= 0 || picture.width > 2000 || picture.rows > 200) break;
            picture.levels.resize((size_t)(picture.width + 3) / 4 * picture.rows);
            if (fread(picture.levels.data(), 1, picture.levels.size(), f) != picture.levels.size()) break;
            namePictures.push_back(std::move(picture));
        }
    }
    Memory::released(f, fclose);
    ESP_LOGI(TAG, "Read %d font name pictures", (int)namePictures.size());
}

void FontHandler::saveNamePictures()
{
    if (!namePicturesChanged) return;
    namePicturesChanged = false;
    std::string path = namePicturesPath(), temp = path + ".tmp";
    FILE *f = fopen(temp.c_str(), "wb");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    if (!f) return;
    bool ok = fputs(NAME_PICTURES_MAGIC, f) >= 0;
    int kept = 0;
    for (const auto &picture : namePictures) {
        // Only pictures of the faces now on the card, as they are now.
        bool current = false;
        for (const auto &fam : families)
            if (fam.name == picture.family) {
                auto file = fontFiles.find(fam.stylePaths[0]);
                current = file != fontFiles.end() && file->second.first == picture.size && file->second.second == picture.mtime;
                break;
            }
        if (!current) continue;
        ok = ok && fprintf(f, "%s\t%s\t%d\t%ld\t%lld\t%d\t%d\t%d\t%d\n", picture.family.c_str(), picture.text.c_str(),
                           picture.capHeight, picture.size, picture.mtime, picture.left, picture.top, picture.width, picture.rows) > 0;
        ok = ok && fwrite(picture.levels.data(), 1, picture.levels.size(), f) == picture.levels.size();
        kept++;
    }
    ok = Memory::released(f, fclose) == 0 && ok;
    if (ok) {
        unlink(path.c_str());
        ok = rename(temp.c_str(), path.c_str()) == 0;
    }
    if (!ok) unlink(temp.c_str());
    ESP_LOGI(TAG, "Wrote %d font name pictures", kept);
}

const FontHandler::NamePicture *FontHandler::namePicture(int family, const std::string &text, int capHeight)
{
    if (family < 0 || family >= (int)families.size() || capHeight <= 0) return nullptr;
    const fontFamily &fam = families[family];
    if (fam.stylePaths[0].empty() || !fam.strikes.empty()) return nullptr;
    // Card fonts only: a built-in face is in memory, drawn as quickly as a picture is read.
    auto file = fontFiles.find(fam.stylePaths[0]);
    if (file == fontFiles.end()) return nullptr;
    if (!namePicturesRead) readNamePictures();
    for (auto it = namePictures.begin(); it != namePictures.end(); ++it) {
        if (it->family != fam.name || it->text != text || it->capHeight != capHeight) continue;
        if (it->size == file->second.first && it->mtime == file->second.second) return &*it;
        namePictures.erase(it);
        break;
    }
    if (text.find_first_of("\t\n") != std::string::npos) return nullptr;
    OutlineFont *face = previewFace(family, capHeight);
    if (!face) return nullptr;
    std::vector<int> codepoints = utf8ToCodePoints(text);
    // The bounds of the drawn text, from the pen at x 0 on the baseline.
    int left = INT_MAX, right = INT_MIN, top = INT_MIN, bottom = INT_MAX, x = 0;
    for (int c : codepoints) {
        if (c != ' ' && !face->hasGlyph(c)) return nullptr;
        const OutlineFont::Glyph &glyph = face->glyph(c, true);
        if (glyph.failed) return nullptr; // drawn some other way this time, and not saved
        if (glyph.rows > 0 && glyph.width > 0) {
            left = std::min(left, x + glyph.left);
            right = std::max(right, x + glyph.left + glyph.width);
            top = std::max(top, (int)glyph.top);
            bottom = std::min(bottom, (int)glyph.top - (int)glyph.rows);
        }
        x += glyph.advance;
    }
    if (left >= right || top <= bottom) return nullptr;
    NamePicture picture;
    picture.family = fam.name;
    picture.text = text;
    picture.capHeight = capHeight;
    picture.size = file->second.first;
    picture.mtime = file->second.second;
    picture.left = left;
    picture.top = top;
    picture.width = right - left;
    picture.rows = top - bottom;
    int pitch = (picture.width + 3) / 4;
    picture.levels.assign((size_t)pitch * picture.rows, 0);
    x = 0;
    for (int c : codepoints) {
        const OutlineFont::Glyph &glyph = face->glyph(c, true);
        for (int r = 0; r < glyph.rows; r++)
            for (int col = 0; col < glyph.width; col++) {
                int level = glyph.level(r, col);
                if (!level) continue;
                int row = top - glyph.top + r, column = x + glyph.left + col - left;
                uint8_t &byte = picture.levels[row * pitch + column / 4];
                int shift = 6 - 2 * (column & 3);
                byte = (byte & ~(3 << shift)) | (std::max((byte >> shift) & 3, level) << shift);
            }
        x += glyph.advance;
    }
    namePictures.push_back(std::move(picture));
    namePicturesChanged = true;
    return &namePictures.back();
}

int FontHandler::uiCapHeight(int pixels)
{
    OutlineFont *font = uiFont(uiFonts[0], pixels);
    if (!font) return pixels * 3 / 4;
    const OutlineFont::Glyph &h = font->glyph('H');
    return h.top > 0 ? h.top : pixels * 3 / 4;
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

// Its OS/2 weight, 700, would index it as a bold face of a family with no regular one, so it
// is a family of its own, by path, its one face its regular.
void FontHandler::addBuiltinTitle()
{
    if (std::any_of(families.begin(), families.end(), [](const fontFamily &f) { return f.name == TITLE_FAMILY; })) return;
    fontFamily fam;
    fam.name = TITLE_FAMILY;
    fam.fontClass = OutlineFont::SANS_SERIF;
    fam.stylePaths[0] = std::string(BUILTIN) + TITLE_FILE;
    families.push_back(fam);
}

void FontHandler::releaseUiFonts()
{
    if (DisplayList::replaying()) return;
    bool any = false;
    for (UiFont &font : uiFonts) {
        // A size the shown page's display list draws with stays, and its base with it.
        bool kept = false;
        for (auto it = font.sizes.begin(); it != font.sizes.end();) {
            if (it->second && DisplayList::names(it->second.get())) {
                kept = true;
                ++it;
            } else {
                any = true;
                it = font.sizes.erase(it);
            }
        }
        if (!kept && font.base) {
            any = true;
            font.base.reset();
        }
    }
    // textFace's last face may have been one of them.
    if (any) forgetTextFace();
}

void FontHandler::releaseUnusedSizes(bool pastOnly)
{
    if (DisplayList::replaying()) return;
    bool any = false;
    uint32_t pass = facePass;
    // Past only (memory running short, within a layout): those not given out this pass,
    // which their callers may still hold.
    auto trim = [&any, pastOnly, pass](SizedFaces &sized) {
        for (auto it = sized.begin(); it != sized.end();) {
            const SizedFace &sizedFace = it->second;
            if ((sizedFace.face && DisplayList::names(sizedFace.face.get())) || (pastOnly && sizedFace.pass == pass)) ++it;
            else {
                any = true;
                it = sized.erase(it);
            }
        }
    };
    trim(scaledFaces);
    trim(mono.scaled);
    for (auto &family : familyFaces)
        if (closable(family.second)) trim(family.second.scaled);
    // textFace's last face may have been one of them.
    if (any) forgetTextFace();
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
    uiFamily = -1;
    for (int i = 0; i < (int)families.size(); i++)
        if (families[i].name == family) uiFamily = i;
    if (uiFamily < 0) uiFamily = familyIndex(""); // Vera Sans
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
    TextStyle style;
    style.family = uiFamily >= 0 ? uiFamily : familyIndex("");
    style.pixels = pixels;
    textMetrics(style, ascender, descender, lineHeight);
}

const OutlineFont::Glyph *FontHandler::uiGlyph(int index, bool bold, int pixels, bool &realBold, bool gray)
{
    OutlineFont *text = uiFont(uiFonts[bold ? 1 : 0], pixels);
    if (text->hasGlyph(index))
    {
        realBold = bold && !uiBoldSynthetic;
        return &text->glyph(index, gray);
    }
    OutlineFont *icons = uiFont(uiFonts[2], pixels);
    realBold = false;
    if (icons->hasGlyph(index)) return &icons->glyph(index, gray);
    // Then a card family that has it, in gray and at the size asked for (Unifont's bitmaps
    // are 16 pixels, and scaled blocky): the one chosen for the interface's language where
    // it has the character (Japanese menus in Noto Sans CJK JP), else the script's.
    std::vector<int> one{index};
    int family = -1, language = Orthography::find(Translation::current().c_str());
    if (language >= 0) family = langFamily(language, one, 0, 1, OutlineFont::SANS_SERIF);
    if (family < 0) family = scriptFamily(one, 0, 1, OutlineFont::SANS_SERIF);
    if (family >= 0) {
        TextStyle style;
        style.family = family;
        style.pixels = pixels;
        style.bold = bold;
        bool faceBold, faceItalic;
        int scale;
        OutlineFont &face = textFace(style, faceBold, faceItalic, scale);
        if (scale == 1 && face.hasGlyph(index)) {
            realBold = bold && faceBold;
            return &face.glyph(index, gray);
        }
    }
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
    if (!cardFallbacksOpen && !cardFallbacks.empty())
    {
        // Unifont is read from the card as needed; the files are too large to keep in memory.
        cardFallbacksOpen = true;
        for (const auto &path : cardFallbacks)
        {
            auto fallback = std::make_unique<OutlineFont>();
            if (fallback->openFile(path) && fallback->setPixelSize(UNIFONT_PIXELS))
            {
                fallbacks.insert(fallbacks.end() - embeddedFallbacks, std::move(fallback));
                ESP_LOGI(TAG, "Fallback font: %s", path.c_str());
            }
        }
        for (auto &fallback : fallbacks)
            if (fallback->hasGlyph(index)) return fallback->glyph(index);
    }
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

// Faces at the sizes text asks for, each a size added to the face it came from.
static CacheStats::Counter sizedStats("sized faces");

OutlineFont *FontHandler::sizedFace(OutlineFont &base, SizedFaces &sized, int style, int pixels)
{
    SizedFace &entry = sized[{style, pixels}];
    entry.pass = facePass;
    std::unique_ptr<OutlineFont> &face = entry.face;
    if (face) sizedStats.hit();
    else
    {
        sizedStats.miss();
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
            if (openFontPath(face, std::string(std::string_view(faces.paths[style]))) && !face.isScalable())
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
    // The interface's icons, at the size asked for, in their one style.
    if (text.family == ICON_FAMILY) {
        realBold = realItalic = false;
        drawScale = 1;
        return *uiFont(uiFonts[2], text.pixels > 0 ? text.pixels : currentFont.pixels);
    }
    // Text in a family other than the book font's uses the monospace faces, or that family's.
    Faces *faces = nullptr;
    if (text.family == MONO_FAMILY) faces = &mono;
    else if (text.family >= 0 && text.family != bookFamily && familyAt(text.family)) {
        // Given out, so kept open for the rest of this pass of the main loop.
        faces = &familyEntry(text.family);
        faces->handedOut = facePass;
    }
    OutlineFont *base = faces ? setFace(*faces, text.bold, text.italic, realBold, realItalic) : nullptr;
    if (!base) faces = nullptr;
    if (!base) base = &outlineFace(text.bold, text.italic, realBold, realItalic);
    drawScale = 1;
    // Before any font is open, text is set in the interface's own built-in Vera Sans: the
    // splash drawn while the card's fonts are indexed at startup asks for interface text
    // before the families are listed, and found only the book's face, not yet loaded, which
    // measured every line as nothing (the notices' white band too small for their text).
    if (!base->isOpen()) {
        int size = text.pixels > 0 ? text.pixels : currentFont.pixels;
        if (OutlineFont *ui = size > 0 ? uiFont(uiFonts[text.bold ? 1 : 0], size) : nullptr) {
            realBold = text.bold;
            realItalic = false;
            return *ui;
        }
    }
    int pixels = text.pixels > 0 ? text.pixels : currentFont.pixels;
    if (pixels == currentFont.pixels) return *base;
    OutlineFont *sized = sizedFace(*base, faces ? faces->scaled : scaledFaces, realBold + 2 * realItalic, pixels);
    if (sized) return *sized;
    // A bitmap font without a strike near the size draws larger text scaled up. Before a book
    // font is loaded there is no size to scale from: the splash drawn while the card's fonts
    // are indexed at startup asks for interface text before the families are listed.
    if (currentFont.pixels > 0) drawScale = std::max(1, (pixels + currentFont.pixels / 2) / currentFont.pixels);
    return *base;
}

// The OS/2 ulUnicodeRange bit (OpenType's OS/2 table) of the Unicode block holding a code
// point, for the scripts shaping serves, or -1.
static int unicodeRangeBit(int c)
{
    static const struct { int first, last, bit; } blocks[] = {
        {0x0530, 0x058F, 10}, {0x0590, 0x05FF, 11}, {0x0600, 0x06FF, 13}, {0x0700, 0x074F, 71},
        {0x0750, 0x077F, 13}, {0x0780, 0x07BF, 72}, {0x07C0, 0x07FF, 14}, {0x08A0, 0x08FF, 13},
        {0x0900, 0x097F, 15}, {0x0980, 0x09FF, 16}, {0x0A00, 0x0A7F, 17}, {0x0A80, 0x0AFF, 18},
        {0x0B00, 0x0B7F, 19}, {0x0B80, 0x0BFF, 20}, {0x0C00, 0x0C7F, 21}, {0x0C80, 0x0CFF, 22},
        {0x0D00, 0x0D7F, 23}, {0x0D80, 0x0DFF, 73}, {0x0E00, 0x0E7F, 24}, {0x0E80, 0x0EFF, 25},
        {0x0F00, 0x0FFF, 70}, {0x1000, 0x109F, 74}, {0x10A0, 0x10FF, 26}, {0x1200, 0x137F, 75},
        {0x1780, 0x17FF, 80}, {0x1800, 0x18AF, 81}, {0xA8E0, 0xA8FF, 15}, {0xFB1D, 0xFB4F, 58},
        {0xFB50, 0xFDFF, 63}, {0xFE70, 0xFEFF, 67},
    };
    for (const auto &b : blocks)
        if (c >= b.first && c <= b.last) return b.bit;
    return -1;
}

static int characterRangeBit(int c);

// A shaped script's block: by the table its families were first found by, else OpenType's
// whole one, for the scripts that table leaves out (Cherokee, Mongolian, Syriac, Thaana).
static int scriptRangeBit(int c)
{
    int bit = unicodeRangeBit(c);
    return bit >= 0 ? bit : characterRangeBit(c);
}

// Scripts set a character at a time, as they were before shaping: their pages are unchanged.
bool FontHandler::shapedScript(uint32_t script)
{
    switch ((hb_script_t)script) {
    case HB_SCRIPT_COMMON: case HB_SCRIPT_INHERITED: case HB_SCRIPT_UNKNOWN: case HB_SCRIPT_LATIN:
    case HB_SCRIPT_GREEK: case HB_SCRIPT_CYRILLIC: case HB_SCRIPT_HAN: case HB_SCRIPT_HIRAGANA:
    case HB_SCRIPT_KATAKANA: case HB_SCRIPT_BOPOMOFO: case HB_SCRIPT_HANGUL:
        return false;
    default:
        return true;
    }
}

// A family whose style is for some text and not for running text in its script as a whole:
// Kufi (display Arabic), Rashi (a Hebrew style for commentary), and Nastaliq, the style of
// Urdu and Kashmiri, which langFamily chooses for those languages alone.
static bool specialStyle(const FontHandler::fontFamily &fam)
{
    std::string name = fam.name + " " + fam.fontName;
    for (char &c : name) c = tolower((unsigned char)c);
    for (const char *style : {"kufi", "rashi", "nastaliq"})
        if (name.find(style) != std::string::npos) return true;
    return false;
}

// Whether a family's regular face has a character. A search for a character's family may ask
// dozens of families, as the OS/2 ranges they are chosen by are coarse (one minus sign claims
// Mathematical Operators), and every face opened for the asking used to stay open until the
// next book: 89 for Nick Lane's Oxygen, 2.6 MB left wherever free memory was. The book's
// family is asked through its face; any other through its regular face among the families
// kept open (familyFaces), at most FAMILIES_KEPT of them, and a card family's answer is kept
// (familyCoverage): with one face kept for asking, opening MacKay's Information Theory opened
// 1,620 faces from the card for its mathematical symbols, 93 for each, which took 32 of its
// 59 seconds, and the library opened six for each press.
bool FontHandler::familyHas(int family, int codepoint)
{
    if (family == bookFamily) {
        TextStyle style;
        style.family = family;
        bool realBold, realItalic;
        int scale;
        OutlineFont &face = textFace(style, realBold, realItalic, scale);
        return face.isScalable() && face.hasGlyph(codepoint);
    }
    if (!familyAt(family)) return false;
    // A card family's answer, once known, is kept, whether or not its face stays open.
    bool kept = family < EMBEDDED_FAMILY;
    uint64_t key = (uint64_t)family << 32 | (uint32_t)codepoint;
    if (kept)
        if (const bool *known = familyCoverage.find(key)) return *known;
    Faces &faces = familyEntry(family);
    // Not closed while it is opened and asked, should memory run short meanwhile.
    faces.asking++;
    struct Asked {
        Faces &faces;
        ~Asked() { faces.asking--; }
    } asked{faces};
    bool realBold, realItalic;
    OutlineFont *face = setFace(faces, false, false, realBold, realItalic);
    bool has = face && face->isScalable() && face->hasGlyph(codepoint);
    if (kept) familyCoverage.put(key, has);
    return has;
}

FontHandler::Faces &FontHandler::familyEntry(int family)
{
    static bool registered = false;
    if (!registered) {
        Memory::onShortage(releaseFaces);
        registered = true;
    }
    // Added by emplace, which makes its node before it looks for the node's place (as
    // libstdc++'s does), so families closed as that allocation runs short take nothing from
    // under it: operator[] found its place first and kept it across the allocation.
    auto found = familyFaces.find(family);
    Faces *made = found != familyFaces.end()
                      ? &found->second
                      : &familyFaces.emplace(std::piecewise_construct, std::forward_as_tuple(family), std::forward_as_tuple())
                             .first->second;
    Faces &faces = *made;
    faces.used = ++faceUse;
    // Not closed while it is being made, as copying its paths allocates, nor by keeping the
    // others within FAMILIES_KEPT.
    faces.asking++;
    struct Made {
        Faces &faces;
        ~Made() { faces.asking--; }
    } making{faces};
    if (faces.paths[0].empty())
        if (const fontFamily *fam = familyAt(family))
            for (int style = 0; style < 4; style++) faces.paths[style] = fam->stylePaths[style];
    closeFamilies(FAMILIES_KEPT);
    return faces;
}

bool FontHandler::closeFamilies(size_t keep)
{
    bool closed = false;
    while (familyFaces.size() > keep) {
        auto oldest = familyFaces.end();
        for (auto it = familyFaces.begin(); it != familyFaces.end(); ++it)
            if (closable(it->second) && (oldest == familyFaces.end() || it->second.used < oldest->second.used)) oldest = it;
        if (oldest == familyFaces.end()) break;
        familyFaces.erase(oldest);
        closed = true;
    }
    // textFace's last face may have been one of them.
    if (closed) forgetTextFace();
    return closed;
}

// Memory has run short: the families' faces that can be closed are, to be opened again when
// next asked for.
bool FontHandler::releaseFaces()
{
    // Not under a replay of the display list, which draws with them.
    if (DisplayList::replaying()) return false;
    Renderer *renderer = Device::getInstance().renderer;
    if (!renderer) return false;
    FontHandler &fonts = renderer->fontHandler;
    // The sizes not given out this pass first: each holds its hinting's state, a kilobyte or
    // more, and they gathered with every heading's size the book had used.
    size_t before = fonts.sizesOpen();
    fonts.releaseUnusedSizes(true);
    bool closed = fonts.sizesOpen() < before;
    return fonts.closeFamilies(0) || closed;
}

// The card's fallback fonts close with the book that opened them, as its other faces do, and
// open again when a later book needs them: few do, and their tables and caches, opened in the
// middle of a book, stayed wherever free memory was then until the device restarted.
void FontHandler::closeCardFallbacks()
{
    fallbacks.erase(fallbacks.begin(), fallbacks.end() - embeddedFallbacks);
    cardFallbacksOpen = false;
}

static bool blank(int c)
{
    return c == ' ' || c == 0x00A0;
}

// The Unicode range a run of one script is looked for in: that of its first character of its
// own script, else of its first character in any range. A run's punctuation is given the
// run's script (« in a Persian run), but its range is Latin-1's: taken from it, the run was
// looked for among every Latin font, none of which covers the words, each word opening each
// font's file in turn (5,800 opens in Five Selected Short Stories, 740 s on the device), and
// set in a Latin font that happened to cover it before the script's own fonts.
static int runRangeBit(const std::vector<int> &text, int from, int to)
{
    for (int i = from; i < to; i++) {
        hb_script_t script = hb_unicode_script(hb_unicode_funcs_get_default(), text[i]);
        if (script == HB_SCRIPT_COMMON || script == HB_SCRIPT_INHERITED || script == HB_SCRIPT_UNKNOWN) continue;
        int bit = scriptRangeBit(text[i]);
        if (bit >= 0) return bit;
    }
    int bit = -1;
    for (int i = from; i < to && bit < 0; i++) bit = scriptRangeBit(text[i]);
    return bit;
}

int FontHandler::scriptFamily(const std::vector<int> &text, int from, int to, int fontClass)
{
    int bit = runRangeBit(text, from, to);
    if (bit < 0) return -1;
    for (int i = from; i < to; i++)
        if (uncoverable.find(text[i])) return -1;
    auto covers = [&](int family) {
        for (int i = from; i < to; i++)
            if (!blank(text[i]) && !familyHas(family, text[i])) return false;
        return true;
    };
    auto inRange = [&](const fontFamily &fam) {
        return !fam.stylePaths[0].empty() && fam.strikes.empty() && (fam.ranges[bit / 32] & (1u << (bit % 32)));
    };
    // The range's families in the order they are tried: a text face of the style's own kind
    // (serif, sans serif), then any text face, then any. Each run takes the first that has
    // all of it, whatever runs came before, so a page is set the same however its chapter was
    // reached; the first nearly always does.
    int key = bit * 4 + fontClass;
    auto known = scriptFamilies.find(key);
    if (known == scriptFamilies.end()) {
        FamilyOrder order;
        for (int pass = 0; pass < 3; pass++)
            for (int i = 0; i < (int)families.size(); i++) {
                const fontFamily &fam = families[i];
                if (!inRange(fam) || std::find(order.begin(), order.end(), i) != order.end()) continue;
                if (pass < 2 && specialStyle(fam)) continue;
                if (pass == 0 && (fam.fontClass != fontClass || fam.kind != OutlineFont::TEXT)) continue;
                if (pass == 1 && fam.kind != OutlineFont::TEXT) continue;
                order.push_back(i);
            }
        known = scriptFamilies.emplace(key, std::move(order)).first;
    }
    for (int family : known->second)
        if (covers(family)) return family;
    // A search that found nothing is not kept, as another word of the script may be covered;
    // but the code points no family of the range has are, so a word holding one is not
    // searched for again.
    for (int i = from; i < to; i++) {
        if (blank(text[i]) || uncoverable.find(text[i])) continue;
        bool any = false;
        for (int f = 0; f < (int)families.size() && !any; f++)
            any = inRange(families[f]) && familyHas(f, text[i]);
        if (!any) {
            uncoverable.put(text[i], true);
            ESP_LOGI(TAG, "No font has U+%04X", text[i]);
        }
    }
    return -1;
}

// The OS/2 ulUnicodeRange bit of the block holding a character (OpenType's OS/2 table, its
// 123 bits, which name every block), for finding a family that may have it; a character
// beyond the first plane in no block named is in bit 57's "non-plane 0", and one in none at
// all is -1. Sorted, for a binary search.
static int characterRangeBit(int c)
{
    static const struct { int first, last, bit; } blocks[] = {
        {0x0000, 0x007F, 0}, {0x0080, 0x00FF, 1}, {0x0100, 0x017F, 2}, {0x0180, 0x024F, 3},
        {0x0250, 0x02AF, 4}, {0x02B0, 0x02FF, 5}, {0x0300, 0x036F, 6}, {0x0370, 0x03FF, 7},
        {0x0400, 0x04FF, 9}, {0x0500, 0x052F, 9}, {0x0530, 0x058F, 10}, {0x0590, 0x05FF, 11},
        {0x0600, 0x06FF, 13}, {0x0700, 0x074F, 71}, {0x0750, 0x077F, 13}, {0x0780, 0x07BF, 72},
        {0x07C0, 0x07FF, 14}, {0x0900, 0x097F, 15}, {0x0980, 0x09FF, 16}, {0x0A00, 0x0A7F, 17},
        {0x0A80, 0x0AFF, 18}, {0x0B00, 0x0B7F, 19}, {0x0B80, 0x0BFF, 20}, {0x0C00, 0x0C7F, 21},
        {0x0C80, 0x0CFF, 22}, {0x0D00, 0x0D7F, 23}, {0x0D80, 0x0DFF, 73}, {0x0E00, 0x0E7F, 24},
        {0x0E80, 0x0EFF, 25}, {0x0F00, 0x0FFF, 70}, {0x1000, 0x109F, 74}, {0x10A0, 0x10FF, 26},
        {0x1100, 0x11FF, 28}, {0x1200, 0x137F, 75}, {0x1380, 0x139F, 75}, {0x13A0, 0x13FF, 76},
        {0x1400, 0x167F, 77}, {0x1680, 0x169F, 78}, {0x16A0, 0x16FF, 79}, {0x1700, 0x171F, 84},
        {0x1720, 0x173F, 84}, {0x1740, 0x175F, 84}, {0x1760, 0x177F, 84}, {0x1780, 0x17FF, 80},
        {0x1800, 0x18AF, 81}, {0x1900, 0x194F, 93}, {0x1950, 0x197F, 94}, {0x1980, 0x19DF, 95},
        {0x19E0, 0x19FF, 80}, {0x1A00, 0x1A1F, 96}, {0x1B00, 0x1B7F, 27}, {0x1B80, 0x1BBF, 112},
        {0x1C00, 0x1C4F, 113}, {0x1C50, 0x1C7F, 114}, {0x1D00, 0x1D7F, 4}, {0x1D80, 0x1DBF, 4},
        {0x1DC0, 0x1DFF, 6}, {0x1E00, 0x1EFF, 29}, {0x1F00, 0x1FFF, 30}, {0x2000, 0x206F, 31},
        {0x2070, 0x209F, 32}, {0x20A0, 0x20CF, 33}, {0x20D0, 0x20FF, 34}, {0x2100, 0x214F, 35},
        {0x2150, 0x218F, 36}, {0x2190, 0x21FF, 37}, {0x2200, 0x22FF, 38}, {0x2300, 0x23FF, 39},
        {0x2400, 0x243F, 40}, {0x2440, 0x245F, 41}, {0x2460, 0x24FF, 42}, {0x2500, 0x257F, 43},
        {0x2580, 0x259F, 44}, {0x25A0, 0x25FF, 45}, {0x2600, 0x26FF, 46}, {0x2700, 0x27BF, 47},
        {0x27C0, 0x27EF, 38}, {0x27F0, 0x27FF, 37}, {0x2800, 0x28FF, 82}, {0x2900, 0x297F, 37},
        {0x2980, 0x29FF, 38}, {0x2A00, 0x2AFF, 38}, {0x2B00, 0x2BFF, 37}, {0x2C00, 0x2C5F, 97},
        {0x2C60, 0x2C7F, 29}, {0x2C80, 0x2CFF, 8}, {0x2D00, 0x2D2F, 26}, {0x2D30, 0x2D7F, 98},
        {0x2D80, 0x2DDF, 75}, {0x2DE0, 0x2DFF, 9}, {0x2E00, 0x2E7F, 31}, {0x2E80, 0x2EFF, 59},
        {0x2F00, 0x2FDF, 59}, {0x2FF0, 0x2FFF, 59}, {0x3000, 0x303F, 48}, {0x3040, 0x309F, 49},
        {0x30A0, 0x30FF, 50}, {0x3100, 0x312F, 51}, {0x3130, 0x318F, 52}, {0x3190, 0x319F, 59},
        {0x31A0, 0x31BF, 51}, {0x31C0, 0x31EF, 61}, {0x31F0, 0x31FF, 50}, {0x3200, 0x32FF, 54},
        {0x3300, 0x33FF, 55}, {0x3400, 0x4DBF, 59}, {0x4DC0, 0x4DFF, 99}, {0x4E00, 0x9FFF, 59},
        {0xA000, 0xA48F, 83}, {0xA490, 0xA4CF, 83}, {0xA500, 0xA63F, 12}, {0xA640, 0xA69F, 9},
        {0xA700, 0xA71F, 5}, {0xA720, 0xA7FF, 29}, {0xA800, 0xA82F, 100}, {0xA840, 0xA87F, 53},
        {0xA880, 0xA8DF, 115}, {0xA900, 0xA92F, 116}, {0xA930, 0xA95F, 117}, {0xAA00, 0xAA5F, 118},
        {0xAC00, 0xD7AF, 56}, {0xE000, 0xF8FF, 60}, {0xF900, 0xFAFF, 61}, {0xFB00, 0xFB4F, 62},
        {0xFB50, 0xFDFF, 63}, {0xFE00, 0xFE0F, 91}, {0xFE10, 0xFE1F, 65}, {0xFE20, 0xFE2F, 64},
        {0xFE30, 0xFE4F, 65}, {0xFE50, 0xFE6F, 66}, {0xFE70, 0xFEFF, 67}, {0xFF00, 0xFFEF, 68},
        {0xFFF0, 0xFFFF, 69}, {0x10000, 0x1007F, 101}, {0x10080, 0x100FF, 101}, {0x10100, 0x1013F, 101},
        {0x10140, 0x1018F, 102}, {0x10190, 0x101CF, 119}, {0x101D0, 0x101FF, 120}, {0x10280, 0x1029F, 121},
        {0x102A0, 0x102DF, 121}, {0x10300, 0x1032F, 85}, {0x10330, 0x1034F, 86}, {0x10380, 0x1039F, 103},
        {0x103A0, 0x103DF, 104}, {0x10400, 0x1044F, 87}, {0x10450, 0x1047F, 105}, {0x10480, 0x104AF, 106},
        {0x10800, 0x1083F, 107}, {0x10900, 0x1091F, 58}, {0x10920, 0x1093F, 121}, {0x10A00, 0x10A5F, 108},
        {0x12000, 0x123FF, 110}, {0x12400, 0x1247F, 110}, {0x1D000, 0x1D0FF, 88}, {0x1D100, 0x1D1FF, 88},
        {0x1D200, 0x1D24F, 88}, {0x1D300, 0x1D35F, 109}, {0x1D360, 0x1D37F, 111}, {0x1D400, 0x1D7FF, 89},
        {0x1F000, 0x1F02F, 122}, {0x1F030, 0x1F09F, 122}, {0x20000, 0x2A6DF, 59}, {0x2F800, 0x2FA1F, 61},
        {0xE0000, 0xE007F, 92}, {0xE0100, 0xE01EF, 91}, {0xF0000, 0xFFFFD, 90}, {0x100000, 0x10FFFD, 90}
    };
    int lo = 0, hi = (int)(sizeof blocks / sizeof blocks[0]) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (c < blocks[mid].first) hi = mid - 1;
        else if (c > blocks[mid].last) lo = mid + 1;
        else return blocks[mid].bit;
    }
    return c >= 0x10000 && c <= 0x10FFFF ? 57 : -1;
}

int FontHandler::characterFamily(int c, int fontClass)
{
    int bit = characterRangeBit(c);
    if (bit < 0 || uncoverable.find(c)) return -1;
    // Kept for the character and class, in a fixed table.
    uint64_t key = (uint64_t)c << 3 | (fontClass & 7);
    if (const int *known = characterFamilies.find(key)) return *known;
    // The families of the block in a fixed order: text faces of the class, then any text
    // face, then any, styles for some text alone (Kufi, Rashi, Nastaliq) last; the first that
    // has the character.
    int found = -1;
    for (int pass = 0; pass < 3 && found < 0; pass++)
        for (int i = 0; i < (int)families.size() && found < 0; i++) {
            const fontFamily &fam = families[i];
            if (fam.stylePaths[0].empty() || !fam.strikes.empty() || !(fam.ranges[bit / 32] & (1u << (bit % 32)))) continue;
            bool special = specialStyle(fam), text = fam.kind == OutlineFont::TEXT;
            if (pass == 0 && (special || !text || fam.fontClass != fontClass)) continue;
            if (pass == 1 && (special || !text || fam.fontClass == fontClass)) continue;
            if (pass == 2 && text && !special) continue;
            if (familyHas(i, c)) found = i;
        }
    if (found < 0) {
        uncoverable.put(c, true);
        ESP_LOGI(TAG, "No font has U+%04X", c);
    }
    characterFamilies.put(key, found);
    keepCharacterFamily(c, fontClass, found);
    return found;
}

// fonts.chars, beside the font index: a line naming its format and the families it was made
// for (a hash of each family's name, faces, and its regular face's size and time, in order),
// then a line for each search characterFamily made: the character in hexadecimal, the class,
// and the family's index, or -1 for none. A search's line is added as it is made, so a
// search is made once on a card whatever restarts and books come between; other families
// start the file again.
#define CHARACTER_FAMILIES_MAGIC "DIPTYX-CHARS 1"
static const int CHARACTER_FAMILIES_KEPT = 16384;   // lines read at most, past which searches repeat

static std::string characterFamiliesPath()
{
    return std::string(Device::getInstance().deviceSettings.storeDataOnSD ? "/sdcard/book_data" : "/littlefs/books") + "/fonts.chars";
}

void FontHandler::readCharacterFamilies()
{
    uint32_t hash = 2166136261u;
    auto mix = [&hash](const std::string &text) {
        for (unsigned char c : text) hash = (hash ^ c) * 16777619u;
        hash = (hash ^ 0xff) * 16777619u;
    };
    for (const auto &fam : families) {
        mix(fam.name);
        for (const auto &path : fam.stylePaths) mix(path);
        auto file = fontFiles.find(fam.stylePaths[0]);
        if (file != fontFiles.end()) mix(std::to_string(file->second.first) + " " + std::to_string(file->second.second));
    }
    char header[48];
    snprintf(header, sizeof header, "%s %08x\n", CHARACTER_FAMILIES_MAGIC, (unsigned)hash);
    characterFamiliesHeader = header;
    characterFamiliesStale = true;
    FILE *f = fopen(characterFamiliesPath().c_str(), "r");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    if (!f) return;
    char line[64];
    int read = 0;
    if (fgets(line, sizeof line, f) && characterFamiliesHeader == line) {
        characterFamiliesStale = false;
        unsigned c;
        int fontClass, family;
        while (read < CHARACTER_FAMILIES_KEPT && fgets(line, sizeof line, f) &&
               sscanf(line, "%x %d %d", &c, &fontClass, &family) == 3) {
            if (family < -1 || family >= (int)families.size()) continue;
            characterFamilies.put((uint64_t)c << 3 | (fontClass & 7), family);
            if (family < 0) uncoverable.put(c, true);
            read++;
        }
    }
    Memory::released(f, fclose);
    ESP_LOGI(TAG, "Read %d characters' families%s", read, characterFamiliesStale ? " (the fonts changed)" : "");
}

void FontHandler::keepCharacterFamily(int c, int fontClass, int family)
{
    if (characterFamiliesHeader.empty()) return;   // before the families are indexed
    FILE *f = fopen(characterFamiliesPath().c_str(), characterFamiliesStale ? "w" : "a");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    if (!f) return;
    bool ok = !characterFamiliesStale || fputs(characterFamiliesHeader.c_str(), f) >= 0;
    ok = ok && fprintf(f, "%x %d %d\n", (unsigned)c, fontClass, family) > 0;
    ok = Memory::released(f, fclose) == 0 && ok;
    if (ok) characterFamiliesStale = false;
}

int FontHandler::partialFamily(const std::vector<int> &text, int from, int to, int fontClass)
{
    int bit = runRangeBit(text, from, to);
    if (bit < 0) return -1;
    int key = bit * 4 + fontClass;
    auto known = partialFamilies.find(key);
    if (known != partialFamilies.end()) return known->second;
    // Chosen by the families' order alone, not by the text that first asks, so a page is set
    // the same however its chapter was reached: a text face of the class, then any.
    int chosen = -1;
    for (int pass = 0; pass < 2 && chosen < 0; pass++)
        for (int i = 0; i < (int)families.size() && chosen < 0; i++) {
            const fontFamily &fam = families[i];
            if (fam.stylePaths[0].empty() || !fam.strikes.empty() || !(fam.ranges[bit / 32] & (1u << (bit % 32)))) continue;
            if (pass == 0 && (specialStyle(fam) || fam.fontClass != fontClass || fam.kind != OutlineFont::TEXT)) continue;
            TextStyle style;
            style.family = i;
            bool realBold, realItalic;
            int scale;
            if (textFace(style, realBold, realItalic, scale).isScalable()) chosen = i;
        }
    if (chosen >= 0) ESP_LOGI(TAG, "%s sets what it has of text in Unicode range %d", families[chosen].name.c_str(), bit);
    partialFamilies[key] = chosen;
    return chosen;
}

int FontHandler::langFamily(int language, const std::vector<int> &text, int from, int to, int fontClass)
{
    if (language < 0) return -1;
    // The families that have the language's letters, in the order they are tried, kept for
    // the language and class: its own style first where it has one (Nastaliq for Urdu and
    // Kashmiri, as CSS Fonts 4 asks), then text faces of the class, then any text face, then
    // any, styles for other text last.
    int key = language * 4 + fontClass;
    auto known = langFamilies.find(key);
    if (known == langFamilies.end()) {
        const char *tag = Orthography::tag(language);
        bool nastaliq = !strcmp(tag, "ur") || !strcmp(tag, "ks");
        auto rank = [&](const fontFamily &fam) {
            std::string name = fam.name + " " + fam.fontName;
            for (char &c : name) c = tolower((unsigned char)c);
            if (nastaliq && name.find("nastaliq") != std::string::npos) return 0;
            if (specialStyle(fam)) return 4;
            if (fam.kind == OutlineFont::TEXT && fam.fontClass == fontClass) return 1;
            if (fam.kind == OutlineFont::TEXT) return 2;
            return 3;
        };
        std::vector<std::pair<int, int>> ranked;
        for (int i = 0; i < (int)families.size(); i++) {
            const fontFamily &fam = families[i];
            if (fam.stylePaths[0].empty() || !fam.strikes.empty()) continue;
            if (fam.langs[language / 32] & (1u << (language % 32))) ranked.push_back({rank(fam), i});
        }
        std::stable_sort(ranked.begin(), ranked.end(), [](auto a, auto b) { return a.first < b.first; });
        FamilyOrder order;
        for (auto [r, i] : ranked) order.push_back(i);
        if (!order.empty())
            ESP_LOGI(TAG, "%s sets text in %s, %s class", families[order[0]].name.c_str(), tag,
                     fontClass == OutlineFont::SANS_SERIF ? "sans serif" : fontClass == OutlineFont::MONOSPACE ? "monospace" : "serif");
        known = langFamilies.emplace(key, std::move(order)).first;
    }
    // The first that has the run's characters too (a language's text may hold others: the
    // Quran's marks in Arabic).
    for (int family : known->second) {
        bool all = true;
        for (int i = from; i < to && all; i++) all = blank(text[i]) || familyHas(family, text[i]);
        if (all) return family;
    }
    return -1;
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

void FontHandler::offerBookFonts(const void *owner, BookFonts fonts)
{
    withdrawBookFonts(owner);
    bookFontSources.push_back({owner, std::move(fonts)});
}

void FontHandler::withdrawBookFonts(const void *owner)
{
    bookFontSources.erase(std::remove_if(bookFontSources.begin(), bookFontSources.end(),
                                         [&](const auto &source) { return source.first == owner; }),
                          bookFontSources.end());
}

std::string FontHandler::bookFont(const std::string &path, int &fontClass)
{
    fontClass = NO_CLASS;
    return bookFontSources.empty() ? std::string() : bookFontSources.back().second(path, fontClass);
}

bool FontHandler::familyUsable(int index)
{
    if (index < EMBEDDED_FAMILY || index - EMBEDDED_FAMILY >= (int)embeddedFamilies.size()) return familyAt(index) != nullptr;
    fontFamily &fam = *embeddedFamilies[index - EMBEDDED_FAMILY];
    if (fam.bookFontState == 0) {
        int fontClass = NO_CLASS;
        const std::string &path = fam.stylePaths[0];
        std::string cached = path.rfind(BOOK_FONT, 0) == 0 ? bookFont(path.substr(strlen(BOOK_FONT)), fontClass) : std::string();
        fam.bookFontState = cached.empty() ? -1 : 1;
        if (!cached.empty()) fam.fontClass = fontClass;
        // A font that cannot be had is not used: its text is set as the font-family list
        // goes on, in the card's fonts.
    }
    return fam.bookFontState > 0;
}

const FontHandler::fontFamily *FontHandler::familyAt(int index) const
{
    if (index >= 0 && index < (int)families.size()) return &families[index];
    if (index >= EMBEDDED_FAMILY && index - EMBEDDED_FAMILY < (int)embeddedFamilies.size()) return embeddedFamilies[index - EMBEDDED_FAMILY].get();
    return nullptr;
}

// A book's faces, the card's and its own, are released when another book is opened, along
// with the files its own read from (the next book numbers its own anew), and so are the book
// font's faces at the other sizes its styles asked for: kept for every book, they grew with
// each new size across a library. The card's families' faces kept open from book to book
// left their tables wherever free memory was as each book opened them, and PSRAM's largest
// block fell by a third over 24 books (test_opening_books_holds_memory); what they know of
// their characters is kept instead (familyCoverage), so asking again opens nothing.
void FontHandler::useBook(const std::string &book)
{
    forgetTextFace();
    statusFamily = BOOK_FAMILY;
    if (book == currentBook) return;
    familyFaces.clear();
    closeCardFallbacks();
    scaledFaces.clear();
    mono.scaled.clear();
    // Swapped with an empty list rather than cleared, so its storage goes too: kept, it held
    // the most families any book had (1.9 KB of the lasting pool) from book to book.
    decltype(embeddedFamilies)().swap(embeddedFamilies);
    decltype(familyByName)().swap(familyByName);   // and its buckets, which clear keeps
    // The choices name the last book's own families by number, which this book reuses.
    faceChoices.clear();
    // The last book's shaped words are of faces just closed, never to be asked for again;
    // left to give way one by one to this book's, they held the middle of the heap apart.
    OutlineFont::releaseShaped();
    BookFontCache::closeFiles();
    currentBook = book;
}

// Kept until the next book opened, a book's faces held memory the library and its catalog
// then had to work without: on the X3, about 10 KB a face.
void FontHandler::closeBookFaces()
{
    // The display list names faces: nothing replays it after this.
    DisplayList::clear();
    forgetTextFace();
    for (auto &style : outlineStyles) style.reset();
    for (auto &style : mono.styles) style.reset();
    fallbacks.clear();
    embeddedFallbacks = 0;
    closeCardFallbacks();
    previews.clear();
    familyFaces.clear();
    scaledFaces.clear();
    mono.scaled.clear();
}

void FontHandler::closeForMode()
{
    closeBookFaces();
    closeBook();
    std::string().swap(currentBook);   // emptied, it kept the book's path's room
    // The families tried for a script, a range, and a language: made again as a mode's text
    // first asks (a pass over the families), rather than kept in whichever mode made them.
    decltype(scriptFamilies)().swap(scriptFamilies);
    decltype(partialFamilies)().swap(partialFamilies);
    decltype(langFamilies)().swap(langFamilies);
    for (UiFont &font : uiFonts) {
        decltype(font.sizes)().swap(font.sizes);
        font.base.reset();
    }
    outline.close();
    decltype(previews)().swap(previews);
    if (namePicturesChanged) saveNamePictures();
    decltype(namePictures)().swap(namePictures);
    namePicturesRead = false;
    decltype(fallbacks)().swap(fallbacks);
    OutlineFont::forgetGlyphs();
    OutlineFont::releaseShaped();
    forgetTextFace();
}

void FontHandler::closeBook()
{
    useBook(std::string());
    for (auto &style : outlineStyles) style.reset();
    for (auto &style : mono.styles) style.reset();
    fallbacks.clear();
    embeddedFallbacks = 0;
    cardFallbacksOpen = false;
    previews.clear();
}

// How well a face of a weight suits a style, as CSS matches weights; lower is better. A face
// of 600 or more serves the bold styles: the heaviest from 700 up first, then lighter. A
// lighter face serves the regular ones: 400, then up to 500, then lighter, then heavier.
static int weightRank(int weight, bool bold)
{
    if (bold) return weight >= 700 ? weight - 700 : 10000 + 700 - weight;
    return weight >= 400 && weight <= 500 ? weight - 400 : weight < 400 ? 1000 + 400 - weight : 2000 + weight - 500;
}

void FontHandler::addEmbeddedFace(const std::string &book, const std::string &family, int weightLow, int weightHigh,
                                  bool italic, const std::string &inBook)
{
    // The book's faces last as long as the book is open, whatever layout's arena names them.
    Memory::Region::Use region(Memory::modePool());
    std::string path = BOOK_FONT + inBook;
    useBook(book);
    auto at = std::find_if(embeddedFamilies.begin(), embeddedFamilies.end(),
                           [&](const std::unique_ptr<fontFamily> &f) { return strcasecmp(f->fontName.c_str(), family.c_str()) == 0; });
    if (at == embeddedFamilies.end()) {
        if (embeddedFamilies.size() >= EMBEDDED_MOST) return;
        auto fam = std::make_unique<fontFamily>();
        fam->name = fam->label = fam->fontName = family;
        fam->fontClass = NO_CLASS;
        embeddedFamilies.push_back(std::move(fam));
        familyByName.clear();
        at = embeddedFamilies.end() - 1;
    }
    fontFamily *known = at->get();
    // A variable font's range serves at the weight in it nearest the style's.
    bool bold = weightHigh >= 600;
    int target = bold ? 700 : 400;
    int weight = std::max(weightLow, std::min(weightHigh, target));
    int rank = weightRank(weight, bold);
    int style = bold + 2 * italic;
    if (known->stylePaths[style] == path) return;
    if (known->styleRanks[style] >= 0 && known->styleRanks[style] <= rank) return; // a better face holds it
    known->stylePaths[style] = path;
    known->styleRanks[style] = rank;
    // Until the family has a regular face, the first of any style stands in for it.
    if (known->stylePaths[0].empty()) known->stylePaths[0] = path;
    // A face replacing another in this family's slots is opened again when next used, and
    // a new regular face is asked for anew.
    if (familyFaces.erase(EMBEDDED_FAMILY + (int)(at - embeddedFamilies.begin()))) forgetTextFace();
    if (style == 0) known->bookFontState = 0;
    ESP_LOGI(TAG, "The book's font %s: %s %d%s", path.c_str(), family.c_str(), weight, italic ? " italic" : "");
}

const char *const FontHandler::GROUP_NAMES[GROUPS] = {"Serif", "Sans serif", "Monospace", "Script", "Display",
                                                       "Serif, incomplete", "Sans serif, incomplete", "Bitmap"};

int FontHandler::familyGroup(const fontFamily &fam)
{
    if (!fam.strikes.empty() || fam.stylePaths[0].empty()) return BITMAP;
    if (fam.kind == OutlineFont::CURSIVE) return SCRIPT;
    if (fam.kind == OutlineFont::FANTASY || fam.kind == OutlineFont::SYMBOL) return DISPLAY;
    if (fam.fontClass == OutlineFont::MONOSPACE) return MONOSPACE_GROUP;
    bool serif = fam.fontClass == OutlineFont::SERIF;
    if (fam.complete()) return serif ? SERIF_TEXT : SANS_TEXT;
    return serif ? SERIF_INCOMPLETE : SANS_INCOMPLETE;
}

static CacheStats::Counter familyStats("families by name");

int FontHandler::findFamily(const std::string &name)
{
    Memory::KeptString key(name.data(), name.size());
    for (char &c : key) c = tolower((unsigned char)c);
    auto known = familyByName.find(key);
    if (known != familyByName.end()) {
        familyStats.hit();
        return known->second;
    }
    familyStats.miss();
    int found = -1;
    for (int i = 0; found < 0 && i < (int)embeddedFamilies.size(); i++)
        if (strcasecmp(embeddedFamilies[i]->fontName.c_str(), name.c_str()) == 0) found = EMBEDDED_FAMILY + i;
    for (int i = 0; found < 0 && i < (int)families.size(); i++)
        if (strcasecmp(families[i].name.c_str(), name.c_str()) == 0 || strcasecmp(families[i].label.c_str(), name.c_str()) == 0 ||
            strcasecmp(families[i].fontName.c_str(), name.c_str()) == 0) found = i;
    familyByName[key] = found;
    familyStats.holds(0, familyByName.size());
    return found;
}

int FontHandler::fallbackScale(int pixels) const
{
    if (pixels <= 0 || currentFont.pixels <= 0 || pixels <= currentFont.pixels) return 1;
    return std::max(1, (pixels + currentFont.pixels / 2) / currentFont.pixels);
}

int FontHandler::textWidth(int index, const TextStyle &style)
{
    if (uniFontEnabled) return (fallbackWidth(index) + style.bold) * fallbackScale(style.pixels);
    bool realBold, realItalic;
    int drawScale;
    OutlineFont &face = textFace(style, realBold, realItalic, drawScale);
    if (!face.hasGlyph(index)) {
        TextStyle found = style;
        if (searchedStyle(index, found)) return textWidth(index, found);
        return (fallbackWidth(index) + style.bold) * fallbackScale(style.pixels);
    }
    return (face.advance(index) + (style.bold && !realBold)) * drawScale;
}

// A character the style's face lacks is looked for in the card's scalable families
// (characterFamily) before Unifont, by everything that measures or draws text, so a glyph
// is found in one order however the text is set: the style's face, the card's scalable
// families, then the fallback fonts. The text setter chooses faces this way too
// (TextSetter::chooseFace), and also by the text's language and the book's own fonts; what
// it has not chosen for (a table's columns measured ahead, a tab, a character measured
// before its word is shaped) found Unifont first, and opened it from the card. Controls,
// which no font draws, are not looked for.
bool FontHandler::searchedStyle(int index, TextStyle &style)
{
    if (uniFontEnabled || style.family == ICON_FAMILY || index < 0x20 || (index >= 0x7F && index < 0xA0)) return false;
    int fontClass = OutlineFont::SANS_SERIF;
    if (style.family == MONO_FAMILY) fontClass = OutlineFont::MONOSPACE;
    else if (const fontFamily *fam = familyAt(style.family == BOOK_FAMILY ? bookFamily : style.family)) fontClass = fam->fontClass;
    int family = characterFamily(index, fontClass);
    if (family < 0 || family == style.family) return false;
    style.family = family;
    return true;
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

int FontHandler::xHeight(const TextStyle &style)
{
    if (uniFontEnabled) return 8 * fallbackScale(style.pixels);
    bool realBold, realItalic;
    int drawScale;
    OutlineFont &face = textFace(style, realBold, realItalic, drawScale);
    return face.xHeight * drawScale;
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


void FontHandler::reserveCaches()
{
    characterFamilies.reserve();
    faceChoices.reserve();
    uncoverable.reserve();
    familyCoverage.reserve();
}

void FontHandler::indexFonts() {
    reserveCaches();
    forgetTextFace();
    families.clear();
    familyFaces.clear();   // by the old families' numbers
    scriptFamilies.clear();
    partialFamilies.clear();
    langFamilies.clear();
    characterFamilies.clear();
    faceChoices.clear();
    uncoverable.clear();
    familyCoverage.clear();
    familyByName.clear();
    // Indexing again, after fonts arrive while the device runs, replaces the card's fallbacks,
    // which come before the built-in ones in the chain.
    closeCardFallbacks();
    cardFallbacks.clear();

    fontFamily uniFont;
    uniFont.name = "UniFont";
    uniFont.strikes = {UNIFONT_PIXELS};
    uniFont.fontClass = OutlineFont::SANS_SERIF;
    families.push_back(uniFont);


    int64_t t0 = esp_timer_get_time();
    const char *fontsDir = "/sdcard/fonts";
    // The folder read in one pass through FatFS, with each file's size and time: a stat of
    // each, after listing it, searched the folder again (1.1 s for 85 fonts).
    std::map<std::string, std::pair<long, long long>> listed;
    std::vector<SDCard::DirectoryEntry> entries;
    uint32_t cluster = 0;
    SDCard *card = Device::getInstance().sd;
    // A board without the card's fonts (board.h) lists none.
    bool read = !BOARD_CARD_FONTS || (card && card->readDirectory(fontsDir, cluster, entries));
    DIR *dir = read ? nullptr : opendir(fontsDir);
    if (BOARD_CARD_FONTS && !dir && errno == ENOENT && mkdir(fontsDir, 0755) == 0) {
        ESP_LOGI(TAG, "Created fonts directory: %s", fontsDir);
        dir = opendir(fontsDir);
    }
    if (!dir && !read) ESP_LOGE(TAG, "Could not open fonts directory %s (errno=%d)", fontsDir, errno);
    std::vector<std::string> names;
    for (const auto &entry : entries)
        if (!entry.directory) {
            names.push_back(entry.name);
            listed[entry.name] = {(long)entry.size, (long long)entry.modified};
        }

    std::vector<std::string> outlineFiles, classFiles;
    struct dirent *entry;
    while (dir && (entry = readdir(dir)) != nullptr) names.push_back(entry->d_name);
    for (const std::string &fname : names) {

        // skip . and ..
        if (fname == "." || fname == "..") continue;

        std::string ext = fname.size() > 4 ? fname.substr(fname.size() - 4) : "";
        for (char &c : ext) c = tolower(c);
        if (ext == ".ttf" || ext == ".otf" || ext == ".otb" || ext == ".pfb" || ext == ".pfa" || ext == ".ttc" ||
            ext == ".otc")
            outlineFiles.push_back(fname);
        else if (fname.size() > 8 && strcasecmp(fname.c_str() + fname.size() - 8, ".classes") == 0) classFiles.push_back(fname);
        else if (fname.size() > 5 && fname.substr(fname.size() - 5) == ".yaff")
            ESP_LOGW(TAG, "%s: YAFF fonts are no longer read; convert them with convert_yaff_fonts.py", fname.c_str());
    }

    if (dir) closedir(dir);

    // Sort by name, so unifont comes before unifont_upper in the fallback chain.
    std::sort(outlineFiles.begin(), outlineFiles.end());
    int64_t t1 = esp_timer_get_time();
    indexOutlineFonts(outlineFiles, listed);
    int64_t t2 = esp_timer_get_time();
    addBuiltinFamily();
    addBuiltinSerif();
    addBuiltinTitle();
    findMonoFonts(outlineFiles);
    applyClassFiles(fontsDir, classFiles);
    int64_t t3 = esp_timer_get_time();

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
    // Each name, and each name without its foundry, counted once: comparing every family with
    // every other took 4 billion instructions for 2,000 families.
    std::vector<std::string> shortNames;
    std::unordered_map<std::string, int> fullCount, shortCount;
    for (const auto &fam : families) {
        shortNames.push_back(displayName(fam.name));
        fullCount[fam.name]++;
        shortCount[shortNames.back()]++;
    }
    for (size_t i = 0; i < families.size(); i++) {
        auto &fam = families[i];
        fam.label = shortNames[i];
        // Another family named so, in full or without its foundry, besides this one.
        int full = fullCount[fam.label] - (fam.name == fam.label ? 1 : 0);
        int other = shortCount[fam.label] - 1;
        if (full > 0 || other > 0) fam.label = fam.name;
    }
    std::sort(families.begin(), families.end(),
              [](const fontFamily &a, const fontFamily &b) { return strcasecmp(a.label.c_str(), b.label.c_str()) < 0; });
    familyByName.clear();
    // The searches for characters' families made before, with these families.
    readCharacterFamilies();

    int64_t t4 = esp_timer_get_time();
    snprintf(indexTimings, sizeof indexTimings, "%d files listed in %lld ms, indexed in %lld ms (%s), built-in %lld ms, names %lld ms",
             (int)outlineFiles.size(), (long long)((t1 - t0) / 1000), (long long)((t2 - t1) / 1000), outlineTimings,
             (long long)((t3 - t2) / 1000), (long long)((t4 - t3) / 1000));
    printf("Indexed %zu families from %s\n", families.size(), fontsDir);
}


// A font collection may say what its families are, where the fonts themselves do not (many
// leave their OS/2 classification empty), in a file ending .classes beside them: a line for
// each family, its name (as the font names it), a tab, and serif, sans-serif, monospace,
// cursive, fantasy, or symbol. Lines beginning # are comments. It overrides what the fonts
// declare or the glyphs suggest.
void FontHandler::applyClassFiles(const char *dir, const std::vector<std::string> &fileNames)
{
    static const struct { const char *name; int fontClass, kind; } classes[] = {
        {"serif", OutlineFont::SERIF, OutlineFont::TEXT},
        {"sans-serif", OutlineFont::SANS_SERIF, OutlineFont::TEXT},
        {"monospace", OutlineFont::MONOSPACE, OutlineFont::TEXT},
        {"cursive", -1, OutlineFont::CURSIVE},
        {"fantasy", -1, OutlineFont::FANTASY},
        {"symbol", -1, OutlineFont::SYMBOL},
    };
    std::unordered_map<std::string, fontFamily *> byName;
    for (auto &fam : families) byName[fam.fontName.empty() ? fam.name : fam.fontName] = &fam;
    for (const auto &fileName : fileNames) {
        FILE *file = fopen((std::string(dir) + "/" + fileName).c_str(), "r");
        auto unwind_file = Memory::onUnwind([&] { if (file) fclose(file); });
        if (!file) continue;
        char line[256];
        while (fgets(line, sizeof line, file)) {
            line[strcspn(line, "\r\n")] = 0;
            char *tab = strchr(line, '\t');
            if (line[0] == '#' || !tab) continue;
            *tab = 0;
            auto found = byName.find(line);
            if (found == byName.end()) continue;
            for (const auto &c : classes)
                if (strcasecmp(tab + 1, c.name) == 0) {
                    if (c.fontClass >= 0) found->second->fontClass = c.fontClass;
                    found->second->kind = c.kind;
                }
        }
        Memory::released(file, fclose);
    }
}

// Fonts are grouped into families by the family name in the font. The family is listed as
// its regular face (neither bold nor italic, by the font's style), offered at each of the
// point sizes above, or at its strikes' sizes if it is a bitmap font. Its other faces serve
// bold and italic text. A face whose family has no regular one is
// listed on its own, with its style in the name. Unifont instead joins the fallback
// chain, ahead of the built-in subsets.
// The font index records what describing each font file found, so boot opens only fonts
// that are new or changed. Its first line names its format and FONT_INDEX_VERSION, so it is
// kept across firmware updates (each entry's size and time find the fonts changed since).
// Then each file has a line of tab-separated fields: its name, size, and time, whether it
// describes as a font, and, if so, its family, style, bold, italic, setsText, class, and
// strikes. Boot writes it beside the book data when anything changed.
// Raise it whenever how a font file is described changes: what makes it usable, its family
// and style names, bold and italic, whether it sets text, its class, its strikes. Version 1
// named the firmware build instead, so every update indexed the fonts again (5.5 s for 24
// families).
#define FONT_INDEX_MAGIC "DIPTYX-FONTS"
#define FONT_INDEX_VERSION 6   // 3: each file's Kind, and monospace as declared; 4: its weight; 5: its Unicode ranges;
                               // 6: its languages (with the orthography tables' identity)

struct FontIndexEntry {
    long size = 0;
    long long mtime = 0;
    bool usable = false;
    std::string family, style;
    bool bold = false, italic = false, setsText = false;
    int fontClass = OutlineFont::SERIF;
    int kind = OutlineFont::TEXT;
    int weight = 400;
    uint32_t ranges[4] = {};
    uint32_t langs[4] = {};
    std::vector<int> strikes;
};

// The index's first line: its format, and the orthography tables its language sets were
// judged by.
static std::string fontIndexHeader()
{
    return std::string(FONT_INDEX_MAGIC " ") + std::to_string(FONT_INDEX_VERSION) + " " + Orthography::tableId() + "\n";
}

static std::string fontIndexPath()
{
    return std::string(Device::getInstance().deviceSettings.storeDataOnSD ? "/sdcard/book_data" : "/littlefs/books") + "/fonts.idx";
}

static std::map<std::string, FontIndexEntry> readFontIndex()
{
    std::map<std::string, FontIndexEntry> index;
    FILE *f = fopen(fontIndexPath().c_str(), "r");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    if (!f) return index;
    std::string header = fontIndexHeader();
    char line[512];
    if (!fgets(line, sizeof line, f) || header != line) {
        Memory::released(f, fclose);
        return index;
    }
    while (fgets(line, sizeof line, f)) {
        std::vector<std::string> fields;
        forEachField(std::string_view(line, strcspn(line, "\n")), '\t', [&](std::string_view field) { fields.emplace_back(field); });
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
                forEachField(fields[10], ',', [&](std::string_view strike) {
                    if (!strike.empty()) entry.strikes.push_back(atoi(std::string(strike).c_str()));
                });
            }
            if (fields.size() > 11) entry.kind = atoi(fields[11].c_str());
            if (fields.size() > 12) entry.weight = atoi(fields[12].c_str());
            if (fields.size() > 13)
                sscanf(fields[13].c_str(), "%" SCNx32 ",%" SCNx32 ",%" SCNx32 ",%" SCNx32, &entry.ranges[0],
                       &entry.ranges[1], &entry.ranges[2], &entry.ranges[3]);
            if (fields.size() > 14)
                sscanf(fields[14].c_str(), "%" SCNx32 ",%" SCNx32 ",%" SCNx32 ",%" SCNx32, &entry.langs[0],
                       &entry.langs[1], &entry.langs[2], &entry.langs[3]);
        }
        index[fields[0]] = entry;
    }
    Memory::released(f, fclose);
    return index;
}

static void writeFontIndex(const std::map<std::string, FontIndexEntry> &index)
{
    std::string path = fontIndexPath(), temp = path + ".tmp";
    // On a new card the fonts are indexed before anything has made the book data's folder.
    mkdir(path.substr(0, path.rfind('/')).c_str(), 0775);
    FILE *f = fopen(temp.c_str(), "w");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    if (!f) return;
    bool ok = fputs(fontIndexHeader().c_str(), f) >= 0;
    for (const auto &[name, entry] : index) {
        std::string strikes;
        for (int strike : entry.strikes) strikes += (strikes.empty() ? "" : ",") + std::to_string(strike);
        ok = ok && fprintf(f, "%s\t%ld\t%lld\t%d\t%s\t%s\t%d\t%d\t%d\t%d\t%s\t%d\t%d\t%08" PRIx32 ",%08" PRIx32 ",%08" PRIx32 ",%08" PRIx32
                           "\t%08" PRIx32 ",%08" PRIx32 ",%08" PRIx32 ",%08" PRIx32 "\n",
                           name.c_str(), entry.size, entry.mtime, entry.usable, entry.family.c_str(), entry.style.c_str(),
                           entry.bold, entry.italic, entry.setsText, entry.fontClass, strikes.c_str(), entry.kind,
                           entry.weight, entry.ranges[0], entry.ranges[1], entry.ranges[2], entry.ranges[3],
                           entry.langs[0], entry.langs[1], entry.langs[2], entry.langs[3]) > 0;
    }
    ok = Memory::released(f, fclose) == 0 && ok;
    if (ok) {
        unlink(path.c_str());
        ok = rename(temp.c_str(), path.c_str()) == 0;
    }
    if (!ok) unlink(temp.c_str());
    ESP_LOGI(TAG, "Wrote the font index: %d files", (int)index.size());
}

void FontHandler::indexOutlineFonts(const std::vector<std::string> &fileNames,
                                    const std::map<std::string, std::pair<long, long long>> &listed) {
    struct Face { std::string path, family, style; bool bold, italic, setsText; std::vector<int> strikes; int fontClass, kind, weight; uint32_t ranges[4], langs[4]; };
    std::vector<Face> faces;
    int64_t r0 = esp_timer_get_time();
    std::map<std::string, FontIndexEntry> cached = readFontIndex(), index;
    int64_t r1 = esp_timer_get_time(), statUs = 0;
    int described = 0;   // font files opened, being new, changed, or not in a current index
    int done = 0;
    // A collection's faces, each as FILE#N: as many as the index has for the file unchanged,
    // else as many as it holds, read from it.
    auto fileTimes = [&](const std::string &name, long &size, long long &mtime) {
        auto found = listed.find(name);
        if (found != listed.end()) {
            size = found->second.first;
            mtime = found->second.second;
            return true;
        }
        struct stat st;
        if (stat(("/sdcard/fonts/" + name).c_str(), &st) != 0) return false;
        size = st.st_size;
        mtime = st.st_mtime;
        return true;
    };
    std::vector<std::string> faceNames;
    for (const auto &name : fileNames) {
        std::string ext = name.size() > 4 ? name.substr(name.size() - 4) : "";
        for (char &c : ext) c = tolower(c);
        if (ext != ".ttc" && ext != ".otc") {
            faceNames.push_back(name);
            continue;
        }
        long size;
        long long mtime;
        if (!fileTimes(name, size, mtime)) continue;
        int count = 0;
        auto first = cached.find(name + "#0");
        if (first != cached.end() && first->second.size == size && first->second.mtime == mtime)
            while (cached.count(name + "#" + std::to_string(count))) count++;
        else count = OutlineFont::faceCount("/sdcard/fonts/" + name);
        for (int k = 0; k < count; k++) faceNames.push_back(name + "#" + std::to_string(k));
    }
    for (const auto &fileName : faceNames) {
        // Fonts are the first tenth of the boot splash's progress.
        if (Device::getInstance().notificationHandler)
            Device::getInstance().notificationHandler->drawSplashProgress(10 * done++ / std::max<size_t>(1, faceNames.size()));
        Face face;
        face.path = "/sdcard/fonts/" + fileName;
        long size;
        long long mtime;
        int64_t s0 = esp_timer_get_time();
        if (!fileTimes(fileName.substr(0, fileName.find('#')), size, mtime)) continue;
        statUs += esp_timer_get_time() - s0;
        fontFiles[face.path] = {size, mtime};
        FontIndexEntry entry;
        auto known = cached.find(fileName);
        if (known != cached.end() && known->second.size == size && known->second.mtime == mtime) {
            entry = known->second;
        } else {
            described++;
            entry.size = size;
            entry.mtime = mtime;
            entry.usable = OutlineFont::describe(face.path, entry.family, entry.style, entry.bold, entry.italic,
                                                 entry.setsText, entry.strikes, entry.fontClass, &entry.kind, &entry.weight,
                                                 entry.ranges, entry.langs);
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
        face.kind = entry.kind;
        face.weight = entry.weight;
        memcpy(face.ranges, entry.ranges, sizeof face.ranges);
        memcpy(face.langs, entry.langs, sizeof face.langs);
        if (face.family.rfind("Unifont", 0) == 0) {
            cardFallbacks.push_back(face.path);   // opened when first needed (fallbackGlyph)
            continue;
        }
        if (!face.setsText) {
            ESP_LOGI(TAG, "Not listing %s, which cannot set Latin text", face.path.c_str());
            continue;
        }
        faces.push_back(face);
    }
    ESP_LOGI(TAG, "Font files: %d described, %d from the font index", described, (int)index.size() - described);
    snprintf(outlineTimings, sizeof outlineTimings, "index read %lld ms, sizes %lld ms, %d described",
             (long long)((r1 - r0) / 1000), (long long)(statUs / 1000), described);
    bool changed = index.size() != cached.size();
    for (const auto &[name, entry] : index) {
        auto known = cached.find(name);
        changed |= known == cached.end() || known->second.size != entry.size || known->second.mtime != entry.mtime;
    }
    if (changed) writeFontIndex(index);
    // Each family's faces, and the names listed, looked up rather than searched for: searching
    // every face for each took time growing with the square of the fonts (thousands, for some).
    std::unordered_map<std::string, std::vector<const Face *>> byFamily;
    for (const auto &face : faces) byFamily[face.family].push_back(&face);
    // A family of several weights serves each style from the face whose weight is nearest the
    // style's, as CSS matches weights: 400 for regular and italic, preferring 400 to 500, then
    // lighter, then heavier; 700 for bold, preferring heavier, then lighter. Before, each
    // style went to the face met first, so a family with Thin, Light, and Regular faces was
    // set in whichever the card listed first.
    auto faceRank = [](const Face *face) { return weightRank(face->weight, face->bold); };
    std::unordered_map<std::string, std::array<const Face *, 4>> chosen;
    for (const auto &[family, relatives] : byFamily) {
        std::array<const Face *, 4> best{};
        for (const Face *face : relatives) {
            const Face *&held = best[face->bold + 2 * face->italic];
            if (!held || faceRank(face) < faceRank(held)) held = face;
        }
        chosen[family] = best;
    }
    std::unordered_set<std::string> named;
    for (const auto &fam : families) named.insert(fam.name);
    for (const auto &face : faces) {
        int style = face.bold + 2 * face.italic;
        const auto &best = chosen[face.family];
        bool hasRegular = best[0] != nullptr;
        if (style != 0 && hasRegular) continue; // served through the family's regular face
        if (best[style] != &face) {
            ESP_LOGI(TAG, "Not using %s (weight %d) for %s's %s", face.path.c_str(), face.weight, face.family.c_str(),
                     style == 0 ? "regular" : face.style.c_str());
            continue;
        }
        fontFamily fam;
        fam.name = style == 0 ? face.family : face.family + " " + face.style;
        if (!named.insert(fam.name).second) {
            ESP_LOGW(TAG, "Not listing %s: %s is already listed", face.path.c_str(), fam.name.c_str());
            continue;
        }
        fam.stylePaths[0] = face.path;
        fam.stylePaths[style] = face.path; // a face without its regular one serves its own style too
        fam.fontName = face.family;
        if (style == 0) {
            for (int s = 1; s < 4; s++) if (best[s]) fam.stylePaths[s] = best[s]->path;
        }
        fam.strikes = face.strikes;
        fam.fontClass = face.fontClass;
        fam.kind = face.kind;
        memcpy(fam.ranges, face.ranges, sizeof fam.ranges);
        memcpy(fam.langs, face.langs, sizeof fam.langs);
        std::sort(fam.strikes.begin(), fam.strikes.end());
        families.push_back(fam);
        static const char *const classes[] = {"serif", "sans serif", "monospace"};
        ESP_LOGD(TAG, "Indexed font: %s (%s), %s", fam.name.c_str(), face.path.c_str(), classes[fam.fontClass]);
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

size_t FontHandler::sizesOpen() const
{
    size_t n = scaledFaces.size() + mono.scaled.size();
    for (const auto &family : familyFaces) n += family.second.scaled.size();
    return n;
}
