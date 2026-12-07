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
    std::vector<std::vector<int>> tableColumns;
    std::vector<int> measureColumns(const tinyxml2::XMLElement &table, const Style &style);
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
    std::vector<Book::BookMark> bookMarks; //list of bookmarks for bookmark retention
    std::vector<Style> styleHierarchy; //the hierarchical list of styles
    std::vector<Book::cachedImage> cachedImages;
    ZipFile* zip = nullptr;
};
