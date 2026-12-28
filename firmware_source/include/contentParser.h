#pragma once
#include <stdlib.h>
#include <functional>
#include <memory>
#include <vector>
#include "board.h"
#include "bookArray.h"
#include "renderer.h"
#include "styleHandler.h"
#include "imageHandler.h"

extern "C" {

// Display resolution
#define GLYPH_WIDTH 16
#define GLYPH_HEIGHT 16
}

class ContentParser {
public:
    // A character of a line and how it is set.
    using Character = TextCharacter;

    ContentParser(Renderer* renderer);
    ~ContentParser();
    // Copied for a layout's saved state (HtmlParser::save), and moved back, allocating
    // nothing, as it is restored.
    ContentParser(const ContentParser &) = default;
    ContentParser &operator=(const ContentParser &) = default;
    ContentParser(ContentParser &&) = default;
    ContentParser &operator=(ContentParser &&) = default;
    // Become saved, moved from it, but keeping this parser's text buffers (lent to it,
    // contentParser.cpp), the saved text copied into them.
    void restoreFrom(ContentParser &saved);
    // The pictures' shapes kept for the book let go, as its mode ends (Memory::enterMode).
    static void forgetPictureShapes();
    // Lay out textBlock's characters from from up to to (its end when -1). base is the place of
    // textBlock's first character in its paragraph's text (collectText), or -1 for text the
    // layout adds. Text a page's end leaves is not copied: the overflow names where in
    // textBlock it begins (setOverflow), so textBlock must stay as it is until that is laid out.
    void parseTextBlock(const std::vector<int> &textBlock, bool newLine, const Style &style, bool draw, int base = -1,
                        int from = 0, int to = -1);
    void parseImage(Image& image, Style& style,bool draw);
    // Set a floated element's text (a drop cap, say) in a box at the side of the lines, which
    // the following lines run beside. Returns FLOAT_PLACED, FLOAT_NO_ROOM when the page has no
    // room left for it, or FLOAT_UNSUITED when it is too wide to float (it is then set in the
    // lines, as an inline element).
    enum FloatResult { FLOAT_PLACED, FLOAT_NO_ROOM, FLOAT_UNSUITED };
    // An initial letter (style.initialLetter) is sized and placed by the lines of around, the
    // paragraph it begins.
    FloatResult parseFloatText(const std::vector<int> &text, const Style &style, bool draw, const Style *around = nullptr);
    // Move what follows below the floats on the sides given (Clear).
    void clearFloats(int sides);
    // Place the image that went to this page; should the page's floats leave it too little
    // room, it stays in imageOverflowBuffer for the next.
    void parseOverflowedImage(Style style,bool draw);
    void imageSize(Image &image, Style &style);
    int imageLeft(const Style &style, int width);
    // End the line, aligned. A justified line is spread to the margins only when wrapped,
    // since a block's last line or one ended by a line break is not.
    void finishLine(bool draw, int align=LEFT_ALIGN, bool wrapped=false);
    // End a block's last line, if it has anything on it.
    void finishBlock(bool draw, int align=LEFT_ALIGN);
    void finishPage(bool draw=false);
    void finishParagraph();
    // Whether the reader's paragraph spacing replaces paragraphs' CSS margins, rather than "As book".
    static bool readerSpacesParagraphs();
    // Leave pixels of space before what follows, unless it begins a page. Adjacent spaces
    // collapse into the largest, as CSS margins do.
    void addSpace(int pixels);
    // Return whether anything is set on this page yet.
    bool pageHasContent() const { return currentLine > 0 || track.count > 0 || !floats.empty(); }
    // Whether floats set beside the lines are still in place.
    bool hasFloats() const { return !floats.empty(); }
    // Return the width of the lines of a block in a style.
    int lineRoom(const Style &style) const;
    // Continue the line at x pixels from its start, as a tab stop does for a table's column.
    // On a fresh line (after a cell's column was passed), the line is begun there.
    void tabTo(int x, const Style &style, bool fresh = false);
    // Set a list item's marker, hanging before its first line in the list's indent.
    // Begin a list item's line with its marker, hanging before it; the line before, if any,
    // is finished, drawn if draw.
    void parseMarker(const std::vector<int> &marker, const Style &style, bool draw);
    // Set a horizontal rule as a line of its own. Returns false, drawing nothing, when this
    // page already has lines and no room for it.
    bool parseRule(const Style &style, bool draw);
    // The text a page's end left for the next, by where it is rather than copied: the rest of
    // overflowText from overflowFrom on, overflowText's first character at overflowBase in its
    // paragraph's text (or -1). The array is the caller's, laid out from there before it
    // changes.
    const std::vector<int> *overflowText = nullptr;
    int overflowFrom = 0;
    int overflowBase = -1;
    bool overflowing() const { return overflowText != nullptr; }
    int overflowRemaining() const { return overflowText ? (int)overflowText->size() - overflowFrom : 0; }
    // The rest of text from from on goes to the next page, when there is any.
    void setOverflow(const std::vector<int> &text, int from, int base);
    void clearOverflow() { overflowText = nullptr; overflowFrom = 0; }
    Image *imageOverflowBuffer = nullptr;
    // A block image is no taller than this, in pixels, when it is above 0 (a figure's picture
    // shrunk so its caption fits on the page with it); images counts the block images set,
    // and imageHeight the last one's height before any shrinking.
    int imageHeightLimit = 0;
    int images = 0, imageHeight = 0;
    // A line's characters, kept to be drawn as it ends (a line reordered, or held for its
    // paragraph). Without PSRAM, its first HEAD in memory and the rest on the card
    // (BookArrays::line), each as its bytes, its picture or shaped glyphs kept by their place
    // in a list beside, so a line of any length, combining marks and all, is kept in the
    // memory of a few; a character is read back by value. A copy (the layout's state saved
    // before measuring, HtmlParser::save) is parked: all of it on the card, its block a few
    // bytes rather than HEAD characters, and brought back into memory when it is changed (once
    // the state is put back).
#if BOARD_PSRAM
    using LineChars = std::vector<Character>;
#else
    class LineChars {
    public:
        static constexpr uint32_t HEAD = 64;
        LineChars() = default;
        LineChars(const LineChars &other) { *this = other; }
        LineChars(LineChars &&other) noexcept = default;
        LineChars &operator=(const LineChars &other);
        LineChars &operator=(LineChars &&other) noexcept = default;
        size_t size() const { return isParked ? parked.size() : chars.size(); }
        bool empty() const { return size() == 0; }
        Character operator[](size_t i) const;
        Character back() const { return (*this)[size() - 1]; }
        void push_back(const Character &c);
        // Shortened to n characters (the word carried to the next line left out).
        void resize(size_t n);
        void clear();
        void shrink_to_fit() {}

    private:
        struct Packed {
            int index, bidiIndex;
            FontHandler::TextStyle style;
            int16_t rise, advance, width, lineHeight, spacing;
            int16_t picture, shaped;   // their places in the lists, or -1
            bool shapedPart;
        };
        BookArray<Packed, HEAD> chars{BookArrays::line};
        BookArray<Packed, 1> parked{BookArrays::line};
        bool isParked = false;
        // Its characters in memory again, when parked.
        void unpark();
        std::vector<std::shared_ptr<const InlinePicture>> pictures;
        std::vector<std::shared_ptr<const std::vector<OutlineFont::Shaped>>> shapedWords;
    };
#endif
    LineChars line;
    // Without PSRAM, the characters a word has room for as the parser is made.
    static const size_t WORD_RESERVED = 64;
    // What the line's end (finishLine) and a word carried to the next line need of the line,
    // kept as each character is added (addCharacter) rather than read from its characters:
    // how many it has and the last, its trailing spaces and their width, the letter-spacing
    // of the last character before them, its spaces, the first strong letter outside
    // isolates (rules P2 and P3), the last outside embeddings and isolates, and whether any
    // character needs the bidirectional algorithm.
    struct LineTrack {
        int count = 0;
        int last = ' ';
        int trailing = 0, trailingWidth = 0, lastSpacing = 0;
        int spaces = 0;
        int firstIsolates = 0, firstStrong = -1; // -1 none yet, -2 none before a separator
        int lastDepth = 0, lastStrong = -1;
        bool resolving = false;
        int width = 0;   // lineBufferWidth's share from the characters added
    };
    LineTrack track;
    // The word the line ends with, since the last space or break between characters: the
    // characters a word begun in an earlier text node takes to the next line when it does
    // not fit (parseTextBlock), or that page floats set again below them (placePageFloats);
    // tailAt is the line as it was before the word began. A word of more characters than
    // TAIL_MOST (marks or joiners, which take no room) stays on its line instead.
    static const int TAIL_MOST = 32;
    Character tail[TAIL_MOST];
    int tailCount = 0;
    bool tailOverflowed = false;
    LineTrack tailAt;
    bool lineEmpty() const { return track.count == 0; }
    // Forget the line's characters (finishLine, or a line begun anew).
    void clearLineTrack();

    // Without PSRAM, a spread is laid out twice (EpubParser::renderChapterPages): measuring,
    // each line of its two pages is recorded as it ends; then drawing, each character of a
    // line is drawn as it is set, placed by its line's record, so a line keeps no characters.
    // A line held for its paragraph's bidirectional resolution, or reordered, is still kept
    // and drawn as it ends, as is a line no measuring recorded (a preview, a box read again).
    struct LineRecord {
        int16_t x = 0;            // where its first character is drawn
        int16_t baseline = 0;
        int16_t ascent = 0, descent = 0;
        int16_t extra = 0;        // justification's pixels, shared among its spaces
        uint16_t spaces = 0;      // the spaces sharing them, 0 for none
        uint16_t first = 0;       // of the characters added to it, the first that stays
        uint16_t end = 0;         // how many stay, before its trailing spaces
        bool streamed = false;    // drawn as it is set
        bool known = false;
        bool operator==(const LineRecord &) const = default;
    };
    // Lines a page may have beyond which the rest are kept and drawn as they end.
    static const int LINES_MOST = 128;
    // A spread's pages, each where it is drawn: on a board of one page, the one (its static
    // memory is the board's, and the X3's heap is carved into pages after it).
    struct LineTable {
        int page = -1;            // the spread's first page in its chapter
        unsigned char *frames[2] = {nullptr, nullptr};   // where each page is drawn
        LineRecord lines[BOARD_PAGES][LINES_MOST];
    };
    LineTable *recordLines = nullptr;       // measuring
    const LineTable *placeLines = nullptr;  // drawing
#if !BOARD_PSRAM
    // The bidirectional levels of the paragraphs whose lines the drawing would hold for them,
    // resolved as the measuring ends each (reading on past the spread's last page to there),
    // so the drawing draws each such line as it ends: an entry a paragraph, by where it begins
    // (its first text node, and where in that node's text), and its levels, on the card.
    // A paragraph the drawing finds no entry for (one in a box read again) is held as before.
    struct BidiLog {
        struct Entry {
            int32_t node = -1, offset = 0;
            uint32_t at = 0, length = 0;   // its levels' place, and how many
            int8_t level = 0;              // the paragraph's level, resolved whole
            bool whole = false;            // resolved whole, else a line at a time (bidiLine)
        };
        BookArray<Entry> entries{BookArrays::bidi};
        BookArray<uint8_t> levels{BookArrays::bidi};
        bool find(int node, int offset, Entry &found) const;
    };
    BidiLog *recordBidi = nullptr;        // measuring
    const BidiLog *placeBidi = nullptr;   // drawing
    // Whether paragraphs' text is gathered (bidiStored.h): not while counting, which draws
    // nothing, and so resolves nothing.
    bool gatherText = true;
#endif
    // The page being laid out, as the HTML parser numbers it: one more at each page's end
    // (finishPage), as the word carried to the next page is set before the HTML parser moves on.
    int linePage = 0;
    // Whether a line's characters are kept: not while measuring or counting, where nothing is
    // drawn (keepCharacters false), nor for a line drawn as it is set.
    bool keepCharacters = true;
    int lineAdds = 0;     // characters added to the line, those that left it too
    int lineFirst = 0;    // the first of them that stays on it, after a line begun anew
    const LineRecord *drawingLine = nullptr;   // the line drawn as it is set, its record
    int drawX = 0, drawSpaces = 0;
    // The record of the line being set, on the spread's pages, or null.
    LineRecord *lineRecord(LineTable *table) const;
    // Without PSRAM, whether its text buffers are the ones lent to every layout's parser
    // (contentParser.cpp), given back as it ends. A parser's own, never a copy's: a copy (a
    // layout's saved state, HtmlParser::State) holds copies of the buffers, and ending, it
    // marked them given back while the parser it copied still had them, so the next parser
    // made another set of 16 KB; put back, a parser keeps its own.
    struct Borrowed {
        bool is = false;
        Borrowed() = default;
        Borrowed(const Borrowed &) {}
        Borrowed &operator=(const Borrowed &) { return *this; }
        operator bool() const { return is; }
        Borrowed &operator=(bool b) { is = b; return *this; }
    } borrowed;
    int lineBufferWidth=0;
    int maxLines = 0;
    int fontHeight = 0;

    int currentLine;
    int pageSpacing = 0; // pixels of top margin and block spacing above currentLine on this page
    int lineIndent = 0;  // pixels of first-line indent before the line, which may be negative
    int lineDirection = DIRECTION_LTR; // its paragraph's direction (Style::direction)
    // The bidirectional algorithm resolves a whole paragraph, then each line is reordered. A
    // paragraph's text, as the HTML parser decodes it, is gathered in paragraphText
    // (collectText) up to BIDI_PARAGRAPH_LIMIT characters, and the drawn lines of one that
    // needs the algorithm are held (heldLines) until it ends (endBidiParagraph), when it is
    // resolved and they are drawn; the HTML parser reads on past its last page to there
    // (holdingLines). A paragraph longer than the limit has each line resolved on its own,
    // between the strong letters around it (bidiBefore and bidiAfter). Either way a page is
    // drawn the same however it is reached: drawn from its start (Book::PageStart), the text
    // of its paragraph before it is decoded and gathered from paragraphNode, the text node
    // where the paragraph began.
    // Without PSRAM, a paragraph's text is gathered on the card, whatever its length (bidiStored.h,
    // gathered): each character's class and the brackets' code points, from paragraphFrom on,
    // and resolved whole there. Its lines are held only where the measuring left no levels for
    // them (recordBidi, placeBidi). The store is shared by the parser's copies (a layout's
    // saved states), and only added to while any is kept, so a state restored drops what was
    // gathered after it (restoreFrom); with none kept, it is emptied as each paragraph ends.
    static const int BIDI_PARAGRAPH_LIMIT = BOARD_PSRAM ? 65536 : 0x7fffffff;
    std::vector<uint32_t> paragraphText;
#if !BOARD_PSRAM
    struct Gathered;
    std::shared_ptr<Gathered> gathered;
    size_t paragraphFrom = 0;   // where the paragraph's text begins among what is gathered
    int paragraphOffset = 0;    // where it begins in paragraphNode's text
    int collectedBase = 0;      // the place in the paragraph of collectedNode's first character
    // Measuring, a paragraph the drawing would hold lines of, to resolve as it ends; and its
    // direction.
    bool paragraphHeld = false;
    int heldDirection = 0;
    // Whether paragraphs are gathered now: not counting, nor drawing where the measuring logged
    // their levels (placeBidi), as a paragraph the measuring did not log needs none; but in a
    // box, which turns the log off. And whether the paragraph being laid out is.
    bool gathering() const { return gatherText && !placeBidi; }
    bool paragraphGathered = false;
    void noteClass(int c);
    // A paragraph's flags (paragraphBidi and the others) from the rest of a node's text, from
    // from on, where a preformatted line break in it began the paragraph (endBidiParagraph).
    void noteRest(const std::vector<int> &text, size_t from);
    // A line's levels and visual order (bidiLevels, bidiOrder), from its paragraph's levels
    // in levels from at on (length of them).
    void bidiLineFromLevels(const LineChars &chars, size_t end, int paragraph, const BookArray<uint8_t> &levels,
                            size_t at, size_t length);
#endif
    int paragraphLength = 0;  // characters gathered, past the limit too
    int paragraphDropped = 0; // of them, the first not kept, once past the limit
    int paragraphNode = -1;   // the text node it began in
    int collectedNode = -1;   // the text node gathered last
    bool paragraphBidi = false; // it has right-to-left letters, Arabic numbers, or explicit formatting
    bool paragraphLeft = false;     // it has left-to-right letters
    bool paragraphExplicit = false; // it has explicit formatting characters
    void noteParagraphText(const uint32_t *text, size_t n);
    // Gather the decoded text of text node node; returns the place of its first character
    // in its paragraph's text. A skipped node (before a page drawn from its start) ends the
    // paragraph at a preformatted line break in it, as laying it out would.
    int collectText(int node, const std::vector<int> &text, bool skipped);
    bool paragraphFits() const { return paragraphLength <= BIDI_PARAGRAPH_LIMIT; }
    // The text node where the paragraph being laid out began, or -1 when it has no text yet.
    int paragraphStart() const { return paragraphLength > 0 ? paragraphNode : -1; }
    // A drawn line kept to be drawn when its paragraph has been resolved, or drawn at once.
    struct HeldLine {
        LineChars chars;
        size_t end;                 // its characters before its trailing spaces
        int left, room, baseline, width, align, indent;
        int ascent = 0, descent = 0; // the line box's above and below its baseline
        bool wrapped;
        int direction;              // its paragraph's (Style::direction)
        int paragraph;              // its paragraph's level, as resolving it alone takes it
        int before, after;          // bidiBefore and bidiAfter as it ended
        unsigned char *framebuffer;
    };
    std::vector<HeldLine> heldLines;
#if BOARD_PSRAM
    bool holdingLines() const { return !heldLines.empty(); }
#else
    // Measuring, a paragraph to be resolved is read to its end as one with lines held is.
    bool holdingLines() const { return !heldLines.empty() || (recordBidi && paragraphHeld); }
#endif
    // Draw the held lines: resolving their paragraph whole when it fits the limit, else each
    // line on its own.
    void releaseHeldLines(bool whole);
    void drawLine(const HeldLine &held, const LineChars &chars, int paragraph);
    // A line's bidirectional levels (its visual order walked from them, Bidi::visualEach),
    // kept so they are rarely allocated: without PSRAM, a BookArray on the card past its
    // first ones. The code points and classes of a run of characters the layout added (a list
    // marker, a tab), resolved alone, and with PSRAM, of the line resolved alone.
#if BOARD_PSRAM
    std::vector<uint8_t> bidiLevels;
#else
    BookArray<uint8_t, 256> bidiLevels{BookArrays::line};
#endif
    std::vector<uint32_t> bidiText;
    std::vector<uint8_t> bidiClasses;
    // Resolve a line of a paragraph too long to resolve whole, between the strong letters
    // around it; returns its paragraph's level, or -1 for a line of left-to-right text in a
    // left-to-right paragraph, which needs no reordering.
    int bidiLine(const HeldLine &held, const LineChars &chars);
#if BOARD_PSRAM
    // A line's levels, of a paragraph resolved whole, from the paragraph's levels.
    void bidiLineFromParagraph(const std::vector<Character> &chars, size_t end, int paragraph,
                               const std::vector<uint8_t> &levels);
#endif
    // What a paragraph carries from line to line for its lines resolved on their own: the
    // level a paragraph of direction auto took from its first strong letter (rules P2 and
    // P3), -1 until it has one; and the class (Bidi::L, R, or AL) of the last strong letter
    // of its earlier lines outside embeddings and isolates, -1 for none. Both are kept with
    // each page start (bidiState).
    int bidiParagraph = -1;
    int bidiBefore = -1;
    // The class of the first strong letter or number of the word after a line that wraps
    // (Bidi::L, or R for the others, as rule N1 counts numbers); -1 when none is known. Set
    // for one line.
    int bidiAfter = -1;
    // End a bidirectional paragraph: at a block boundary (which ends its direction too) or a
    // forced break of class B (<br>, a preformatted line break). Its held lines are drawn.
    // Its text is forgotten, but for what follows keepFrom when it is 0 or more (the text
    // after a preformatted line break, which begins the next); returns the places that text
    // moved back by.
    int endBidiParagraph(bool block, int keepFrom = -1);
    int bidiState() const;
    void setBidiState(int state);
    // Set bidiAfter from characters that follow the line, unless an earlier call has.
    void followedBy(const Character *chars, size_t n);
    // The same, from text's code points from from up to to.
    void followedByText(const std::vector<int> &text, int from, int to);
    bool afterHeading = false; // the next block follows a heading, so its paragraph is not indented
    int currentTextBlockIndex;
    Renderer *renderer = nullptr;
    int textAlign = 0;
    int wordCount = 0;
private:
    int linesUsed() const;
    void updateMetrics();
    // Begin a line of text in a style, with its block's margins, its indent if it begins
    // the block, and the space before it.
    void startLine(const Style &style, bool firstLine);
    void applySpace();
    Character character(int index, const Style &style, bool &wordStart) const;
    // The same, with the family runFamily gives the style, which a text block works out once.
    Character character(int index, const Style &style, bool &wordStart, int family) const;
    // The same, its faces chosen in context, as they were when its word was measured.
    Character character(int index, const Style &style, bool &wordStart, int family, const TextContext &context) const;
    // parseTextBlock's characters of a shaped word being laid out, after its first. Without
    // PSRAM an unshaped word's are not kept but made again as they are set (WordChars).
    std::vector<Character> word;
    // How many of a word's n characters (first, then those at gives, from 0) end a line when
    // it is hyphenated to fit room, with a hyphen after them; 0 when it may not be broken so.
    template <typename At>
    int hyphenation(const Character &first, int n, At at, int room, const Style &style, int family);
    // The context TextSetter chooses a style's faces by: the book's own family, the
    // language, the font class, and the line's direction.
    const TextContext &textContext(const Style &style) const;
    // textContext's last answer, and what it was for.
    mutable TextContext lastContext;
    mutable int lastContextLanguage = -2, lastContextNamed = -2, lastContextClass = -2, lastContextDirection = -2,
                lastContextParagraph = -2;
    void addCharacter(const Character &c);
    // Keep what the line needs of a character added to it, width wide (track, tail).
    void noteCharacter(const Character &c, int width);
#ifdef DIPTYX_SIMULATOR
    // The simulator's check that track and tail say what the line's characters do.
    void checkLineTrack(const char *where) const;
#endif
    int characterWidth(const Character &c) const;
public:
    // The page began at a forced break (a chapter's start, or break-before), so the space
    // before its first line is kept.
    bool forcedBreak = true;
    // A <wbr> came since the last text: a line may break before the next character.
    bool breakOpportunity = false;
    // The inline picture parseTextBlock sets as U+FFFC, and whether the line has words on it
    // (a picture after them is set in the line, CSS's inline <img>).
    std::shared_ptr<const InlinePicture> pendingPicture;
    // The book's archive and file, for a shape-outside url()'s picture.
    ZipFile *shapeZip = nullptr;
    std::string shapeBase;
    int pendingPictureRise = 0;
    int pendingStrutAscent = 0, pendingStrutDescent = 0; // its text's face
    bool lineHasWords() const { return lineHasText; }
    // Make the image the inline picture to set next, at its CSS size in the column and its
    // vertical-align; returns false for one with no size.
    bool setInlinePicture(Image &image, Style &style);
    // Make an inline block, laid out already, the inline picture to set next: its margin
    // box's size, its baseline (from its top), and its pixels, if drawn, or where to read it
    // again to draw it.
    void setInlineBox(int width, int height, int baseline, std::shared_ptr<std::vector<unsigned char>> pixels,
                      std::shared_ptr<const BoxSource> box, int sourceX, int sourceY, const Style &style);
    // The page row of the last line's baseline set since beginBox, or -1.
    int lastBaselineRow = -1;
    // A floated block laid out into a box of its own (HtmlParser::layoutBoxFloat): the
    // widest line set since widestLine was cleared, from the page's margin; begin laying out
    // a new block formatting context at top, clear of the page's floats; how far down it
    // reaches; and place its box beside the lines, returning false when this page has no
    // room left for it below what is set on it.
    int widestLine = 0;
    void beginBox(int top);
    int boxBottom() const;
    bool placeBox(bool right, int width, int height, int containerLeft, int containerRight, int &x, int &y);
    int pageMargin() const;
    int pageTop() const;
    void refitLine() { if (lineStarted && line.empty()) fitLine(); }
    // Where a snap-inline float goes: FLOAT_LEFT or FLOAT_RIGHT, or FLOAT_NONE to stay where
    // it is, in the line (inline) or the block's alignment.
    int snapInlineSide(Image &image, const Style &style, bool inLine);
    void drawInlinePicture(const InlinePicture &picture, int x, int baseline);
    // The pending picture's line, with it, would reach past the page's foot, below something
    // set on the page: the line goes on at the next page's top.
    bool pictureNeedsNextPage() const;
private:
    int pendingSpace = 0;   // space to leave before the next line
    bool lineStarted = false;
    int lineLeft = 0, lineRight = 0; // the line's block margins
    bool lineHasText = false; // the line has more than spaces
    bool lineOnlyMarker = false; // the line holds just a list item's marker
    int lineHeight = 0;     // the line's height: the most any text needs above the baseline and below
    int lineAscent = 0;     // the most any text needs above the baseline, with half its leading
    int lineDescent = 0;    // the most any text needs below the baseline, with half its leading
    // The tallest pictures aligned to the line box's top and bottom (vertical-align: top,
    // bottom), which the line grows to hold once the rest of it is set.
    int lineTopTall = 0, lineBottomTall = 0;

    // Floats on this page, as boxes in panel pixels from its top left, margins included.
    struct FloatBox {
        bool right;
        int x, top, width, bottom;
        // A shape-outside polygon, in panel pixels, which text may run up to rather than the
        // box's edge, and its shape-margin.
        std::vector<std::pair<int, int>> shape{};
        int shapeMargin = 0;
    };
    // The floats set beside the lines of the page: without PSRAM the first KEPT in memory and
    // the rest on the card (BookArrays::floats), each a record with its shape's points in an
    // array beside, so a page of any number of floats is laid out in the memory of a few. A
    // float the lines have passed is let go (passed), as one is set no higher than the line
    // it is reached in, and nothing below its bottom looks at it again; whether any were set
    // on the page (empty) counts those let go. With PSRAM, all are kept in memory.
    class SideFloats {
    public:
        static constexpr size_t KEPT = 4;
        SideFloats();
        ~SideFloats();
        SideFloats(const SideFloats &other);
        SideFloats &operator=(const SideFloats &other);
        SideFloats(SideFloats &&other) noexcept;
        SideFloats &operator=(SideFloats &&other) noexcept;
        // Whether none was set on the page.
        bool empty() const { return set == 0; }
        // The floats not yet passed.
        size_t size() const;
        void push_back(const FloatBox &box);
        FloatBox last() const { return get(size() - 1); }
        void setLast(const FloatBox &box) { put(size() - 1, box); }
        // Each float not passed, in the order set; the box visited is a copy for one stored.
        template <typename F> void each(F f) const
        {
            for (const FloatBox &box : kept) f(box);
#if !BOARD_PSRAM
            if (stored) eachStored([&](FloatBox &box) { f((const FloatBox &)box); return false; });
#endif
        }
        // Each float, changed in place.
        template <typename F> void change(F f)
        {
            for (FloatBox &box : kept) f(box);
#if !BOARD_PSRAM
            if (stored) eachStored([&](FloatBox &box) { f(box); return true; });
#endif
        }
        // Let go of the floats whose bottoms are at or above top.
        void passed(int top);
        void clear();

    private:
        FloatBox get(size_t i) const;
        void put(size_t i, const FloatBox &box);
        std::vector<FloatBox> kept;
        size_t set = 0;   // set on the page, those let go among them
#if !BOARD_PSRAM
        struct Stored;
        std::unique_ptr<Stored> stored;   // made when a float first passes KEPT
        // Visit each stored float, writing it back when f returns true.
        void eachStored(const std::function<bool(FloatBox &)> &f) const;
#endif
    };
    // Give the float just placed the shape its style gives it (shape-outside: polygon()).
    void shapeFloat(const Style &style, FloatBox &box);
    // The edge a float's text runs up to, from where a picture is opaque past the threshold:
    // for each band of rows, the farthest an opaque pixel reaches toward the text.
    bool pictureShape(const std::string &path, int x0, int y0, int w, int h, int threshold, bool right,
                      std::vector<std::pair<int, int>> &points);
    // The farthest a float's shape reaches into the lines between top and bottom: its
    // rightmost point there for a left float, its leftmost for a right one. Returns false
    // when the shape does not reach those lines.
    static bool shapeReach(const FloatBox &box, int top, int bottom, int &x);
    SideFloats floats;
    int blockLeft = 0, blockRight = 0; // the line's block margins, before floats narrow it
    bool lineNarrowed = false;          // a float narrows the line
    int lineTop() const { return currentLine * fontHeight + pageSpacing; }
    // Where a block placed now would begin: below the line begun and the floats.
    int blockTop() const;
    int textBottom() const;
    // Page floats at the page's top and foot (float: top, bottom): the bottom of the band the
    // top ones take (0 with none), and the height the foot ones keep from the text.
    int topFloats = 0, footReserved = 0;
    void parseBlockFloat(Image &image, Style &style, bool draw, const Style &given);
    // Where a snap-block float goes: FLOAT_TOP or FLOAT_BOTTOM, or FLOAT_NONE to stay in the
    // text's flow.
    int snapSide(Image &image, const Style &style);
    void moveDown(int from, int rows, bool draw);
    // Set the line's margins from its block's and the floats beside it.
    void fitLine();
    int floatsOpen() const;
    // Find a place for a float of width by height, outer size, from top down, beside the
    // floats already there, in the column containerLeft and containerRight from the text
    // margins. Returns false when it does not fit above the status line.
    bool placeFloat(bool right, int width, int height, int containerLeft, int containerRight, int top, int &x, int &y);
    // The top of a float that begins here: this line's, if nothing is set on it yet, else
    // the next line's.
    int floatTop();
    void parseFloatImage(Image &image, Style &style, bool draw);
public:
    // Page floats (float-reference: page) that begin after something is set on their page
    // wait for the top of the next, while the text goes on filling this one.
    struct PageFloat {
        std::string imagePath, basePath;
        ZipFile *zip;
        Style style;
        int defer = 0;
        // Held by the book's float-defer rather than for want of room: the floats after it
        // need not wait behind it.
        bool byDefer = false;
        // A floated block's box (HtmlParser::layoutBoxFloat): its size, side, and column, and
        // where it was drawn ahead in pixels, a page's framebuffer, when it lands on a page
        // that is drawn.
        bool box = false, boxRight = false;
        int boxWidth = 0, boxHeight = 0, containerLeft = 0, containerRight = 0;
        std::shared_ptr<std::vector<unsigned char>> pixels{};
        int pixelsX = 0, pixelsY = 0;
        // Or, without PSRAM, where to read it again, to lay it out where it lands.
        std::shared_ptr<const BoxSource> boxSource{};
    };
    // The page floats waiting, in the order they came: without PSRAM the first KEPT in memory
    // and the rest on the card (BookArrays::floats), each a record of its style's values and
    // its box's, its strings (paths, the style's, the box source's) in a text array beside,
    // so any number wait in the memory of a few; a float's pixels drawn ahead (when its box
    // source could not be had) are kept in memory, by their place in a list of them. Placing
    // them takes the queue whole (swap) and walks it, pushing those still waiting onto a new
    // one. With PSRAM, all are kept in memory.
    class FloatQueue {
    public:
        static constexpr size_t KEPT = 4;
        FloatQueue();
        ~FloatQueue();
        FloatQueue(const FloatQueue &other);
        FloatQueue &operator=(const FloatQueue &other);
        FloatQueue(FloatQueue &&other) noexcept;
        FloatQueue &operator=(FloatQueue &&other) noexcept;
        size_t size() const;
        bool empty() const { return size() == 0; }
        void push_back(const PageFloat &f);
        // The float i places from the front.
        PageFloat get(size_t i) const;
        void swap(FloatQueue &other) noexcept;
        void clear();
        // Whether one waits for want of room rather than by float-defer (earlierWaiting).
        bool anyForRoom() const { return forRoom > 0; }

    private:
        std::vector<PageFloat> kept;
        size_t forRoom = 0;
#if !BOARD_PSRAM
        struct Stored;
        std::unique_ptr<Stored> stored;   // made when a float first passes KEPT
#endif
    };
    // A box to lay out again from its chapter where it is drawn (HtmlParser::drawOwedBoxes),
    // at (x, y) in that framebuffer: drawing a line, or placing a page float, cannot lay it
    // out itself, as laying out a box saves and restores this parser, whose line is being
    // drawn. The owner's list, which copies of this parser share.
    struct OwedBox {
        std::shared_ptr<const BoxSource> box;
        int x, y;
        unsigned char *framebuffer;
    };
    std::vector<OwedBox> *owedBoxes = nullptr;
    // The page being laid out, within its chapter, and the chapter's last page, -1 until it is
    // counted; and whether a page float was deferred from the last (float-defer: last).
    int pageIndex = 0, lastPage = -1;
    // The part of a pixel of letter-spacing carried to the next character, within a word.
    mutable int spacingCarry = 0;
    bool usedLast = false;
    FloatQueue pageFloats;
    // Set the page floats waiting, at the top of the page just begun.
    void placePageFloats(bool draw);
    // Whether a float waits for a later page for want of room: the floats after it in the
    // book then wait behind it, as no float may be set above one before it (CSS 2.1's fifth
    // float rule), which across pages keeps them in order.
    bool earlierWaiting() const { return pageFloats.anyForRoom(); }
};
