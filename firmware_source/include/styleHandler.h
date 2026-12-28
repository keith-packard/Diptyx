#pragma once
#include <string>
#include <type_traits>
#include <unordered_map>
#include "miniCSS.h"

enum TextAlign { LEFT_ALIGN, CENTERED, RIGHT_ALIGN, JUSTIFIED, START_ALIGN, END_ALIGN };
// CSS's direction, and HTML's dir="auto": a paragraph's direction by its first strong character.
enum Direction { DIRECTION_LTR, DIRECTION_RTL, DIRECTION_AUTO };
enum WhiteSpace { WHITE_SPACE_NORMAL, WHITE_SPACE_PRE, WHITE_SPACE_PRE_LINE };
enum TextTransform { TRANSFORM_NONE, TRANSFORM_UPPERCASE, TRANSFORM_LOWERCASE, TRANSFORM_CAPITALIZE };
// CSS's hyphens: none, manual (only soft hyphens break words; CSS's initial value), or auto.
enum Hyphens { HYPHENS_NONE, HYPHENS_MANUAL, HYPHENS_AUTO };
// inline-block: an atomic inline, laid out as a block of its own and set in its line
// (HtmlParser::layoutInlineBlock).
enum Display { DISPLAY_DEFAULT, DISPLAY_INLINE, DISPLAY_BLOCK, DISPLAY_NONE, DISPLAY_INLINE_BLOCK };
// CSS float, and clear as the sides it clears.
// float: left and right (inline-start, inline-end), and CSS Page Floats' top and bottom of
// the page (block-start, block-end) and snap-block, the nearer of the two.
enum Float { FLOAT_NONE, FLOAT_LEFT, FLOAT_RIGHT, FLOAT_TOP, FLOAT_BOTTOM, FLOAT_SNAP, FLOAT_SNAP_INLINE };
inline bool sideFloat(int side) { return side == FLOAT_LEFT || side == FLOAT_RIGHT; }
enum Clear { CLEAR_NONE = 0, CLEAR_LEFT = 1, CLEAR_RIGHT = 2, CLEAR_BOTH = 3 };
enum ListStyle { LIST_DISC, LIST_CIRCLE, LIST_SQUARE, LIST_DECIMAL, LIST_LOWER_ALPHA, LIST_UPPER_ALPHA,
                 LIST_LOWER_ROMAN, LIST_UPPER_ROMAN, LIST_NONE };

// The computed style of an element, from the book's CSS. Lengths are in panel pixels. Its
// values, all but its strings, are a StyleValues of their own, copied as bytes, so a float
// waiting for a page can be kept on the card with its style (contentParser.h's FloatQueue).
struct StyleValues {
    // These properties are inherited.
    int pixels = 0;      // the font size, in pixels per em
    int bold = 0;
    int italic = 0;
    int fontClass = -1;  // the generic family its font-family asks for (an OutlineFont::Class), or -1
    int namedFamily = -1; // the book's or card's family its font-family names, or -1
    int bodyClass = -1;  // the book body's fontClass, which the reader's font stands for
    bool smallCaps = false;
    int transform = TRANSFORM_NONE;
    int whiteSpace = WHITE_SPACE_NORMAL;
    // text-align as given, start and end included, and the side it comes to in the element's
    // direction (LEFT_ALIGN, CENTERED, RIGHT_ALIGN, or JUSTIFIED), as align: start is inherited
    // as start, and set by each element's own direction.
    int textAlign = START_ALIGN;
    int align = LEFT_ALIGN;
    int direction = DIRECTION_LTR; // CSS direction, or HTML's dir
    // The direction of the block the text is in, which sets its paragraphs' base direction
    // (CSS Writing Modes: a block container's direction, an inline's only its own run's):
    // inherited, and set only by blocks.
    int paragraphDirection = DIRECTION_LTR;
    int indent = 0;      // the first line's indent (text-indent), which may be negative
    int listStyle = LIST_DISC;
    int left = 0;        // the block's distance from the page's text margins
    int right = 0;
    int rise = 0;        // the baseline's height above the line's (vertical-align)
    int letterSpacing = 0; // CSS letter-spacing in 64ths of a pixel, added after each character (inherited)
    // vertical-align's keywords for an inline picture: baseline, middle, text-top,
    // text-bottom, and top and bottom (of the line box).
    enum { ALIGN_BASELINE, ALIGN_MIDDLE, ALIGN_TEXT_TOP, ALIGN_TEXT_BOTTOM, ALIGN_TOP, ALIGN_BOTTOM };
    int pictureAlign = ALIGN_BASELINE;
    // CSS line-height: a number, inherited as a factor on each element's font size (8 fraction
    // bits, when lineHeightPixels is 0), or a length or percentage, inherited as computed, in
    // pixels; lineHeightPixels is -1 for normal, the font's own line height.
    int lineHeightFactor = 0;
    int lineHeightPixels = -1;
    bool paragraph = false; // inside a <p>, where the paragraph settings apply
    int hyphens = HYPHENS_MANUAL; // where words may break at the ends of lines
    int language = -1;   // the text's language (a Hyphenator::languageId), from lang or xml:lang
    int containerWidth = 0; // the width of the nearest enclosing block with a width set, which
                            // percentages resolve against (CSS's containing block); 0: the column

    // These properties are not inherited.
    int marginTop = 0;
    int marginBottom = 0;
    int display = DISPLAY_DEFAULT;
    bool breakBefore = false; // begins a new page (page-break-before, break-before)
    int breakSide = 0;        // and the side that page is: 1 left (left, verso), 2 right (right, recto)
    bool breakAfter = false;  // what follows begins a new page
    bool keepTogether = false; // break-inside: avoid; see HtmlParser::fitFigure
    int width = 0;       // width and height, in pixels, when set
    int height = 0;
    bool widthSet = false;
    bool heightSet = false;
    int contentWidth = 0; // a block's set width, its children's containerWidth, or 0
    int maxWidth = 0;    // max-width and max-height, in pixels, or 0
    int maxHeight = 0;
    int floatSide = FLOAT_NONE; // float
    // initial-letter (CSS Inline 3): the letter's size in lines, times 100, and the line whose
    // baseline it sits on; 0 for normal. It floats left, as a drop cap does.
    int initialLetter = 0;
    int initialSink = 0;
    int clear = CLEAR_NONE;
    int ownPadding[4] = {0, 0, 0, 0}; // its own padding, top, right, bottom, left (shape boxes)
    // The left and right of the formatting context it is in, from the page's margins: 0 on the
    // page, a float's box within it (HtmlParser::layoutBoxFloat).
    int contextLeft = 0, contextRight = 0;
    int ownLeft = 0;     // the block's own left and right margins and padding, which left and
    int ownRight = 0;    // right add to its parent's
    bool autoLeft = false;  // margin-left and margin-right are auto: a block image between
    bool autoRight = false; // them is centered, or set against the other side
    int floatTop = 0;    // its top and bottom margins and padding, negative ones too, which
    int floatBottom = 0; // move a float (a drop cap pulled up to its line, say)
    // A floated figure's width, when it sets one: the float is that wide, its one picture
    // inside it as its own margins place it (centered by auto margins), however narrow.
    int floatBoxWidth = 0;
    bool floatPage = false; // float-reference: page (CSS Page Floats): it floats at the page's top
    // float-defer: a page float is set this many pages later, or, negative, on the chapter's
    // last page (-1, as "last" sets it) or so many before it.
    int floatDefer = 0;
    int shapeThreshold = 0;  // shape-image-threshold, as an alpha from 0 to 255
    // The edges snap-block() and snap-inline() may float it to: 0 near (either), 1 start (the
    // top) or left, 2 end (the foot) or right; Style's snapLength gives the distance.
    int snapEdge = 0;

protected:
    int parentPixels = 0; // the parent's font size, which em and % font sizes are relative to
};
static_assert(std::is_trivially_copyable<StyleValues>::value, "a style's values are copied as bytes");

class Style : public StyleValues {
public:
    std::string floatOffset; // float-offset: how far a float is pushed from the edge it floats to
    // snap-block() and snap-inline(): the distance from the page's top or foot, or the
    // column's left or right, within which it floats there (snapEdge the edges it may).
    std::string snapLength;
    std::string shapeOutside; // a float's shape-outside, as given, and its shape-margin
    std::string shapeMargin;

    // The root style has the book's font and size, before the book's CSS.
    Style();
    // A child's style inherits its parent's inherited properties.
    explicit Style(const Style *parent);

    // Apply declarations in cascade order. block says whether the element lays out as a
    // block, where margins apply.
    void apply(const StyleMap &declarations, bool block);
    // Set align from textAlign and direction.
    void resolveAlign();
    // The side a line starts at: the right in right-to-left text.
    int startAlign() const { return direction == DIRECTION_RTL ? RIGHT_ALIGN : LEFT_ALIGN; }

    // This returns the space at each side of the page's text, which the reader sets in points.
    static int pageMargin();

    // The book's language (dc:language, a Hyphenator::languageId), which its root style takes.
    static int bookLanguage;
};

// This converts a CSS length to panel pixels: em and ex of a font size, rem of the book's
// font size, % of base, and px, pt, pc, in, cm, and mm as physical lengths. It returns false
// when value is not a length.
bool cssLength(const std::string &value, int emPixels, int base, int &pixels);
