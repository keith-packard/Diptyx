#pragma once
#include <stdlib.h>
#include <string>
#include <vector>
#include <memory>
#include <map>
#include "outlineFont.h"

extern "C" {

// Display resolution
#define GLYPH_WIDTH 16
#define GLYPH_HEIGHT 16
}


class FontHandler {
public:

    // The book font in use is a family's faces at one size.
    struct font {
        std::string family = "";
        int lineHeight = 0;
        int pixels = 0;             // the size in pixels per em
        int decipoints = 0;         // the size in tenths of a point, at PANEL_DPI
        std::string stylePaths[4];  // the family's faces, indexed by bold + 2 * italic
    };

    // The panels are 5.83 inches across their 648 by 480 pixel diagonal.
    static constexpr double PANEL_DPI = 138.3;
    // This names a size in tenths of a point as the menu shows it, such as "9 pt" or "6.5 pt".
    static std::string sizeName(int decipoints);
    // This returns a family name without a leading foundry name.
    static std::string displayName(const std::string &family);

    // A family is a set of TrueType, OpenType, Type 1, or bitmap-only OpenType fonts in
    // /sdcard/fonts, the built-in Vera Sans, or the built-in Unifont.
    struct fontFamily {
        std::string name;
        std::string label;          // as the menu shows it
        std::string stylePaths[4];  // its faces, indexed by bold + 2 * italic; none for Unifont
        std::vector<int> strikes;   // a bitmap family's sizes in pixels, ascending; empty if scalable
        // This returns the sizes the family offers, as pixels per em and tenths of a point.
        std::vector<std::pair<int, int>> sizes() const;
        // This returns the offered size nearest pixels, in pixels.
        int nearestPixels(int pixels) const;
    };

    // Unifont supplies characters the current font lacks, and serves the user interface. It
    // has full coverage from /sdcard/fonts when present, else the subsets built into the
    // firmware.
    const OutlineFont::Glyph &fallbackGlyph(int index);
    int fallbackWidth(int index);
    // This returns the current outline family's face for a style: the exact face when the
    // family has it, else the nearest one. realBold and realItalic say what the face provides;
    // the rest is synthesized by overstriking and slanting.
    OutlineFont &outlineFace(bool bold, bool italic, bool &realBold, bool &realItalic);
    // This returns that face at a size factor (headings are 2). It is an outline face at the
    // real pixel size, or a bitmap font's strike near it; otherwise it is the base face, to be
    // drawn scaled by drawScale.
    OutlineFont &bookFace(bool bold, bool italic, int size, bool &realBold, bool &realItalic, int &drawScale);
    // The interface's fonts: Vera Sans and Vera Sans Bold for text, ui-icons.ttf for its
    // icons. Each can be overridden by a font file of the same name in /sdcard/fonts.
    static const int UI_PIXELS = 14; // the interface's text size, scaled by its size factor
    // This returns the interface's glyph for a character at a pixel size, or nullptr when
    // neither its text nor its icon font has one. realBold says whether bold came from a bold
    // face rather than overstriking.
    const OutlineFont::Glyph *uiGlyph(int index, bool bold, int pixels, bool &realBold);
    // Set interface text in a family rather than Vera Sans, a bitmap family at its strike
    // nearest each size. An empty or unknown name restores Vera Sans (or the files
    // overriding it).
    void setUiFamily(const std::string &family);
    // This returns the interface text font's line metrics at a pixel size. The descender is
    // negative.
    void uiLineMetrics(int pixels, int &ascender, int &descender, int &lineHeight);

    // A TextStyle says how a character of book text is set: in a family (the book's, the
    // monospace one, or another), in a style, at a size in pixels per em.
    struct TextStyle {
        int pixels = 0;
        bool bold = false, italic = false, mono = false;
        bool operator==(const TextStyle &) const = default;
    };
    // This returns the face setting text in a style: an outline face at its real size, or a
    // bitmap font's strike near it; otherwise the face at the book's size, to be drawn scaled
    // by drawScale. Monospace text uses the card's monospace.ttf (or .otf) and its
    // monospace-bold, -italic, and -bolditalic faces, else the built-in Vera Sans Mono.
    OutlineFont &textFace(const TextStyle &style, bool &realBold, bool &realItalic, int &drawScale);
    // Forget the face textFace last chose, when the faces it chooses among change.
    void forgetTextFace() { lastFace.face = nullptr; }
    // This says whether text in a style has its own glyph for a character, rather than
    // Unifont's.
    bool hasTextGlyph(int index, const TextStyle &style);
    // This returns the advance of a character in a style, in pixels, including the pixel a
    // synthesized bold adds.
    int textWidth(int index, const TextStyle &style);
    // This returns the line metrics of text in a style, in pixels. The descender is negative.
    void textMetrics(const TextStyle &style, int &ascender, int &descender, int &lineHeight);
    // Unifont's scale for a character it supplies in text of a size
    int fallbackScale(int pixels) const;
    // This returns the advance of a character in a style at a size factor, in pixels,
    // including the pixel a synthesized bold adds.
    int getFontCharWidth(int index, bool bold = false, bool italic = false, int size = 1);
    int getLineHeight();
    bool checkCharExist(int index, bool bold = false, bool italic = false);
    void indexFonts();
    // Set books in a family at its offered size nearest a pixel size. An unknown family, or
    // Unifont, selects the built-in Unifont.
    void loadFont(int family, int pixels);
    // This returns the index of the named family, or of Vera Sans when there is none.
    int familyIndex(const std::string &name);
    // The family built in, Vera Sans, which the settings start with.
    static constexpr const char *BUILTIN_FAMILY = "Bitstream Vera Sans";

    font currentFont;

    std::vector<fontFamily> families;
    bool uniFontEnabled = false; // the book font is the built-in Unifont, as in safe boot
    OutlineFont outline; // the current font's regular face, which also sets the line metrics

private:
    // The face textFace chose for the last style, as text comes in long runs of one style.
    struct LastFace {
        OutlineFont *face = nullptr;
        TextStyle style;
        bool realBold = false, realItalic = false;
        int drawScale = 1;
    } lastFace;
    OutlineFont &chooseTextFace(const TextStyle &style, bool &realBold, bool &realItalic, int &drawScale);
    void openEmbeddedFallbacks();
    void indexOutlineFonts(const std::vector<std::string> &fileNames);
    void addBuiltinFamily();
    struct UiFont {
        const char *fileName;
        const uint8_t *start;
        const uint8_t *end;
        std::string overridePath;                           // the same file name in /sdcard/fonts
        std::string familyPath;                             // a face of the chosen family, if any
        std::unique_ptr<OutlineFont> base;                  // that file or override, read once
        std::map<int, std::unique_ptr<OutlineFont>> sizes;  // opened at each pixel size used
    };
    static UiFont uiFonts[3];  // text, bold text, icons
    bool uiBoldSynthetic = false; // the chosen family has no bold face: bold is overstruck
    OutlineFont *uiFont(UiFont &font, int pixels);
    std::unique_ptr<OutlineFont> outlineStyles[4]; // bold, italic, and bold italic faces, opened when first used
    std::map<std::pair<int, int>, std::unique_ptr<OutlineFont>> scaledFaces; // by style and pixel size
    // the monospace faces, by style: the card's or the built-in ones, opened at the book's
    // size when first used, and at other sizes as text asks for them
    std::string monoPaths[4];
    std::unique_ptr<OutlineFont> monoStyles[4];
    std::map<std::pair<int, int>, std::unique_ptr<OutlineFont>> monoScaled;
    OutlineFont *monoFace(bool bold, bool italic, bool &realBold, bool &realItalic);
    void findMonoFonts(const std::vector<std::string> &fileNames);
    // This returns base at another pixel size, from sized, keyed by style and size. It
    // returns nullptr when base has no such size.
    OutlineFont *sizedFace(OutlineFont &base, std::map<std::pair<int, int>, std::unique_ptr<OutlineFont>> &sized, int style, int pixels);
    std::vector<std::unique_ptr<OutlineFont>> fallbacks; // tried in order
    size_t embeddedFallbacks = 0; // the built-in subsets, last in the chain
};


