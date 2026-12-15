#pragma once
#include <stdlib.h>
#include <vector>
#include "renderer.h"
#include "styleHandler.h"
#include "imageHandler.h"

extern "C" {

// Display resolution
#define GLYPH_WIDTH 16
#define GLYPH_HEIGHT 16
#define EPD_WIDTH       648
#define EPD_HEIGHT      480
}

class ContentParser {
public:
    // A character of a line and how it is set.
    struct Character {
        int index;
        FontHandler::TextStyle style;
        int rise; // its baseline's height above the line's
        int advance = -1; // for a tab, the space it leaves; otherwise -1, for the glyph's
        int width = -1;   // the glyph's advance, measured when the character is made
        int lineHeight = -1; // its CSS line-height in pixels, or -1 for its font's own
        // A shaped word's glyphs, in visual order, on its first character, whose width is the
        // word's (shapeWord); its other characters are shapedPart, taking no room.
        std::shared_ptr<const std::vector<OutlineFont::Shaped>> shaped;
        bool shapedPart = false;
    };

    ContentParser(Renderer* renderer);
    ~ContentParser();
    void parseTextBlock(const std::vector<int> &textBlock, bool newLine, const Style &style, bool draw);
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
    void parseOverflowedImage(Style style,bool draw);
    void imageSize(Image &image, Style &style);
    int imageLeft(const Style &style, int width);
    // End the line, aligned. A justified line is spread to the margins only when wrapped,
    // since a block's last line or one ended by a line break is not.
    void finishLine(bool draw, int align=LEFT_ALIGN, bool wrapped=false);
    // End a block's last line, if it has anything on it.
    void finishBlock(bool draw, int align=LEFT_ALIGN);
    void finishPage(bool draw=false);
    void flushToOVerflowBuffer(std::vector<int> textBlock,int textBlockIndex);
    void finishParagraph();
    // Whether the reader's paragraph spacing replaces paragraphs' CSS margins, rather than "As book".
    static bool readerSpacesParagraphs();
    // Leave pixels of space before what follows, unless it begins a page. Adjacent spaces
    // collapse into the largest, as CSS margins do.
    void addSpace(int pixels);
    // Return whether anything is set on this page yet.
    bool pageHasContent() const { return currentLine > 0 || !line.empty() || !floats.empty(); }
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
    std::vector <int> textOverflowBuffer;
    Image *imageOverflowBuffer = nullptr;
    // A block image is no taller than this, in pixels, when it is above 0 (a figure's picture
    // shrunk so its caption fits on the page with it); images counts the block images set,
    // and imageHeight the last one's height before any shrinking.
    int imageHeightLimit = 0;
    int images = 0, imageHeight = 0;
    std::vector<Character> line;
    int lineBufferWidth=0;
    int maxLines = 0;
    int fontHeight = 0;

    int currentLine;
    int pageSpacing = 0; // pixels of top margin and block spacing above currentLine on this page
    int lineIndent = 0;  // pixels of first-line indent before the line, which may be negative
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
    int measure(const Character &c) const;
    std::vector<Character> word; // parseTextBlock's characters of the word being laid out, after its first
    // How many of a word's characters (first, then rest) end a line when it is hyphenated to
    // fit room, with a hyphen after them; 0 when it may not be broken so.
    int hyphenation(const Character &first, const std::vector<Character> &rest, int room, const Style &style, int family);
    // Shape the word text[from, to), whose first character is first and the rest rest, if
    // its script needs it (Arabic, the Indic scripts, and every other script not set a
    // character at a time): first then carries the word's glyphs and width, in the face of
    // a card family that has its characters if the style's face lacks some, and rest take no
    // room. False, leaving them as they were, for a word set a character at a time, or one no
    // font can shape.
    bool shapeWord(const std::vector<int> &text, int from, int to, const Style &style, Character &first,
                   std::vector<Character> &rest);
    std::vector<int> letters;          // hyphenation's scratch: a run of a word's letters, lowercase
    std::vector<bool> letterBreaks;    // and where the run may break
    void addCharacter(const Character &c);
    int characterWidth(const Character &c) const;
public:
    // The page began at a forced break (a chapter's start, or break-before), so the space
    // before its first line is kept.
    bool forcedBreak = true;
private:
    int pendingSpace = 0;   // space to leave before the next line
    bool lineStarted = false;
    int lineLeft = 0, lineRight = 0; // the line's block margins
    bool lineHasText = false; // the line has more than spaces
    bool lineOnlyMarker = false; // the line holds just a list item's marker
    int lineHeight = 0;     // the line's height: the most any text needs above the baseline and below
    int lineAscent = 0;     // the most any text needs above the baseline, with half its leading
    int lineDescent = 0;    // the most any text needs below the baseline, with half its leading

    // Floats on this page, as boxes in panel pixels from its top left, margins included.
    struct FloatBox {
        bool right;
        int x, top, width, bottom;
        // A shape-outside polygon, in panel pixels, which text may run up to rather than the
        // box's edge, and its shape-margin.
        std::vector<std::pair<int, int>> shape{};
        int shapeMargin = 0;
    };
    // Give the float just placed the shape its style gives it (shape-outside: polygon()).
    void shapeFloat(const Style &style, FloatBox &box);
    // The farthest a float's shape reaches into the lines between top and bottom: its
    // rightmost point there for a left float, its leftmost for a right one. Returns false
    // when the shape does not reach those lines.
    static bool shapeReach(const FloatBox &box, int top, int bottom, int &x);
    std::vector<FloatBox> floats;
    int blockLeft = 0, blockRight = 0; // the line's block margins, before floats narrow it
    bool lineNarrowed = false;          // a float narrows the line
    int lineTop() const { return currentLine * fontHeight + pageSpacing; }
    int textBottom() const;
    // Set the line's margins from its block's and the floats beside it.
    void fitLine();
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
    struct PageFloat { std::string imagePath, basePath; ZipFile *zip; Style style; };
    // The page being laid out is a left one (the left screen). Chapters begin on left pages,
    // so it alternates from there. A page float with break-before: left (or verso) waits for
    // a left page, and with right (or recto) for a right one.
    bool leftPage = true;
    bool pageFloatSideFits(const Style &style) const { return !style.breakSide || (style.breakSide == 1) == leftPage; }
    std::vector<PageFloat> pageFloats;
    // Set the page floats waiting, at the top of the page just begun.
    void placePageFloats(bool draw);
};
