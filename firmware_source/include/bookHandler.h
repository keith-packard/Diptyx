#pragma once
#include <string>
#include <list>
#include <vector>
#include <string.h>
#include <dirent.h>
#include "esp_log.h"
#include "renderer.h"
#include <map>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <errno.h>
#include "esp_littlefs.h"


#define MAX_BOOK_NAME 128
extern RTC_NOINIT_ATTR char rtc_currently_parsing_book[MAX_BOOK_NAME];

enum class BookSortingMethod {
    Author,
    Folder,
    Alphabetical,
};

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
    };
    // The page layout's version. It is raised when the firmware lays books out differently,
    // so books are paginated again.
    static const int LAYOUT_VERSION = 15;

    struct BookMark {
        int pageIndex = 0;
        int chapterIndex = 0;
        int elementIndex = 0;
    };

    struct cachedImage {
        std::string filePath;
        int width = 0;
        int height = 0;
    };



    std::string path;
    std::string fileName;
    std::string title;
    std::string author;
    std::string sortTitle;      // the title as the book says it sorts, or empty
    std::string sortAuthor;     // the author as the book says it sorts, or empty
    bool sortTitleRead = false; // the metadata was read by firmware that looks for both
    // How the metadata was read, raised when the firmware reads sort names differently, so
    // that books without one are read again: 1 resolves the OPF namespace's prefix.
    int metadataVersion = 0;
    static const int METADATA_VERSION = 1;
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
    std::vector<int> chapterPageCounts;
    std::vector<BookMark> bookMarks;
    std::vector<cachedImage> cachedImages;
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
    std::string toJSON() const;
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

    void listBooks(void);
    void organize();
    void addBook(const std::string &path);
    void removeBook(const std::string &path);
    void updateReadPage(const std::string &bookPath, int newPageCount);

    void loadBooks(); // populate indexedBooks from memory
    void saveBook(Book *book); // write a book to memory
    void deleteBook(const std::string &bookPath); //delete book data from memory
    // The library index holds every cached book's record in one file beside the book files.
    // While it was written by this firmware, boot reads it in place of opening each file.
    // The book files stay authoritative: saving or deleting one first appends its name to a
    // journal, and boot reads the journal's books again from their own files. The index is
    // written again, and the journal emptied, only after the library is listed at boot,
    // never at shutdown.
    bool loadIndex();
    void writeIndex();
    void invalidateIndex();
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

    std::vector<Book*> bookList;

    std::vector<Folder> authorList;
    std::vector<Folder> folderList;
    std::vector<Folder> alphabeticList;

    std::map<std::string, Book*> indexedBooks;
private:
    bool indexCurrent = false; // the index on disk, without a journal, holds the cached books as they are
    bool indexMayExist = true; // an index may be on disk, for journal to note changes to and invalidateIndex to delete
};

