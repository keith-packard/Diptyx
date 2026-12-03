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
        int lineSpacing = 0;
        int paragraphSpacing = 0;
        int paragraphIndent = -1;
        int statusHeight = 0; // pixels below the text for the status line, which the book font's size sets
    };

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
};



class BookHandler {
public:
    BookHandler();
    ~BookHandler();

    void initFilesystem();

    void listBooks(void);
    void updateReadPage(const std::string &bookPath, int newPageCount);

    void loadBooks(); // populate indexedBooks from memory
    void saveBook(Book *book); // write a book to memory
    void deleteBook(const std::string &bookPath); //delete book data from memory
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
};

