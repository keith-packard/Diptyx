#pragma once
#include <string>
#include <list>
#include <vector>
#include <tinyxml2.h>
#include <string.h>
#include <renderer.h>
#include "imageHandler.h"
#include <contentParser.h>
#include <unordered_map>
#include "miniCSS.h"
#include <sstream>
#include <Epub.h>
#include "styleHandler.h"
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

class HtmlParser : public tinyxml2::XMLVisitor
{
private:
    std::string base_path;
    std::string styleSheetRef;
    StyleSheet styleSheet;
    std::string sheetSequence;     // the book style sheets read so far, for EpubParser's cache
    bool sheetsShared = true;      // false once a <style> element makes the sheet the chapter's own
    // An element in the body whose style is on styleHierarchy. openElements holds them,
    // innermost last.
    struct OpenElement {
        const tinyxml2::XMLElement *element;
        bool block, heading, list, table;
    };
    // Each open table's column positions, empty when its columns do not fit a line.
    std::vector<TableColumns> tableColumns;
    TableColumns measureColumns(const tinyxml2::XMLElement &table, const Style &style);
    int cellWidth(const tinyxml2::XMLElement &cell, const Style &style);
    std::vector<OpenElement> openElements;
    std::vector<int> listCounters; // the last number of each open list
    Style elementStyle(const tinyxml2::XMLElement &element, bool &block, bool floating = false);
    // A floated inline element (a drop cap, say) is gathered whole, its text and any image
    // in it, then set as a float when it ends.
    struct FloatCapture {
        const tinyxml2::XMLElement *element = nullptr;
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
    FloatCapture floatCapture;
    // A block whose first letter has a style of its own (::first-letter), until its first
    // letter is set.
    const tinyxml2::XMLElement *firstLetterBlock = nullptr;
    Style firstLetterStyle;
    // Set the first letter of text, with the punctuation before it, in firstLetterStyle,
    // removing them from text.
    void layoutFirstLetter(std::vector<int> &text, bool newLine, bool draw);
    void layoutFloat();
    // Lay out an image of the chapter, at the size and place its style gives it.
    void layoutImage(const std::string &imagePath, Style style);
    // Hand the font handler the book's fonts that the style sheet has gained (@font-face).
    void registerFontFaces();
    size_t fontFacesRegistered = 0;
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
    void fitFigure(const tinyxml2::XMLElement &element);
    // Lay the element out in measuring mode and undo it; returns the pages it moves on, and
    // sets images and imageHeight to the block images it set and the last one's height.
    int measureFigure(const tinyxml2::XMLElement &element, int imageLimit, int &images, int &imageHeight);
    int shrinkFigure(const tinyxml2::XMLElement &element, int natural, int low);
    bool measuring = false;
    const tinyxml2::XMLElement *figure = nullptr;   // the figure whose picture's height is limited
    // What laying out an element changes, saved before measuring and put back after.
    struct State {
      int currentPage, pageReturn, currentElementIndex, textNodeIndex, textNodeLength;
      bool nodeLeadingSpace, isNewLine, afterBreak, preStart, precedingWhiteSpace, imagePresentOnPage;
      bool doneParsing, reachedStop, breakPending, rightPageForced, previewStarted, previewFirstLetter;
      int preColumn, rightPageElement, rightPageOffset;
      const tinyxml2::XMLElement *firstLetterBlock;
      Style firstLetterStyle;
      FloatCapture floatCapture;
      std::vector<Style> styleHierarchy;
      std::vector<OpenElement> openElements;
      std::vector<int> listCounters;
      std::vector<TableColumns> tableColumns;
      std::vector<Book::BookMark> bookMarks;
      unsigned char *framebuffer;
      ContentParser content;
    };
    State save() const;
    void restore(const State &state);
    bool breakPending = false; // a block asked for a page break after it
    int currentPage = 0;
    int targetPage = 0;
    EpubParser *epub = nullptr;
    unsigned char *leftScreenBuffer;
    unsigned char *rightScreenBuffer;
    Encoding encoding = UTF8;



public:
    HtmlParser(const char *html, int length, const std::string &base_path, int page, EpubParser *epub, unsigned char *leftScreenBuffer=nullptr, unsigned char *rightScreenBuffer=nullptr);
    ~HtmlParser();

    const char *htmlRaw;
    bool parseInPlace = false; // the html is the parser's to overwrite, and is parsed without a copy
    int htmlLength;

    bool VisitEnter(const tinyxml2::XMLElement &element, const tinyxml2::XMLAttribute *firstAttribute);
    bool Visit(const tinyxml2::XMLText &text);
    // Lay out a text node, or a piece of a long one. Returns false once parsing is done.
    bool visitText(std::string_view text);
    // Buffers for text nodes, kept between them so they are rarely allocated.
    std::string textValue;
    std::vector<int> codePoints, decoded, expanded;
    bool VisitExit(const tinyxml2::XMLElement &element);
    void parse();
    Encoding detectEncoding(const char* html, size_t length);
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
    // Stop the walk when free memory runs low, as when the last page needed is laid out.
    bool outOfMemory();
    int pageReturn = 0;
    int currentElementIndex = 0;
    int textNodeIndex = -1;       // the text node being laid out, counting every one in the chapter
    int textNodeLength = 0;       // and its length in characters
    // Where the target spread's right page begins, as a text node and a character in it.
    // The element is -1 when there is no right page.
    int rightPageElement = -1;
    int rightPageOffset = 0;
    bool rightPageForced = false; // and whether it began at a forced break, keeping the space above it
    // A preview lays out one page as the target page, beginning at a text node and a
    // character in it and skipping the chapter before them. Set these before parse().
    int previewElement = -1;
    int previewOffset = 0;
    bool previewForcedBreak = false;
    bool previewStarted = false;
    int currentChapterIndex = 0; //the current chapter
    int currentChapterStartPageIndex = 0; //at what page does the chapter start
    bool indexingMode = false; //are we currently indexing a book
    // Stop laying out once a press waits, as background pagination gives way to the reader;
    // abandoned says it did, and the chapter's count is not to be used.
    bool abandonOnInput = false;
    bool abandoned = false;
    // Stop laying out at this text node, once its page is known; reachedStop says it was.
    int stopAtElement = -1;
    bool reachedStop = false;
    // While counting, where each page begins is added here; see Book::pageStarts.
    std::vector<Book::PageStart> *pageStarts = nullptr;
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
    const std::unordered_map<std::string, int> *tocAnchors = nullptr;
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
    bool keptTogether(const tinyxml2::XMLElement &element);
    // The book whose opening notice shows how far through the chapter layout has got; empty
    // when none does.
    std::string progressTitle;
    std::vector<Book::BookMark> bookMarks; //list of bookmarks for bookmark retention
    std::vector<Style> styleHierarchy; //the hierarchical list of styles
    std::vector<Book::cachedImage> cachedImages;
    ZipFile* zip = nullptr;
};
