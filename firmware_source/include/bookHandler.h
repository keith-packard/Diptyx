#pragma once
#include <string>
#include <string_view>
#include <functional>
#include <list>
#include <memory>
#include <vector>
#include "allocation.h"
#include "bookArray.h"
#include <string.h>
#include <dirent.h>
#include "esp_log.h"
#include "board.h"
#include "catalog.h"
#include "renderer.h"
#include <map>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <errno.h>
#include "esp_littlefs.h"


#define MAX_BOOK_NAME 128
extern char rtc_currently_parsing_book[MAX_BOOK_NAME];   // in RTC memory, kept through resets

enum class BookSortingMethod {
    Author,
    Folder,
    Alphabetical,
};

// How the books of an author or a folder are listed: by title, its leading article aside; by
// when they were published, those without a date last; or by title, but with a series' books
// together where its name falls, in their order in it.
enum class BookOrder {
    Title,
    Date,
    Series,
};

// An open book's per-book arrays, held only while its view is open (BookHandler::complete
// and summarize), in the view's place (Memory::View): set among what lasts before the pools
// were capped, each read in again as the view opened landed where the last had left holes,
// and a few hundred bytes of them held each of five pages of the X3's eighteen.
template <typename T>
using ViewArray = std::vector<T, Memory::View<T>>;

class Book {
public:
    struct RenderSettings {
        int fontSize = 1;
        int fontBold = 0;
        int marginsHorizontal = 1;
        int marginsVertical = 1;
        std::string fontFamily = "";
        int fontPoints = 0;
        int lineHeight = 1 << 8;
        int paragraphSpacing = -1;
        int paragraphIndent = -1;
        int statusHeight = 0; // pixels below the text for the status line, which the book font's size sets
        int layout = 0;       // the LAYOUT_VERSION the book was paginated with
        int fontUsage = 1;    // the text set in the reader's font (FontHandler::Usage)
        int hyphenation = 0;  // the hyphenation setting (Hyphenate)
        int chapterStart = 0; // where chapters begin (ChapterStart)
    };
    // The page layout's version. It is raised when the firmware lays books out differently,
    // so books are paginated again. Without PSRAM it is one more: there books' style sheets
    // were cut short in memory, and are now kept whole on the card (StyleSheet::parseStream),
    // so the pages counted before no longer match: laid out from their old starts, the X3's
    // simulator's heap reached 1.6 MB.
    static const int LAYOUT_VERSION = BOARD_PSRAM ? 52 : 53;

    struct BookMark {
        int pageIndex = 0;
        int chapterIndex = 0;
        int elementIndex = 0;
    };

    std::string path;
    std::string fileName;
    std::string title;
    std::string author;
    std::string sortTitle;      // the title as the book says it sorts, or empty
    std::string sortAuthor;     // the author as the book says it sorts, or empty
    bool sortTitleRead = false; // the metadata was read by firmware that looks for both
    std::string series;         // the series the book belongs to, or empty
    float seriesIndex = 0;      // its place in the series
    bool seriesRead = false;    // the metadata was read by firmware that looks for a series
    std::string published;      // when it was published, YYYY, YYYY-MM, or YYYY-MM-DD; or empty
    // How the metadata was read, raised when the firmware reads it differently, so that books
    // read before are read again: 1 resolves the OPF namespace's prefix, 2 reads the date.
    int metadataVersion = 0;
    static const int METADATA_VERSION = 2;
    // A title is held to its first TITLE_HELD bytes, more than a notice or a line of the
    // library shows, ended by "…" where it was cut (heldTitle); the whole is the book's, read
    // again as it streams where it leaves the device (streamTitle). A test book's title of
    // 10,000 words, held in each copy a notice made, kept the X3 from opening it.
    static constexpr size_t TITLE_HELD = 512;
    static std::string heldTitle(std::string_view whole);
    // Whether a held title may have been cut: one cut is TITLE_HELD to TITLE_HELD + 3 bytes,
    // ending in "…"; a whole title like it is read again too, the same.
    static bool titleCut(const std::string &held);
    // The whole title of the book at path, given to piece as it is read from the book where
    // held was cut, else held itself.
    static void streamTitle(const std::string &path, const std::string &held,
                            const std::function<void(std::string_view)> &piece);
    static std::string wholeTitle(const std::string &path, const std::string &held);
    int totalPageCount = 0;
    int chapterCount = 0;
    int currentPage = 0;
    int currentPageElementIndex = 0;
    int currentPageChapterIndex = 0;
    bool badParse = false;
    // Why the book could not be read, for the notice shown when it is opened; empty when
    // the reader does not know.
    std::string parseError;
    // A fingerprint of what the parse depended on: the firmware build, and the file's size
    // and modification time. It is set when parsing fails or leaves the title or author
    // missing. If any of these change, the book is parsed again.
    std::string parseFingerprint;
    // The file's size and modification time when its metadata was last read. A changed file
    // has its title and author read again.
    std::string fileFingerprint;
    bool favorite = false;
    int wordCount = 0;
    // These four and tocPages grow with the book's chapters and its contents (bookArray.h).
    BookArray<int> chapterPageCounts;
    // Which chapters' page counts are estimates, made from their sizes when the book is
    // paginated, until each is laid out in the background (EpubParser::countChapter); empty
    // once every count is real. A record stores an estimate negated.
    BookArray<bool> chapterEstimated;
    bool pagesEstimated() const { return !chapterEstimated.empty(); }
    // The side each counted chapter began on when its layout depended on its pages' sides
    // (break-before: left or right, a page float for one side, its spine's page-spread): 0
    // left, 1 right; -1 when it did not, or is not counted. A chapter whose side changes as
    // the counts before it change is counted again. Empty when none did.
    BookArray<int> chapterSides;
    // The last page of each counted chapter whose layout deferred a page float from its last
    // page (float-defer: last), which laying it out needs before it ends; -1 otherwise. Empty
    // when none did.
    BookArray<int> chapterLastPages;
    // Where each page of each counted chapter begins: its first text node, the characters of
    // it on the page before, and whether a forced break began it. A page is drawn from its
    // start, rather than by laying out its chapter from the beginning. Saved with the book's
    // own record, not the library index; the first entry of each chapter stands for its start.
    // A page that begins otherwise than in text (an image, a rule, a forced break), or with
    // floats from the pages before still to place, is not usable: it is drawn by laying out
    // its chapter from the beginning.
    struct PageStart {
        int element = 0, offset = 0;
        bool forced = false;
        bool usable = false;
        bool firstLetter = false;   // a block's ::first-letter is still to be set
        bool leadingSpace = false;  // the text node began with a space joining it to the text before
        int bidi = 0;               // the bidirectional paragraph's state (ContentParser::bidiState)
        int paragraph = -1;         // the text node its paragraph began in (ContentParser::paragraphStart)
    };
    // Each chapter's pages' starts, the first of a chapter its own start. With PSRAM they are
    // held here. Without, the open book's are kept in a file on the card, read and written
    // through the stash (stash.h; StartsFile), as a chapter of a book in one file may have
    // thousands of pages, each start 20 bytes: what is held here then is only what a record
    // read before the file was attached, which attaching moves there.
    class StartsFile;
    class Starts {
    public:
        Starts();
        ~Starts();
        Starts(const Starts &other);
        Starts &operator=(const Starts &other);
        // The chapters that may have starts: past them, none.
        size_t chapters() const;
        size_t count(int chapter) const;
        bool empty(int chapter) const { return count(chapter) == 0; }
        // Page's start in chapter, page below count(chapter).
        PageStart at(int chapter, int page) const;
        void assign(int chapter, const PageStart *first, size_t n);
        void append(int chapter, const PageStart &start);
        void clear(int chapter);
        void clear();
        // What is held swapped; a file each keeps, what it is given moved into it.
        void swap(Starts &other);
        // Kept from now on in the book's file on the card, under key (StartsFile::keyFor), what
        // is held moved there (without PSRAM: the book being read). False if the file cannot be
        // had, the starts held as before.
        bool attach(const Book &book, uint32_t key);
        // Held again, the file closed and keeping them for the next opening.
        void detach();
        // What is kept in the file written there now, as the book's record or position is saved.
        void flush() const;
        // Kept in a file: every chapter's may be kept, as they cost no memory.
        bool kept() const { return file != nullptr; }
        // Kept in a file, a chapter counting goes into SCRATCH, and moves to its own chapter
        // (move) only once it is counted, so a count that does not finish leaves the starts
        // known before.
        static constexpr int SCRATCH = 5081;
        void move(int from, int to);
    private:
        void moveHeld();
        ViewArray<ViewArray<PageStart>> held;
        std::unique_ptr<StartsFile> file;
    };
    Starts pageStarts;
    // Where reading a chapter may resume partway through, rather than from its start, to lay
    // out a page from its start (HtmlParser::resuming): a block's start tag at offset in the
    // chapter's text, open at the start of page within the chapter (and so before every page
    // after it), with the text that reopens the elements open there (after the chapter's text
    // up to its body, at bodyOffset). Found as a chapter is counted, and as a page is laid out
    // from its start, at the pages' starts it passes on the way; a few a chapter, within a
    // fixed budget for the book (RESUME_BUDGET); not saved.
    struct Resume {
        int page = 0;
        long long offset = 0, bodyOffset = 0;
        std::string reopen;
    };
    std::vector<std::vector<Resume>> resumes;
    // Without PSRAM, a few, kept for the chapters nearest the reading position: about one
    // chapter's, the rest made again as their chapters are laid out.
    static constexpr size_t RESUME_BUDGET = BOARD_PSRAM ? 96 * 1024 : 4 * 1024;
    static constexpr size_t RESUMES_PER_CHAPTER = BOARD_PSRAM ? 32 : 8;
    // Keep a chapter's resume points, letting go of those of the chapters farthest from
    // nearChapter (the reading position's) to stay within the budget.
    void keepResumes(int chapter, std::vector<Resume> &&points, int nearChapter);
    // Add resume points found to a chapter's, keeping a few, evenly spread through it.
    void addResumes(int chapter, std::vector<Resume> &&found, int nearChapter);
    // The same with a copy of found, made in the current region (the points outlast the
    // chapter's arena, where they were found). They save only time, so when memory runs short
    // the chapter's points are let go, its spreads laid out from its start, and nothing thrown.
    void keepFoundResumes(int chapter, std::vector<Resume> &found, int nearChapter);
    // The page within its chapter of each entry of the table of contents, found while the
    // chapter is counted: -1 not yet looked for, -2 its element not found (its chapter's
    // start stands for it). Saved with the page starts, and made again with them.
    BookArray<int> tocPages;
    // A spread known to exist in a chapter not yet counted: where opening found the reading
    // position, laying out its chapter only that far. -1 when none. Not saved.
    int locatedPage = -1;
    // Whether the counts of the chapters before this one are all real, so the book-wide
    // number of a page in it is.
    bool pagesKnownBefore(int chapter) const;
    ViewArray<BookMark> bookMarks;
    // Read from the library index, which keeps only what the library shows: the page counts
    // and bookmarks are left out, to be read from the book's own record when they are needed
    // (BookHandler::complete).
    bool partial = false;
    RenderSettings renderSettings;

    Book(std::string path, std::string fileName, std::string title, std::string author, int totalPageCount);

    Book(std::string path,
         std::string fileName,
         std::string title,
         std::string author,
         int totalPageCount,
         int chapterCount,
         const std::vector<int>& chapterPageCounts,
         const RenderSettings& renderSettings);

    Book(const Book& other);

    ~Book();

    // serialization
    // The record; a summary leaves out what the library does not need, for the index.
    std::string toJSON(bool summary = false) const;
    static Book *fromJSON(const std::string &json);

    // compare render settings
    RenderSettings getCurrentRenderSettings();
    bool matchesRenderSettings(const RenderSettings &current) const;
};

class Folder {
    public:
        Folder(std::string name);
        std::vector<Book*> bookList;
        std::string name;
        std::string sortName; // how an author's folder sorts, from its books; empty sorts by name
};



class BookHandler {
public:
    BookHandler();
    ~BookHandler();

    void initFilesystem();

    // List the library: read the records (unless loaded, as by loadBooks already), scan the
    // card, and write the index (unless writeIndexNow is false, for writeIndex later).
    void listBooks(bool loaded = false, bool writeIndexNow = true);
    void organize();
    void addBook(const std::string &path);
    // The book at path, its file of size and time, as the library's catalog lists it
    // (catalog.h): from its record when the record is this file's, else read from the book,
    // as addBook reads it, its record written. Nothing of it is kept in memory.
    bool catalogEntry(const std::string &path, uint64_t size, time_t modified, Catalog::Book &entry);
    // A book's fields and keys in the catalog, all but its file's size and time.
    static void catalogFields(const Book &book, Catalog::Book &entry);
    // The line beneath a book's title in the library, where its author's menu already names
    // the author: its series and place in it, and the year it was published ("Lord Peter
    // Wimsey 5 · 1930"); empty if it gives neither.
    static std::string detail(const Book &book);
    // TEMPORARY, for testing: every book read for the catalog, its record neither read nor written.
    static bool catalogReadsBooks;
    void removeBook(const std::string &path);
    void updateReadPage(const std::string &bookPath, int newPageCount);

    void loadBooks(); // populate indexedBooks from memory
    void saveBook(Book *book); // write a book to memory
    // Save a book once what the press drew is on its way to the panels (saveOwed, from the
    // main loop), so the card's write does not hold the screen back.
    void saveLater(Book *book) { if (laterBook && laterBook != book) saveBook(laterBook); laterBook = book; }
    void saveOwed() { if (Book *book = laterBook) { laterBook = nullptr; saveBook(book); } }
    Book *laterBook = nullptr;
    void deleteBook(const std::string &bookPath); //delete book data from memory
    // The library index holds every cached book's record in one file beside the book files.
    // While it was written by this firmware, boot reads it in place of opening each file.
    // The book files stay authoritative: saving or deleting one first appends its name to a
    // journal, and boot reads the journal's books again from their own files. The index is
    // written again, and the journal emptied, only after the library is listed at boot,
    // never at shutdown.
    bool loadIndex();
    // Whether the index on disk can be read, of this version, so the library can be listed
    // from it quickly, and a book opened before it is listed.
    bool indexReady();
    // Read the rest of a book read from the index (see Book::partial) from its own record.
    void complete(Book *book);
    // The reverse, once another book opens: its record saved, the book keeps only what the
    // index holds, so the library does not hold every opened book's page starts, page
    // counts, and picture sizes (3 MB over 190 books on the device).
    void release(Book *book);
    // Drop what only a book's own record holds, keeping what the index holds: for a book
    // just read whole from its record, as the library is listed without an index (after
    // file transfer), which otherwise kept every book's page starts and counts (2.4 MB over
    // 677 books on the device).
    static void summarize(Book *book);
    // Without PSRAM the library is the card's catalog, and a book is read only to be opened:
    // every book held but keep (and the manual) is let go, its record saved, so a session's
    // books do not each stay, about 600 bytes apiece of the lasting pool (38 opened left
    // Bloodline's package no room).
    void forgetBooks(const Book *keep);
    // The book being read, its record read from its own file before the library is listed,
    // so a start can show its page first; the listing then takes it as the library's entry
    // for its path, rather than the index's, and leaves its position and file alone.
    // Null if its record cannot be read.
    Book *openBeforeListing(const std::string &path);
    Book *openedEarly = nullptr;
    bool quietListing = false; // listing under an open book: no notices drawn over it
    void writeIndex();
    void invalidateIndex();
    // "Check card and library", after the check: delete the index and have the next start, which the caller makes,
    // read every book's record from its file and every book's details from the book again
    // (keeping positions, bookmarks, and favorites), retrying books that could not be read.
    // The remedy for a library that looks wrong, and after running upstream's firmware,
    // which saves records without the journal.
    void refreshAtRestart();
    void journal(const std::string &fileName);
    // The open book's reading position is written to a small file beside the book data once
    // the reader is idle after a page turn, so a restart, a crash, or a lost battery costs
    // at most the last few pages. The book's own file is written only when the book is left.
    // Saving the book writes the position file too, so the position file is never behind.
    // Listing the library at boot applies it.
    void savePosition(const Book *book);
    void restorePosition();
    std::string positionPath; // the book the position file holds, or empty
    void transferDataToFlash(); //transfer all book data from sd to flash
    void transferDataToSD(); //transfer all book data from flash to sd
    void reindexBook(Book *book);
    void refreshFavorites();
    Folder* getParentFolder(Book* book);
    Book* findBookByPath(std::string bookPath);
    // The built-in manual, read in the reader as any book is, with a record of its own (its
    // place, page counts, and bookmarks) but no place in the library. Its record has a name
    // no book on the card has, and is discarded when the manual's file changes. Null if the
    // manual cannot be read.
    static constexpr const char *MANUAL_PATH = "/assets/userManual.epub";
    static constexpr const char *MANUAL_RECORD = ".diptyx-manual";
    Book *manualBook();
    Book *manual = nullptr;

    std::vector<Book*> bookList;

    std::vector<Folder> authorList;
    std::vector<Folder> folderList;
    std::vector<Folder> alphabeticList;

    std::map<std::string, Book*> indexedBooks;
    // Where the last listing's time went, for the console's "status".
    char listTimings[256] = "";   // room for every field at its widest
    char indexTimings[96] = "";
private:
    bool indexCurrent = false; // the index on disk, without a journal, holds the cached books as they are
    bool indexMayExist = true; // an index may be on disk, for journal to note changes to and invalidateIndex to delete
};

