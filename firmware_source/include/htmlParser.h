#pragma once
#include <string>
#include <deque>
#include <list>
#include <vector>
#include "xmlTree.h"
#include "held.h"
#include <string.h>
#include <renderer.h>
#include "imageHandler.h"
#include <contentParser.h>
#include <unordered_map>
#include "miniCSS.h"
#include "chapterSheet.h"
#include "tocAnchors.h"
#include <Epub.h>
#include "styleHandler.h"
#include "styleStack.h"
#include <string_view>
#include "bookHandler.h"
#include "ZipFile.h"

enum Encoding {
    UTF8,
    ISO8859_1
};

// A table's columns, as its rows are set: where each begins and how wide it is, in pixels
// from the line's start. Empty when the cells are set an em space apart instead.
struct TableColumns {
    std::vector<int> start, width;
};

// A box (an inline block, or a floated block waiting for a later page) to be read again from
// its chapter and laid out where it is drawn, rather than drawn ahead into a page-sized
// buffer: where its start tag is (offset) and the chapter's body (bodyOffset), in its source
// (EpubParser::openChapterSource), the text reopening the elements around it, as a resumed
// reading's (Book::Resume), its width, and the layout's state at its start tag.
struct BoxSource {
    long long offset = 0, bodyOffset = 0;
    std::string reopen;
    int width = 0;
    Style parent;   // the style its own is computed beneath
    int elementIndex = 0, textNodeIndex = 0;
    // A block's ::first-letter not yet laid out at its start tag, its style; null when none.
    // The box is drawn later than its place, between the chapter's pieces, where the walk may
    // have passed a block whose letter waits: drawn with that one, the heading in Peace
    // Talks' chapter box took the drop cap of the paragraph after it.
    std::shared_ptr<const Style> firstLetter;
};

class HtmlParser : public xml::XMLVisitor
{
private:
    std::string base_path;
    ChapterSheet chapterSheet;
    StyleSheet &styleSheet = chapterSheet.sheet;
    // The cascaded declarations of an element, and of its ::first-letter. Each lasts until
    // the next call.
    const StyleMap &declarationsOf(const xml::XMLElement &element);
    const StyleMap &firstLetterOf(const xml::XMLElement &element);
    // Each open element's style, outermost first (styleStack.h). Not one array: a Style is
    // about 350 bytes, and elements 26 deep (the deepest of 960 books) asked for 11 KB in one
    // piece as it doubled, and 64 (TokenBound::DEPTH_MOST) for 22 KB. Without PSRAM, only the
    // innermost few are in memory.
    using Styles = StyleStack;
    // An element in the body whose style is on styleHierarchy. openElements holds them,
    // innermost last.
    // The walk's state just before a block's start tag, which resuming there puts back
    // (Resumed), as the data of the reopening text's diptyx-resume: kept as its values, and
    // written out only for a resume point recorded (one string a block entered was 1.4 million
    // blocks over the corpora). With lists nested deeper than LISTS_MOST, none is kept.
    struct ResumeState {
        static constexpr unsigned LISTS_MOST = 8;
        bool set = false;
        int t = 0, e = 0, i = 0, a = 0, p = 0, n = 0, c = 0, h = 0;
        unsigned d = 0, lists = 0;
        int counters[LISTS_MOST] = {};
        std::string text() const;
    };
    struct OpenElement {
        const xml::XMLElement *element;
        bool block, heading, list, table;
        // While counting, a block where reading may resume (resumes).
        ResumeState resumeState;
    };
    // The state the walk has before an element's start tag; unset when reading cannot resume
    // there.
    ResumeState resumeStateHere(const xml::XMLElement &element) const;
    // The text that reopens the elements open around element, from the body down, with their
    // earlier siblings kept, then element's own earlier siblings, ending with diptyx-resume
    // and state; empty if it cannot be written (a character other than ASCII).
    static std::string reopeningText(const xml::XMLElement &element, const std::string &state);
    // Record where reading may resume for a page beginning now, if anywhere.
    void recordResume(int page);
    size_t knownAt = 0;   // the next of knownStarts to pass
    // A style sheet in the body (a style or link element there) is read where it comes, so
    // reading cannot resume after it.
    bool noResumes = false;
    // Each open table's column positions, empty when its columns do not fit a line.
    std::vector<TableColumns> tableColumns;
    TableColumns measureColumns(const xml::XMLElement &table, const Style &style);
    TableColumns columnsFrom(std::vector<int> widths, const Style &style);
    bool streamedWidths(const xml::XMLElement &table, const Style &style, std::vector<int> &widths);
    bool readAgain(const xml::XMLElement &element, xml::XMLVisitor &visitor);
    // An element visited whole, as Accept visits one held whole: one being read now, not held
    // (a float or inline block where it can be read again, measuresAgain), visited with its
    // content read again from the card, so its size is not held in memory.
    void visitWhole(const xml::XMLElement &element);
    // Its pictures counted and whether it has text (countContent), likewise.
    void countWhole(const xml::XMLElement &element, int &pictures, bool &text);
    int cellWidth(const xml::XMLElement &cell, const Style &style);
    std::vector<OpenElement> openElements;
    std::vector<int> listCounters; // the last number of each open list
    Style elementStyle(const xml::XMLElement &element, bool &block, bool floating = false);
    // A floated inline element (a drop cap, say) is gathered whole, its text and any image
    // in it, then set as a float when it ends.
    struct FloatCapture {
        const xml::XMLElement *element = nullptr;
        Style style;             // its style as a float, with its margins
        std::vector<int> text;
        std::string image;       // the path of an image in it
        Style imageStyle;
        int images = 0;
        int firstTextNode = -1;  // the first text node in it
        bool block = false;      // it is a block (a figure, say), set as one if it cannot float
        Style flow;              // its style as it is set when it does not float
        Style around;            // the style of the lines it begins (an initial letter's)
    };
    // Held only while a float is gathered.
    Held<FloatCapture> floatCapture;
    // A block whose first letter has a style of its own (::first-letter), until its first
    // letter is set.
    const xml::XMLElement *firstLetterBlock = nullptr;
    Held<Style> firstLetterStyle;   // made at the first block that has one, then kept
    // Set the first letter of text, with the punctuation before it, in firstLetterStyle,
    // removing them from text.
    // base is the text's place in its paragraph's text (ContentParser::collectText), moved
    // past the letter.
    // Lay out text's first letter in the first letter's style, setting from to where the rest
    // of text begins.
    void layoutFirstLetter(const std::vector<int> &text, bool newLine, bool draw, int base, int &from);
    void layoutFloat();
    // Lay out an image of the chapter, at the size and place its style gives it.
    void layoutImage(const std::string &imagePath, Style style);
    // Make a shape-outside url() a path within the book, for the content parser to read.
    void resolveShapeUrl(Style &style);
    // Hand the font handler the book's fonts the style sheet names (@font-face).
    void registerFontFaces();
    size_t fontFacesRegistered = 0;   // the sheet's faces when last registered
public:
    // The book's mode ends: the text buffer lent from parser to parser is let go.
    static void endMode();
private:
    // Begin a new page for a page break, unless this one is still empty.
    void breakPage();
    // After a break that asks for a side (1, left or verso; 2, right or recto, as a book read
    // left to right has them), leave a blank page if the page begun is on the other side, as
    // print does. A spread's left page is a chapter's even pages.
    void placeOnSide(int side);
    // A block that asks not to break inside it (break-inside: avoid: a figure, a picture and
    // its caption) is parsed whole, then laid out first in measuring mode, which draws and
    // records nothing and is then undone: if it would break across a page, its one picture
    // shrinks so the block fits, keeping two thirds of its size at least, as a picture alone
    // does; else it begins the next page. One taller than a page breaks as it must.
    void fitFigure(const xml::XMLElement &element);
    // Lay the element out in measuring mode and undo it; returns the pages it moves on, and
    // sets images and imageHeight to the block images it set and the last one's height.
    int measureFigure(const xml::XMLElement &element, int imageLimit, int &images, int &imageHeight);
    int shrinkFigure(const xml::XMLElement &element, int natural, int low);
    bool measuring = false;
    const xml::XMLElement *figure = nullptr;   // the figure whose picture's height is limited
    // What laying out an element changes, saved before measuring and put back after.
    struct State {
      int currentPage, pageReturn, currentElementIndex, textNodeIndex, textNodeLength;
      bool nodeLeadingSpace, isNewLine, afterBreak, preStart, precedingWhiteSpace, imagePresentOnPage;
      bool doneParsing, reachedStop, breakPending, rightPageForced, previewStarted, previewFirstLetter;
      int preColumn, rightPageElement, rightPageOffset, rightPageBidi, rightPageParagraph;
      const xml::XMLElement *firstLetterBlock;
      Held<Style> firstLetterStyle;
      Held<FloatCapture> floatCapture;
      Styles styleHierarchy;
      std::vector<OpenElement> openElements;
      std::vector<int> listCounters;
      std::vector<TableColumns> tableColumns;
      std::vector<Book::BookMark> bookMarks;
      unsigned char *framebuffer;
      ContentParser content;
    };
    State save() const;
    // Put the layout back as save left it, its containers moved out of state, which is left
    // emptied: the restore allocates nothing, as it may be done while an exception unwinds.
    void restore(State &state);
    bool breakPending = false; // a block asked for a page break after it
    int currentPage = 0;
    int targetPage = 0;
    EpubParser *epub = nullptr;
    unsigned char *leftScreenBuffer;
    unsigned char *rightScreenBuffer;
    Encoding encoding = UTF8;



public:
    HtmlParser(const char *html, int length, const std::string &base_path, int page, EpubParser *epub, unsigned char *leftScreenBuffer=nullptr, unsigned char *rightScreenBuffer=nullptr);
    HtmlParser(xml::Source source, void *context, size_t length, const std::string &base_path, int page, EpubParser *epub, unsigned char *leftScreenBuffer=nullptr, unsigned char *rightScreenBuffer=nullptr);
    ~HtmlParser();

    const char *htmlRaw;
    bool parseInPlace = false; // visited as it is read, rather than read whole and then visited
    xml::Source source = nullptr;   // where the chapter comes from, when not htmlRaw
    void *sourceContext = nullptr;
    int htmlLength;

    bool VisitEnter(const xml::XMLElement &element, const xml::XMLAttribute *firstAttribute);
    bool Visit(const xml::XMLText &text);
    // Lay out a text node, or a piece of a long one. Returns false once parsing is done.
    bool visitText(std::string_view text);
    // Buffers for text nodes, kept between them so they are rarely allocated.
    std::string textValue;
    std::vector<int> decoded, expanded;
    // The em space set between a row's cells where it has no columns, kept as long as the
    // parser, as a page's end may leave it to the next page as its overflow: a function's
    // static, made at its first use in a layout's arena, outlived it, its page held to the end.
    const std::vector<int> emSpace{0x2003};
    // A text's code points, references decoded, in decoded, for measuring a table's cells
    // (as a table is entered, when no text node is being visited): two arrays made for each
    // text, as long as it (up to 4 KB each), found the X3's heap without them.
    const std::vector<int> &decodedText(const char *value);
    bool borrowedText = false;   // decoded is the spare made in what lasts (htmlParser.cpp)
    bool VisitExit(const xml::XMLElement &element);
    void parse();
    Renderer* renderer = nullptr;
    ContentParser* contentParser = nullptr;
    void emptyTextOverflow();
    // Move to the next page: the right one of the spread being drawn, or past it.
    // The remaining argument is how many characters of the current text node move to the
    // new page, or -1 when an image moves there.
    void nextPage(int remaining);
    // Return whether the current page is drawn. That is the target spread's two pages, or
    // in a preview, its one page once it has started.
    bool drawingPage() const;
    bool isNewLine = true;
    bool afterBreak = false;  // the line began after a <br>, so it is not a first line
    bool preStart = false;    // a preformatted block began, so a line break first in it is dropped
    int preColumn = 0;        // the column preformatted text has reached, for tab stops
    bool precedingWhiteSpace = false;
    bool imagePresentOnPage = false;
    bool doneParsing = false;
    // Stop the walk for a press waiting, where it gives way to input (abandonOnInput).
    bool givingWay();
    int pageReturn = 0;
    int currentElementIndex = 0;
    int textNodeIndex = -1;       // the text node being laid out, counting every one in the chapter
    int textNodeLength = 0;       // and its length in characters
    // Where the target spread's right page begins, as a text node and a character in it.
    // The element is -1 when there is no right page.
    int rightPageElement = -1;
    int rightPageOffset = 0;
    bool rightPageForced = false; // and whether it began at a forced break, keeping the space above it
    int rightPageBidi = 0;        // and the bidirectional state there (ContentParser::bidiState)
    int rightPageParagraph = -1;  // and the text node its paragraph began in (ContentParser::paragraphStart)
    // A preview lays out one page as the target page, beginning at a text node and a
    // character in it and skipping the chapter before them. Set these before parse().
    int previewElement = -1;
    int previewOffset = 0;
    bool previewForcedBreak = false;
    int previewBidi = 0; // the bidirectional state where the preview begins (ContentParser::bidiState)
    // The text node its paragraph began in, whose text from there is decoded and gathered
    // rather than skipped, or -1 (ContentParser::paragraphStart).
    int previewParagraph = -1;
    // The pages wanted are laid out, but lines of a paragraph that goes on past them wait
    // for its end (ContentParser::holdingLines): the parser reads on to there, gathering
    // the text without laying it out.
    bool finishingParagraph = false;
    // A float's gathered text is being set in the lines (layoutFloat), where no page start is
    // usable.
    bool settingCapturedFloat = false;
    bool settingInlinePicture = false; // a page that begins at one has no start in a text node
    // A floated block of more than a picture is laid out into a box of its own: measured in a
    // column of its width, placed beside the lines, then laid out in its box. While it is,
    // it is boxFloatElement, which is set as a block between boxLeft and boxRight.
    const xml::XMLElement *boxFloatElement = nullptr;
    // A floated block of text that would not fit a page's height (layoutBoxFloat), which is
    // then set in the flow as a block, broken across pages as one is: no page has room to
    // float it, and gathered whole as a float of a few letters is (floatCapture), a float of
    // 200 paragraphs asked for its text in one piece.
    bool floatTooTall = false;
    bool drawingAhead = false; // a box drawn ahead, for a page float on a page drawn later
    // The spread laid out measuring, its lines recorded and nothing drawn, before it is laid
    // out again drawing (EpubParser::renderChapterPages).
    bool measuringLines = false;
    // The side the chapter's first page is on (0 left, 1 right: chapters begin on the next
    // page), whether its layout depended on its pages' sides, and whether only targetPage is
    // drawn (a spread whose pages are two chapters').
    int startSide = 0;
    bool usedSide = false;
    bool singlePage = false;
    bool leftSide() const { return (currentPage + startSide) % 2 == 0; }
    int pageReached() const { return currentPage; } // the last page laid out, within the chapter
    bool pageDrawn(int page) const;
    int boxLeft = 0, boxRight = 0;
    bool layoutBoxFloat(const xml::XMLElement &element, const Style &style);
    bool readableAgain(const xml::XMLElement &element, const xml::XMLElement **body = nullptr, std::string *reopen = nullptr);
    // Lay out and draw a box; whether it drew a picture.
    bool drawBox(const xml::XMLElement &element, int x, int y, int width);
    bool measureBox(const xml::XMLElement &element, const Style &style, int left, int contentWidth,
                    int &height, int &widest, int &words, int *baseline = nullptr);
    bool layoutInlineBlock(const xml::XMLElement &element);
    // Without PSRAM, where to read a box again to draw it (BoxSource), or null where it cannot
    // be (a chapter in UTF-16, a name or value outside ASCII around it), when it is drawn
    // ahead instead.
    std::shared_ptr<const BoxSource> boxSource(const xml::XMLElement &element, int width);
    // The boxes whose lines or places were drawn, laid out (ContentParser::OwedBox) before
    // the next of the chapter is read (readDrawing) and as the parse ends: outside the
    // content parser's drawing, and with no visit beneath, on as shallow a stack as a visit's.
    std::vector<ContentParser::OwedBox> owedBoxes;
    void drawOwedBoxes();
    static long readDrawing(void *parser, char *buffer, size_t size);
    void redrawBox(const BoxSource &box, int x, int y, unsigned char *framebuffer);
    friend class BoxRedraw;
    void drawBoxAgain(const xml::XMLElement &element, const BoxSource &box, int x, int y);
    // An inline block too tall for a page is set as a block in the flow instead, which pages
    // may break, at the width and place it would take in its line: this style.
    // Held only until the block's visit takes it.
    Held<Style> inlineBlockAsBlock;
    // The inline block being set so: a page that begins in it has no usable start, as the
    // layout of a page from its start skips it.
    const xml::XMLElement *blockifiedInlineBlock = nullptr;
    // Set the pending inline picture (or block) in the line, in style.
    void setInlineCharacter(const Style &style);
    void endLayout();
    bool previewStarted = false;
    int currentChapterIndex = 0; //the current chapter
    int currentChapterStartPageIndex = 0; //at what page does the chapter start
    bool indexingMode = false; //are we currently indexing a book
    // Stop laying out once a press waits, as background pagination gives way to the reader;
    // abandoned says it did, and the chapter's count is not to be used.
    bool abandonOnInput = false;
    bool abandoned = false;
    // Memory ran out partway, so the rest of the chapter was left out: its pages, drawn,
    // stand, but its count is not to be used.
    bool ranOutOfMemory = false;
    // Stop laying out at this text node, once its page is known; reachedStop says it was.
    int stopAtElement = -1;
    bool reachedStop = false;
    // While counting, where each page begins is added here; see Book::pageStarts. Or, when
    // the book's are kept in a file, added to its chapter there as they are found (startsInto),
    // so a chapter of thousands of pages holds none of them in memory.
    std::vector<Book::PageStart> *pageStarts = nullptr;
    Book::Starts *startsInto = nullptr;
    int startsChapter = -1;
    // While drawing, where each page passed on the way to the pages drawn begins, with its
    // page within the chapter: so the next page turn starts at the page before it rather than
    // laying the chapter out again from wherever its starts were last known.
    std::vector<std::pair<int, Book::PageStart>> *passedStarts = nullptr;
    // Or, when the book's starts are kept in a file, added to its chapter there as they are
    // passed, each where the starts known end with the page before it: gathered, a walk from
    // a chapter's start to a page past its end gathered every page's.
    Book::Starts *passedInto = nullptr;
    int passedChapter = -1;
    // While counting, where reading may resume, for pages' starts; see Book::resumes.
    std::vector<Book::Resume> *resumes = nullptr;
    // Skipping to a page from its start: the chapter's pages' starts, those passed recorded as
    // places reading may resume (with resumes), where none is within resumeGap pages before,
    // among those found here and resumesHave, the chapter's already.
    const Book::Starts *knownStarts = nullptr;
    int knownChapter = 0, knownCount = 0;   // knownStarts' chapter, and its starts
    const std::vector<Book::Resume> *resumesHave = nullptr;
    int resumeGap = 1;
    // Reading resumes partway through the chapter (Book::Resume): its source gives the
    // reopening text, whose diptyx-resume (Resumed) puts the walk's state back. resumed says
    // it was reached and taken, so the layout stands; otherwise it is laid out again from the
    // chapter's start.
    bool resuming = false;
    bool resumed = false;
    // Where the chapter's text resumed is, less where the resumed reading has it (after the
    // reopening text): elements' offsets from there on, made the chapter's.
    long long offsetShift = 0;
    void Resumed(const char *state) override;
    // A spread drawn from its left page's start, as a preview of two pages.
    bool previewSpread = false;
    // The page a preview's start begins, when it is earlier than the page to draw (a spread
    // whose own start cannot be used is laid out from the nearest one before it that can); -1
    // when it is the page to draw.
    int previewPage = -1;
    // While counting, the elements the table of contents names in this chapter, by id, to
    // their entries; each entry found is noted, and placed on the page its first text or
    // picture is set on (after any page break its element asks for), in tocFound as the
    // entry and the page within the chapter.
    const TocAnchors *tocAnchors = nullptr;
    std::vector<int> tocPending;
    std::vector<std::pair<int, int>> tocFound;
    void placeTocEntries()
    {
      for (int entry : tocPending) tocFound.push_back({entry, currentPage});
      tocPending.clear();
    }
    // Whether a block's first letter may still be set where the preview starts: not when the
    // page it starts was found with that letter already set.
    bool previewFirstLetter = true;
    // Whether the preview's first text node begins with a joining space: -1 when no start
    // recorded it. nodeLeadingSpace says whether the text node being laid out did.
    int previewLeadingSpace = -1;
    bool nodeLeadingSpace = false;
    // Whether an element starts a block that is parsed whole to be kept together.
    bool keptTogether(const xml::XMLElement &element);
    // Whether a table is measured by reading it again rather than held whole (parsedWhole).
    bool measuresAgain(const xml::XMLElement &element) const;
    // The last element keptTogether chose for being kept together (break-inside: avoid),
    // rather than for being a float or an inline block, whose layout needs all of it: the
    // one the parse may let go of, laid out then as it streams (MayRelease).
    const xml::XMLElement *keptBlock = nullptr;
    bool MayRelease(const xml::XMLElement &element) override;
    // The style keptTogether computed, as its element's start tag was read, for the visit
    // of that element that follows at once, rather than computed again; used once.
    struct {
        const xml::XMLElement *element = nullptr;
        size_t depth = 0;
        Held<Style> style;   // made at the first start tag, then kept
        bool block = false;
    } startStyle;
    // The book whose opening notice shows how far through the chapter layout has got; empty
    // when none does. The chapter fills the bar's part from progressFrom, progressSpan
    // percent wide, when several chapters are laid out under one notice.
    std::string progressTitle;
    int progressFrom = 0, progressSpan = 100;
    std::vector<Book::BookMark> bookMarks; //list of bookmarks for bookmark retention
    Styles styleHierarchy; //the hierarchical list of styles
    ZipFile* zip = nullptr;
};
