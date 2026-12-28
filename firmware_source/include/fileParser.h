#pragma once
#include <stdlib.h>
#include <string>
#include <vector>
#include <memory>
#include "bookHandler.h"

class FileParser {
public:
    FileParser(const std::string& path);
    virtual ~FileParser() = default;;
    virtual bool load(Book *activeBook) = 0;
    // The book's whole title, given to piece as it is read from the book, without loading it
    // (Book::streamTitle); false where the format's title is not read again so.
    virtual bool streamTitle(const std::function<void(std::string_view)> &piece) { return false; }
    virtual bool renderPageToBuffers(int pageNumber, unsigned char *leftScreenBuffer, unsigned char *rightScreenBuffer, int pageCacheIndex=1) = 0;
    // While set, drawing a spread stops for a press waiting, returning false, as the
    // reader's prerendering of the spreads beside the one shown does.
    bool giveWayToInput = false;
    // load reads only what the library lists (title, authors, sort names, series): for the
    // catalog (BookHandler::catalogEntry), without the table of contents or the chapters
    // inflated onto the card.
    bool metadataOnly = false;
    virtual bool indexChapters() = 0;
    // Paginating in the background: beginIndexing gives every chapter an estimated page
    // count (or, for formats that paginate quickly, counts them all), then countChapter lays
    // out one chapter for its real count, shifting the position and bookmarks after it by
    // the difference. With abandonOnInput, a press waiting stops it, leaving the chapter's
    // estimate; it returns whether the chapter was counted.
    virtual void beginIndexing() { indexChapters(); }
    virtual bool countChapter(int chapter, bool abandonOnInput) { return true; }
    // Compile the next chapter not yet compiled (compiledChapter.h), from chapter on and then
    // from the book's start, giving way to a press; whether any remain.
    virtual bool compileAhead(int chapter) { return false; }
    // Whether countChapter records the chapter's pages' starts (Book::pageStarts), which the
    // reader lays chapters out for once all are counted. Formats that count all at once do
    // not, and nothing is left to do for them in the background.
    virtual bool recordsPageStarts() const { return false; }
    // Find the reading position's spread in its chapter, laying it out only as far as the
    // position, so the book opens before the chapter is counted (Book::locatedPage).
    virtual void locatePosition(int chapter) { countChapter(chapter, false); }
    // Draw the spread at pageNumber from chapter, its count still an estimate, when both its
    // pages are that chapter's (a spread beside the reading position): 1 when drawn, 0 when
    // the chapter must be counted first (it ended before, or the spread is not its), and -1
    // when a press waiting stopped it (giveWayToInput).
    // Draw every spread of a chapter with and without resuming partway, counting the spreads,
    // those resumed, and those that differ (the console's "resume check").
    virtual void checkResumes(int chapter, int &spreads, int &resumed, int &differ) { spreads = resumed = differ = 0; }
    virtual int renderInEstimatedChapter(int pageNumber, unsigned char *leftScreenBuffer, unsigned char *rightScreenBuffer,
                                         int pageCacheIndex, int chapter) { return 0; }
    // The part of the opening notice's bar (from, and how many percent wide) that the next
    // chapter laid out without giving way to a press fills, when the book's opening lays out
    // several.
    int progressFrom = 0, progressSpan = 100;

    virtual int getCurrentChapter(int currentPage) = 0;
    virtual int getCurrentPageInChapter(int currentPage) = 0;
    int getCurrentPageAbsolute(int chapter, int page);
    virtual bool blockPageOverlay();

    // Free what is kept only to save time, as memory runs short.
    virtual bool releaseCaches() { return false; }
    // Free everything kept for laying pages out, which is read again as it is needed, while
    // the book's view is closed (Reader::closeView): what stays is only the book's archive
    // and package.
    virtual void closeView() { releaseCaches(); }
    // Compile the chapter at path (a normalised path, Compiled::Needed's) with the view
    // closed; false if it could not be, and it is read from the book.
    virtual bool compileNeeded(const std::string &path) { return false; }
    virtual int getTOCLength() = 0;
    virtual int getChapterIndexFromTOCindex(int TOCitemIndex) = 0;
    virtual int getTocIndexFromChapterindex(int chapterIndex) = 0;
    virtual std::string getTOCItemTitle(int TOCitemIndex) = 0;
    // The book-wide page a table of contents entry begins on: its chapter's start, or, for an
    // entry naming an element in its chapter, the page it was found on while the chapter was
    // counted. With count, a chapter whose entries have not been looked for is counted first;
    // without, such an entry stands at its chapter's start. -1 for no such entry.
    virtual int tocEntryPage(int tocIndex, bool count)
    {
        int chapter = getChapterIndexFromTOCindex(tocIndex);
        return chapter < 0 ? -1 : getCurrentPageAbsolute(chapter, 0);
    }

    virtual std::string getCoverImagePath() = 0;
    virtual std::string getPath() = 0;

    std::vector <int> pageChapterIndex {0,0,0};
    std::vector <int> pageElementIndex {0,0,0};
    std::vector <bool> pageImagePresent {false,false,false};
    // The picture pixels each spread draws, to tell a picture page from a decoration.
    std::vector <long> pageImagePixels {0,0,0};
    // Where each spread's right page begins, as a text node of its chapter and a character
    // in that node. The element is -1 when the right page has no text.
    std::vector <int> pageRightElement {-1,-1,-1};
    std::vector <int> pageRightOffset {0,0,0};
    std::vector <bool> pageRightForced {false,false,false}; // the right page began at a forced break
    std::vector <int> pageRightBidi {0,0,0}; // and its bidirectional state (ContentParser::bidiState)
    std::vector <int> pageRightParagraph {-1,-1,-1}; // and the text node its paragraph began in
    std::vector <int> pageRightChapter {-1,-1,-1};   // and its chapter, when not the left page's

    // Lay out one page of a chapter into buffer with the current settings, beginning at a
    // text node and a character in it, in the bidirectional state there, its paragraph begun
    // in text node paragraph. Returns false when the parser cannot (plain text).
    virtual bool renderPreview(int chapter, int element, int offset, bool forced, int bidi, int paragraph, unsigned char *buffer) { return false; }

    // std::string &get_path();
    // std::string &get_title();
    // std::string &get_author();
    // uint8_t *get_item_contents(const std::string &item_href, size_t *size = nullptr);

    Book *activeBook;

private:
}; 

std::unique_ptr<FileParser> createFileParser(const std::string& path);