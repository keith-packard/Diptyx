#pragma once
#include <string>
#include <list>
#include <vector>
#include <string.h>
#include "board.h"
#include "htmlParser.h"
#include <fileParser.h>
#include "bookHandler.h"
#include "bookMarkMenuHandler.h"
extern "C" {

// Display resolution
#define GLYPH_WIDTH 16
#define GLYPH_HEIGHT 16
}


class Reader {
public:
    Reader();
    ~Reader();

    enum class State {
        Reading,
        BookMarkMenu
    };

    // This returns false when the book cannot be loaded, which leaves the reader unusable.
    bool init(Book *book,Renderer* renderer);
    // Let go of the open book: its parser, with the chapters it keeps, the dithered
    // pictures, and the book's page data (BookHandler::release). Opening another book does
    // this; a book paginated first, by a reader of its own, needs that memory before then.
    void close();
    void indexPages(void);
    void countChaptersBefore(int chapter, bool locating);
    // Count the next chapter whose page count is still an estimate, nearest after the reading
    // position first, giving way to a press; returns whether any remain.
    bool paginateInBackground();
    bool paginateStep();
    // Compile the open book's next chapter not yet compiled, the reading position's first,
    // giving way to a press, with the book's view closed (closeView), which it leaves so;
    // returns whether any remain.
    bool compileAhead();
    // The book's view: what laying its pages out holds (its page data, the parser's caches,
    // its faces, its pictures), let go while the compiler runs, which then has the memory to
    // itself, and taken up again (openView) before anything reads the book's pages. What is
    // shown stays shown, and the reading position in memory. Its record is written only if
    // its pages or bookmarks changed since it was read. openView does nothing when the view
    // is open; every way into the reader's book opens it.
    void closeView();
    void openView();
    bool viewClosed() const { return closed; }
    // Run work that lays pages out, and a chapter it finds not yet compiled (Compiled::Needed)
    // compiled with the view closed, and the work run again; without PSRAM, so the compiler
    // never runs on top of a layout.
    template <typename F> auto withCompiled(F &&work) -> decltype(work());
    // Draw the spread offset pages from the reading position. Without PSRAM, its pictures not
    // yet in the picture cache are left out of its layout, converted once it is done, and the
    // spread laid out again (Image::Deferring).
    bool renderPages(unsigned char* leftPageFrameBuffer,unsigned char* rightPageFrameBuffer,int pageCacheIndex,int offset = 0);
    bool renderPagesOnce(unsigned char* leftPageFrameBuffer,unsigned char* rightPageFrameBuffer,int pageCacheIndex,int offset);
    std::string currentBookPath;
    std::string currentChapterPath;
    State state = State::Reading;

    bool imagePreviouslyPresent = false;
    bool pictureRefresh() const;
    bool needsPictureRefresh() const;
    // In gray, a full update arriving at large pictures as well as leaving them (console
    // "graypictures entry|exit").
    static inline bool grayPictureEntry = false;

    //int currentPage = 0;
    int currentChapter = 0;
    //std::vector<int> chapterPageCounts;
    //int chapterCount = 0;
    //int totalPages = 0;
    // int getCurrentPageAbsolute(int chapter, int page);
    // int getCurrentChapter(int page);
    // int getCurrentPageInChapter(int page);
    void nextChapter(void);
    // Open the start of a chapter, by its place in the book's spine.
    void openChapter(int chapter);
    void prevChapter(void);
    void turnPage(bool forward);
    // What the screen owes (see Device::deferDraws): the chapter and bookmark menu, the
    // spreads turned through since the one shown (turnsOwed, one a spread forward, minus one
    // back), or the spread at the reading position laid out afresh.
    enum class Owed { None, Menu, Turn, Open };
    Owed owed = Owed::None;
    int turnsOwed = 0;
    void drawOwed();
    void dropOwed();
    // Turns left undrawn: the spread shown is no longer the one before or after the reading
    // position's, so the next is laid out afresh.
    bool shownStale = false;
    // Draw what is owed now, before an action that draws over the spread shown or saves the
    // reading position.
    void settle();
    // While the panels still show the last turn, lay out the spread a turn owed comes to, so
    // only its update waits for them (the main loop, while they update).
    void prepareOwed();
    // Whether the spreads beside the one shown are laid out in the next and previous buffers.
    bool nextReady = false, previousReady = false;
    std::vector<int> chapterStops();
    int tocIndexAt(int page);
    bool prerender(int offset);
    int turnedFrom = -1;   // the page a page button's last press turned from
    // Show the spread at the reading position, laid out afresh.
    void openPage(void);
    // Draw the status line again, as for a change in its USB mark, into the spread shown and
    // those drawn ahead, updating only the right page's changed pixels.
    void refreshStatus();
    void middleButtonAction();
    // The in-book menu as front buttons alone work it (the X3's): whether its item has a list
    // (Contents, Go to), whether that list is open, opening or closing it, and closing the
    // menu, back to the page.
    bool bookMenuItemHasList() const;
    bool bookMenuListOpen() const;
    void setBookMenuListOpen(bool open);
    void closeBookMenu();
    void openBookSettings();
    // Lay out the current right page again with the current settings, from its first word.
    bool previewRightPage(unsigned char *buffer);
    void rightButtonAction();
    void leftButtonAction();
    void upButtonAction();
    void downButtonAction();
    void rightPageAction();
    void leftPageAction();

    void doWhileListening(std::function<void()> func);
private:
    bool closed = false;
    uint32_t recordHash = 0;     // the page data as last read or written (hashRecord)
    bool compiledAll = false;    // compileAhead found nothing more to compile in the book
    int compileFrom = 0;         // the chapter it starts from: the reading position's
    static uint32_t hashRecord(const Book &book);
    void compileNeeded(const std::string &path);
    void owe(Owed what);
    void showPage();
    void showNext();
    void showPrevious();
public:
    void addBookMark();
    bool checkBookMark();
    // Show the bookmark just added or removed: its dog-ear drawn, or the page drawn again
    // without it, so the text it covered comes back.
    void showBookMarkChange();
    int findCurrentBookMarkIndex();

    std::unique_ptr<FileParser> fileParser;
    Renderer* renderer = nullptr;
    BookMarkMenuHandler *bookMarkMenuHandler = nullptr;
    Book *book = nullptr;

    unsigned char* leftPageFrameBuffer;
    unsigned char* rightPageFrameBuffer;
    unsigned char* leftPageFrameBufferNext;
    unsigned char* rightPageFrameBufferNext;
    unsigned char* leftPageFrameBufferPrevious;
    unsigned char* rightPageFrameBufferPrevious;
    // The page of a spread that holds the battery and the bookmark: the right, or on a board
    // of one page, the page.
    static unsigned char *statusPage(unsigned char *left, unsigned char *right) { return BOARD_PAGES == 1 ? left : right; }
    unsigned char *shownStatusPage() const { return statusPage(leftPageFrameBuffer, rightPageFrameBuffer); }
    //unsigned char* activeFrameBuffer;
private:
};

int countBlackPixels(unsigned char* framebuffer);
inline uint8_t pop8(uint8_t v);