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
    CSSCache cssCache;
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
    bool visitText(const std::string &text);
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
    // A preview lays out one page as the target page, beginning at a text node and a
    // character in it and skipping the chapter before them. Set these before parse().
    int previewElement = -1;
    int previewOffset = 0;
    bool previewStarted = false;
    int currentChapterIndex = 0; //the current chapter
    int currentChapterStartPageIndex = 0; //at what page does the chapter start
    bool indexingMode = false; //are we currently indexing a book
    std::vector<Book::BookMark> bookMarks; //list of bookmarks for bookmark retention
    std::vector<Style> styleHierarchy; //the hierarchical list of styles
    std::vector<Book::cachedImage> cachedImages;
    ZipFile* zip = nullptr;
};
