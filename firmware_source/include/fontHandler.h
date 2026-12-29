#pragma once
#include <stdlib.h>
#include "board.h"
#include <string>
#include <deque>
#include <vector>
#include <memory>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <functional>
#include "outlineFont.h"

extern "C" {

// Display resolution
#define GLYPH_WIDTH 16
#define GLYPH_HEIGHT 16
}


class FontHandler {
public:
    // Where indexing the fonts at startup spent its time, for the console's "status".
    char indexTimings[320] = "";   // room for every field at its widest
    char outlineTimings[100] = "";

    // The book font in use is a family's faces at one size.
    struct font {
        std::string family = "";
        int lineHeight = 0;
        int pixels = 0;             // the size in pixels per em
        int decipoints = 0;         // the size in tenths of a point, at PANEL_DPI
        std::string stylePaths[4];  // the family's faces, indexed by bold + 2 * italic
    };

    // The panel's pixels to the inch (board.h).
    static constexpr double PANEL_DPI = BOARD_DPI;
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
        int fontClass = OutlineFont::SERIF; // serif, sans serif, or monospace (OutlineFont::Class)
        int kind = OutlineFont::TEXT;       // text, script, decorative, or symbol (OutlineFont::Kind)
        // Whether it has its own regular, italic, bold, and bold italic faces, as a family one
        // reads books in has; the font picker lists others further away.
        bool complete() const
        {
            for (int style = 1; style < 4; style++)
                if (stylePaths[style].empty() || stylePaths[style] == stylePaths[0]) return false;
            return !stylePaths[0].empty();
        }
        std::string fontName;       // the fonts' own family name, which CSS names it by
        // This returns the sizes the family offers, as pixels per em and tenths of a point.
        std::vector<std::pair<int, int>> sizes() const;
        // This returns the offered size nearest pixels, in pixels.
        int nearestPixels(int pixels) const;
        // A book's family: whether its regular face has been had (1), could not be (-1), or
        // has not yet been asked for (0), its class unknown until then.
        int bookFontState = 0;
        // Its regular face's OS/2 Unicode ranges (OutlineFont::describe), all zero if unknown.
        uint32_t ranges[4] = {};
        // Its regular face's languages (Orthography), a bit each: those whose letters it has.
        uint32_t langs[4] = {};
        // A book's family: how well each style's face suits it (weightRank, lower better),
        // or -1 for none, or for a face of another style standing in for the regular one.
        int styleRanks[4] = {-1, -1, -1, -1};
    };
    // The font pickers' groups of families, in the order they are listed. Serif and Sans serif
    // hold the families one reads books in: text faces with all four of their faces.
    enum FontGroup { SERIF_TEXT, SANS_TEXT, MONOSPACE_GROUP, SCRIPT, DISPLAY, SERIF_INCOMPLETE, SANS_INCOMPLETE, BITMAP, GROUPS };
    static const char *const GROUP_NAMES[GROUPS];
    static int familyGroup(const fontFamily &family);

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
    const OutlineFont::Glyph *uiGlyph(int index, bool bold, int pixels, bool &realBold, bool gray = false);
    // Set interface text in a family rather than Vera Sans, a bitmap family at its strike
    // nearest each size. An empty or unknown name restores Vera Sans (or the files
    // overriding it).
    void setUiFamily(const std::string &family);
    // The interface's family (the menu font), the default of its text's style.
    int uiFamily = -1;
    // This returns the interface text font's line metrics at a pixel size. The descender is
    // negative.
    void uiLineMetrics(int pixels, int &ascender, int &descender, int &lineHeight);

    // A TextStyle says how a character of book text is set: in a family (the book's, the
    // monospace one, or another), in a style, at a size in pixels per em.
    // ICON_FAMILY is the interface's icons (ui-icons.ttf), which any text may fall back to.
    static const int BOOK_FAMILY = -1, MONO_FAMILY = -2, ICON_FAMILY = -3;
    // Each character carries one (TextCharacter), so its sizes are short.
    struct TextStyle {
        int16_t pixels = 0;
        int16_t family = BOOK_FAMILY; // an index into families, BOOK_FAMILY, or MONO_FAMILY
        bool bold = false, italic = false;
        bool operator==(const TextStyle &) const = default;
    };
    // This returns the face setting text in a style: an outline face at its real size, or a
    // bitmap font's strike near it; otherwise the face at the book's size, to be drawn scaled
    // by drawScale. Monospace text uses the card's monospace.ttf (or .otf) and its
    // monospace-bold, -italic, and -bolditalic faces, else the built-in Vera Sans Mono.
    OutlineFont &textFace(const TextStyle &style, bool &realBold, bool &realItalic, int &drawScale);
    // Forget the face textFace last chose, when the faces it chooses among change.
    void forgetTextFace() { lastFace.face = nullptr; }
    // The main loop between its passes, when nothing holds a face textFace gave out: the
    // families' faces given out before may be closed from now on.
    void betweenPasses() { facePass++; }
    // The interface fonts' faces closed, to be opened again when next drawn with: between
    // passes, when no menu shows, on a board without PSRAM, where each size's face held
    // kilobytes of the heap that a chapter's layout needs.
    void releaseUiFonts();
    // Likewise the text faces' added sizes (headings, the menus' fitting) that the shown
    // page's display list does not draw with; their faces stay.
    void releaseUnusedSizes(bool pastOnly = false);
    // The sized faces open, in every family.
    size_t sizesOpen() const;
    // This says whether text in a style has its own glyph for a character, rather than
    // Unifont's.
    bool hasTextGlyph(int index, const TextStyle &style);
    // A family to set text[from, to) in when its style's own face lacks some of its
    // characters, as a word of Arabic or Devanagari in a Latin book font: a card family whose
    // OS/2 Unicode ranges include the block of the first character in a script shaping
    // serves, and whose regular face has every character, preferring a text face of
    // fontClass. -1 if none.
    int scriptFamily(const std::vector<int> &text, int from, int to, int fontClass);
    // When none has them all (Urdu's heh goal and yeh barree, which DejaVu Sans lacks): the
    // first family of the range, in scriptFamily's order, to shape what it has. -1 if no
    // family has the range.
    int partialFamily(const std::vector<int> &text, int from, int to, int fontClass);
    // A family for a character set a character at a time (Latin, Greek, Cyrillic, symbols,
    // CJK, Hangul) that its style's face lacks: the first of the families whose Unicode
    // ranges (OS/2) name its block, in a fixed order (text faces of the class first), that
    // has it. -1 if none.
    int characterFamily(int c, int fontClass);
    // This sets style's family to the card's scalable family that has a character its face
    // lacks, and returns whether there is one (the search before the fallback fonts).
    bool searchedStyle(int index, TextStyle &style);
    // A family for text in a language (Orthography) that the style's face cannot set: one
    // with all the language's letters and the run's, chosen once for the language and class
    // in a fixed order (the language's own style, as Nastaliq is Urdu's, then text faces of
    // the class), so a book's text in it is set in one face. -1 if none has them.
    int langFamily(int language, const std::vector<int> &text, int from, int to, int fontClass);
    // Whether text in a script (HarfBuzz's hb_script_t) is shaped: not Latin, Greek,
    // Cyrillic, or CJK, which are set a character at a time as before.
    static bool shapedScript(uint32_t script);
    // This returns the advance of a character in a style, in pixels, including the pixel a
    // synthesized bold adds.
    int textWidth(int index, const TextStyle &style);
    // This returns the line metrics of text in a style, in pixels. The descender is negative.
    void textMetrics(const TextStyle &style, int &ascender, int &descender, int &lineHeight);
    // The x-height of the face style's text is set in (vertical-align: middle).
    int xHeight(const TextStyle &style);
    // The family the open chapter's body text is set in, which the status line (the page
    // number and battery) is set in too, as a printed book's folios are set in its text face.
    int statusFamily = BOOK_FAMILY;
    // Usage says how much of a book is set in the reader's font ("Use my font for"). USE_ALL
    // sets all of it but monospaced text. USE_BODY sets its body text, with text of other kinds
    // in faces of those kinds. USE_NONE sets none of it, following the book's CSS.
    enum Usage { USE_ALL, USE_BODY, USE_NONE };
    static const int NO_CLASS = -1; // text whose CSS names no generic family
    // This returns the family for text whose CSS asks for fontClass (an OutlineFont::Class,
    // or NO_CLASS) and names a family the card or the book has (named, or -1), in a book whose
    // body text is of bodyClass. The result is BOOK_FAMILY, MONO_FAMILY, or a family index.
    int runFamily(int fontClass, int named, int bodyClass, int usage);
    // This returns the family set for a generic family. Monospace is always the monospace
    // faces (the card's, or Vera Sans Mono). Otherwise it is the book font if that is of the
    // class, else Vera Sans for sans serif, or for serif Vera Serif if the card has it, else
    // the first serif family.
    int genericFamily(int fontClass);
    // This returns the family a CSS font-family name names, ignoring case, or -1. The book's
    // own font of that name comes before the card's.
    int findFamily(const std::string &name);
    // findFamily's answers, by the name in lowercase: it is asked for every element whose
    // style names a family, at every layout, and searching the families by name is slow
    // with a card of fonts. Forgotten whenever the families change. Each of these is added to
    // as text is laid out and kept after it (Memory::Kept).
    struct KeptStringHash {
        size_t operator()(const Memory::KeptString &s) const { return std::hash<std::string_view>{}(s); }
    };
    std::unordered_map<Memory::KeptString, int, KeptStringHash, std::equal_to<Memory::KeptString>,
                       Memory::Kept<std::pair<const Memory::KeptString, int>>> familyByName;
    template <typename V>
    using KeptIntMap = std::unordered_map<int, V, std::hash<int>, std::equal_to<int>, Memory::Kept<std::pair<const int, V>>>;
    using FamilyOrder = std::vector<int, Memory::Kept<int>>;
    // scriptFamily's candidates in order, and partialFamily's choices, by Unicode range bit
    // and font class.
    KeptIntMap<FamilyOrder> scriptFamilies;
    KeptIntMap<int> partialFamilies;
    KeptIntMap<FamilyOrder> langFamilies;
    // characterFamily's choices, by character and class. They depend only on the card's
    // families, so they are kept from book to book, and on the card (fonts.chars) from start
    // to start while its fonts are the same: a search asks every family whose Unicode ranges
    // name the character's block whether it has it, opening each from the card, and the
    // mathematical symbols of MacKay's Information Theory asked about 37 families each, 2,200
    // faces opened, 32 of the 59 seconds the book took to open on the device.
    // Without PSRAM, and without the card's families (board.h), each of these is a small part.
    FixedCache<int, BOARD_PSRAM ? 12 : 5> characterFamilies;
    // fonts.chars' first line for these families, and whether the file holds another's.
    std::string characterFamiliesHeader;
    bool characterFamiliesStale = true;
    void readCharacterFamilies();
    void keepCharacterFamily(int c, int fontClass, int family);
    // TextSetter::chooseFace's choices, by character, style family, and context. A book's own
    // families are numbered anew for each book, so they are forgotten when the book changes.
    FixedCache<int, BOARD_PSRAM ? 12 : 6> faceChoices;
    // Code points no family with their range has, found as a search fails, so text holding
    // one is not searched for again: each search opens the range's faces on the card.
    FixedCache<bool, BOARD_PSRAM ? 8 : 4> uncoverable;
    // familyHas's answers for the card's and the built-in families, by family and code point,
    // so asking again opens no face: a search for a character's family asks dozens, more than
    // the faces kept open (familyFaces), for each character. They depend only on the card's
    // families, so they are kept from book to book; a book's own families are not kept.
    FixedCache<bool, BOARD_PSRAM ? 10 : 5> familyCoverage;
    // Allocate the tables kept as long as the firmware runs, at startup, so they lie at the
    // bottom of the heap rather than wherever it had room when a book first needed them.
    void reserveCaches();
    // A book's own fonts (@font-face), read from the book font cache while it is read, are
    // families numbered from EMBEDDED_FAMILY, which the font menu does not list.
    static constexpr int EMBEDDED_FAMILY = 10000;
    // Each family (about 200 bytes) an allocation of its own, where an array of What If?'s 16
    // would be 3.5 KB in one piece, and its address kept as more are added; and at most
    // EMBEDDED_MOST of them, past which a book's families are set in the reader's fonts by
    // kind. Over 960 books the most is 16. Not a deque, which allocates even empty: made
    // anew for each book, it was made in the mode, and outlived it.
    std::vector<std::unique_ptr<fontFamily>> embeddedFamilies;
    static constexpr size_t EMBEDDED_MOST = 32;
    // Record the book being read. Another book's faces are released; those this one loads
    // are kept.
    void useBook(const std::string &book);
    // The book closed: every face it opened is released, as another book's opening would
    // release them, and the book font's other styles, the monospace faces, and the fallback
    // too, leaving the book font's regular face and the interface's. Each opens again as
    // text next asks for it.
    void closeBook();
    // Every face opened for the book's text closed, its fallbacks and sizes too, while its
    // view is closed (Reader::closeView), the book's own families still known: each opens
    // again as text next asks for it. Clears the display list, which names them.
    void closeBookFaces();
    // Every face closed, the interface's and the book font's too, with what was kept of
    // them (sizes, glyphs, shaped words, the font picker's previews and name pictures), as a
    // mode ends (Memory::enterMode); Device::loadFont opens the book font again, and the rest
    // open as text next asks for them. The fonts' index stays.
    void closeForMode();
    // Add a face of the book's, named family in its CSS, from the font at path in the book.
    // A different book replaces the last one's fonts. The font is written out to the card
    // (BookFontCache) only when it is first needed: when a style first names its family,
    // which needs its class, or when text is first set in the face. Writing every font a
    // book's style sheets declare took a first opening seconds a font, many never used.
    // Each of the family's four styles takes the face whose weight suits it best, as CSS
    // matches weights (weightRank), whatever order the book declares them in.
    void addEmbeddedFace(const std::string &book, const std::string &family, int weightLow, int weightHigh,
                         bool italic, const std::string &path);
    // Where a book's fonts are written out to the card and found there, by their paths in
    // the book, giving their class (EpubParser::cache_font): each parser of a book offers
    // itself as it loads and withdraws as it goes, and the latest serves, so a parser of a
    // moment (a sample page's) gives the reader's back.
    using BookFonts = std::function<std::string(const std::string &path, int &fontClass)>;
    void offerBookFonts(const void *owner, BookFonts fonts);
    void withdrawBookFonts(const void *owner);
    std::string bookFont(const std::string &path, int &fontClass);
    // Whether the family numbered index can be used: a book's family is not once its regular
    // face cannot be had, which its first asking finds out, setting its class.
    bool familyUsable(int index);
    // This returns the family numbered index, the card's or the book's, or nullptr.
    const fontFamily *familyAt(int index) const;
    // This returns Unifont's scale for a character it supplies in text of a size.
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
    static constexpr const char *BUILTIN_SERIF = "Bitstream Vera Serif";
    // The menus' titles' face, built in: Didymus Bold, from its own repository (the stroke
    // font the logo's name is drawn in, Twin Sans, as TrueType). A family of its own here, as
    // the card's Didymus, if installed, is another.
    static constexpr const char *TITLE_FAMILY = "Didymus Bold";
    // Its built-in face, and the face's bytes: the titles' pictures on the card are made for
    // the face as built (menuTitle.cpp), so a new build of it makes them anew.
    static constexpr const char *TITLE_FILE = "Didymus-Bold.ttf";
    static size_t titleFaceBytes();

    font currentFont;

    std::vector<fontFamily> families;
    bool uniFontEnabled = false; // the book font is the built-in Unifont, as in safe boot
    OutlineFont outline; // the current font's regular face, which also sets the line metrics
    // Open a font by its path: a built-in face ("builtin:Vera.ttf") in place, a book's own
    // ("book:PATH") from the card's cache, or a file, read as glyphs need it.
    bool openFontPath(OutlineFont &font, const std::string &path);

private:
    std::vector<std::pair<const void *, BookFonts>> bookFontSources;
    // The face textFace chose for the last style, as text comes in long runs of one style.
    struct LastFace {
        OutlineFont *face = nullptr;
        TextStyle style;
        bool realBold = false, realItalic = false;
        int drawScale = 1;
    } lastFace;
    OutlineFont &chooseTextFace(const TextStyle &style, bool &realBold, bool &realItalic, int &drawScale);
    void openEmbeddedFallbacks();
    // Each file's size and time come from listing the folder (stats, by name, when unknown).
    void applyClassFiles(const char *dir, const std::vector<std::string> &fileNames);
    void indexOutlineFonts(const std::vector<std::string> &fileNames,
                           const std::map<std::string, std::pair<long, long long>> &listed = {});
    void addBuiltinFamily();
    void addBuiltinSerif();  // Vera Serif, unless the card has it
    void addBuiltinTitle();  // Didymus Bold, unless the card has a family of that name
    // The faces opened, and what holds them, are kept from one layout pass to the next,
    // though a pass opens them as its text asks (Memory::Kept; OutlineFont is allocated so
    // itself).
    template <typename K, typename V>
    using KeptMap = std::map<K, V, std::less<K>, Memory::Kept<std::pair<const K, V>>>;
    // A face at a size added to the face it came from, and the pass (facePass) it was last
    // given out in: one given out this pass may be held by its caller until the pass ends.
    struct SizedFace {
        std::unique_ptr<OutlineFont> face;
        uint32_t pass = 0;
    };
    using SizedFaces = KeptMap<std::pair<int, int>, SizedFace>;
    struct UiFont {
        const char *fileName;
        const uint8_t *start;
        const uint8_t *end;
        std::string overridePath;                           // the same file name in /sdcard/fonts
        std::string familyPath;                             // a face of the chosen family, if any
        std::unique_ptr<OutlineFont> base;                  // that file or override, read once
        KeptMap<int, std::unique_ptr<OutlineFont>> sizes;   // opened at each pixel size used
    };
    static UiFont uiFonts[3];  // text, bold text, icons
    bool uiBoldSynthetic = false; // the chosen family has no bold face: bold is overstruck
    OutlineFont *uiFont(UiFont &font, int pixels);
public:
    // A family's regular face at the size that sets its capital H capHeight pixels tall, for
    // the font picker to show a family's name in its own face, as large as the menu's text
    // looks; the last dozen are kept, as a page of names is drawn again. Null for a family
    // that cannot be opened, or a bitmap family.
    OutlineFont *previewFace(int family, int capHeight);
    // The menu font's capital H at a pixel size, in pixels.
    int uiCapHeight(int pixels);
    // A family's name drawn in its own regular face with its capital H capHeight pixels tall,
    // as the font picker shows it: levels 0 to 3, two bits each, rows from the top, each
    // (width + 3) / 4 bytes; its first row is top pixels above the baseline, its first column
    // left pixels from the pen. Kept in fonts.names beside the font index, keyed by the
    // family, the text, the height, and the face file's size and time, so the picker opens
    // a face only for a name it has not drawn before (each took about 130 ms from the card).
    struct NamePicture {
        std::string family, text;
        int capHeight = 0, left = 0, top = 0, width = 0, rows = 0;
        long size = 0;
        long long mtime = 0;
        std::vector<uint8_t> levels;
        int level(int row, int col) const { return (levels[row * ((width + 3) / 4) + col / 4] >> (6 - 2 * (col & 3))) & 3; }
    };
    // Null for a family that cannot be drawn so: a bitmap family, one that cannot be opened,
    // or one lacking a character of text.
    const NamePicture *namePicture(int family, const std::string &text, int capHeight);
    // This writes fonts.names when pictures were added, keeping those of families still here.
    void saveNamePictures();
private:
    std::map<std::string, std::pair<long, long long>> fontFiles; // each card font's size and time, by path
    std::vector<NamePicture> namePictures;
    bool namePicturesRead = false, namePicturesChanged = false;
    void readNamePictures();
    struct Preview { int family, capHeight; uint32_t used; std::unique_ptr<OutlineFont> font; };
    std::vector<Preview> previews;
    uint32_t previewUse = 0;
    std::unique_ptr<OutlineFont> outlineStyles[4]; // bold, italic, and bold italic faces, opened when first used
    SizedFaces scaledFaces; // by style and pixel size
    // Faces holds a family's faces other than the book font's, by style. They are opened at
    // the book's size when first used, and at other sizes as text asks for them.
    struct Faces {
        // The mode's: the monospace faces' are startup's, lasting; a family's, its mode's.
        Memory::ModeString paths[4];
        std::unique_ptr<OutlineFont> styles[4];
        SizedFaces scaled;
        uint32_t used = 0;        // faceUse when last asked for, the least recent closed first
        uint32_t handedOut = 0;   // the pass (facePass) in which textFace last gave one out
        int asking = 0;           // being opened or asked now
    };
    Faces mono;                           // the card's monospace faces or the built-in ones
    // The other families text is set in and the families asked whether they have a character,
    // by index: the faces kept open, by a book and the menus, until another book is opened
    // (useBook), so a page drawn again for each press uses the faces it opened before instead
    // of opening them again from the card. At most FAMILIES_KEPT, the least recently used closed first, and all they can
    // give up closed when memory runs short (releaseFaces); never those textFace gave out in
    // this pass of the main loop, whose callers may still hold them, nor those being asked.
    KeptMap<int, Faces> familyFaces;
    static const size_t FAMILIES_KEPT = 8;
    uint32_t faceUse = 0, facePass = 1;
    // A family's entry, its use stamped and its paths filled, other families closed to keep
    // within FAMILIES_KEPT.
    Faces &familyEntry(int family);
    bool closable(const Faces &faces) const { return faces.handedOut != facePass && !faces.asking; }
    // Close the families that can be closed, beyond keep of them; whether any was.
    bool closeFamilies(size_t keep);
    static bool releaseFaces();
    bool familyHas(int family, int codepoint);
    int bookFamily = -1;                  // the book font's index in families
    std::string currentBook;              // the book familyFaces and the embedded fonts were loaded for
    OutlineFont *setFace(Faces &faces, bool bold, bool italic, bool &realBold, bool &realItalic);
    void findMonoFonts(const std::vector<std::string> &fileNames);
    // This returns base at another pixel size, from sized, keyed by style and size. It
    // returns nullptr when base has no such size.
    OutlineFont *sizedFace(OutlineFont &base, SizedFaces &sized, int style, int pixels);
    std::vector<std::unique_ptr<OutlineFont>, Memory::Kept<std::unique_ptr<OutlineFont>>> fallbacks; // tried in order
    size_t embeddedFallbacks = 0; // the built-in subsets, last in the chain
    // The card's Unifont files, opened only when a character is in no font opened yet: they
    // took 0.3 s of every start, for characters few books have.
    std::vector<std::string> cardFallbacks;
    bool cardFallbacksOpen = false;       // cardFallbacks are in fallbacks, before the built-in ones
    void closeCardFallbacks();
};


