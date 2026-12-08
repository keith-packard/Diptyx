#include "bookHandler.h"
#include "notificationHandler.h"
#include "htmlParser.h"
#include "reader.h"
#include "cJSON.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_app_desc.h"
#include <string>
#include <map>
#include <set>
#include <unordered_map>
#include <algorithm>
#include "device.h"
#include "esp_log.h"

static const char *TAG = "Bookhandler";

RTC_NOINIT_ATTR char rtc_currently_parsing_book[MAX_BOOK_NAME] = {0};

bool checkValidFileExtension(const char *filename) {
    if (!filename || filename[0] == '.') {
        return false;   // reject hidden files
    }

    const char *ext = strrchr(filename, '.');
    return ext && (strcasecmp(ext, ".epub") == 0 || strcasecmp(ext, ".txt")==0 || strcasecmp(ext, ".cbz")==0);
}


bool rtc_isCurrentlyParsing(const std::string& bookPath)
{
    if (rtc_currently_parsing_book[0] == '\0') {
        return false;
    }
    return bookPath == std::string(rtc_currently_parsing_book);
}

void rtc_setCurrentlyParsing(const std::string& bookPath)
{
    std::strncpy(rtc_currently_parsing_book,
                 bookPath.c_str(),
                 MAX_BOOK_NAME - 1);
    rtc_currently_parsing_book[MAX_BOOK_NAME - 1] = '\0';
}

void rtc_clearCurrentlyParsing()
{
    rtc_currently_parsing_book[0] = '\0';
}

std::string rtc_getCurrentlyParsing()
{
    return std::string(rtc_currently_parsing_book);
}

// simple suffix check
static bool ends_with(const char *str, const char *suffix) {
    if (!str || !suffix) return false;
    size_t l1 = strlen(str);
    size_t l2 = strlen(suffix);
    if (l2 > l1) return false;
    return strcmp(str + l1 - l2, suffix) == 0;
}

// ensure the /bookStorage/books directory exists
static void ensureBooksDir() {
    const char *dirpath = "/littlefs/books";
    struct stat st;
    if (stat(dirpath, &st) != 0) {
        // doesn't exist -> try to create (recursive mkdir not required here since /bookStorage should exist)
        if (mkdir(dirpath, 0777) != 0) {
            ESP_LOGE(TAG, "mkdir(%s) failed: %s", dirpath, strerror(errno));
        } else {
            ESP_LOGI(TAG, "Created directory: %s", dirpath);
        }
    } else {
        if (!S_ISDIR(st.st_mode)) {
            ESP_LOGW(TAG, "%s exists but is not a directory", dirpath);
        } // else directory exists and is fine
    }
}

Book::Book(std::string path, std::string fileName, std::string title, std::string author, int totalPageCount)
{
    this->author = std::move(author);
    this->title = std::move(title);
    this->path = std::move(path);
    this->fileName = std::move(fileName);
    this->currentPage = 0;
    this->totalPageCount = totalPageCount;
    this->chapterCount = 0;
    this->chapterPageCounts.clear();
    // renderSettings default constructed
}

Book::Book(std::string path,
           std::string fileName,
           std::string title,
           std::string author,
           int totalPageCount,
           int chapterCount,
           const std::vector<int>& chapterPageCounts,
           const RenderSettings& renderSettings)
{
    this->path = std::move(path);
    this->fileName = std::move(fileName);
    this->title = std::move(title);
    this->author = std::move(author);
    this->totalPageCount = totalPageCount;
    this->chapterCount = chapterCount;
    this->chapterPageCounts = chapterPageCounts;
    this->currentPage = 0;
    this->renderSettings = renderSettings;
}

Book::Book(const Book& other)
{
    this->path = other.path;
    this->fileName = other.fileName;
    this->title = other.title;
    this->author = other.author;
    this->sortTitle = other.sortTitle;
    this->sortAuthor = other.sortAuthor;
    this->sortTitleRead = other.sortTitleRead;
    this->metadataVersion = other.metadataVersion;
    this->totalPageCount = other.totalPageCount;
    this->chapterCount = other.chapterCount;
    this->chapterPageCounts = other.chapterPageCounts;
    this->currentPage = other.currentPage;
    this->renderSettings = other.renderSettings;
    this->wordCount = other.wordCount;
    this->parseFingerprint = other.parseFingerprint;
    this->fileFingerprint = other.fileFingerprint;
}

Book::~Book()
{
    // nothing special; BookHandler will own/free Book pointers
}

Folder::Folder(std::string name)
{
    this->name = name;
}

void BookHandler::initFilesystem() {
    //mount the bookstorage filesystem. book metadata is stored here
    esp_vfs_littlefs_conf_t conf = {  
        .base_path = "/littlefs",
        .partition_label = "bookStorage",
        .format_if_mount_failed = true,
        .read_only = false,
    };
    esp_err_t ret = esp_vfs_littlefs_register(&conf);
    if (ret != ESP_OK) {
        if (ret == ESP_FAIL) {
            ESP_LOGE("FS", "Failed to mount or format filesystem");
        } else if (ret == ESP_ERR_NOT_FOUND) {
            ESP_LOGE("FS", "Failed to find LittleFS partition");
        } else {
            ESP_LOGE("FS", "Failed to init LittleFS (%s)", esp_err_to_name(ret));
        }
    } else {
        size_t total, used;
        esp_littlefs_info("bookStorage", &total, &used);
        ESP_LOGI("FS", "LittleFS mounted. Partition size: total: %d, used: %d", total, used);
    }
    ensureBooksDir();

    //mount the assets filesystem. System epubs are stored here
    esp_vfs_littlefs_conf_t conf_2 = {
        .base_path = "/assets",
        .partition_label = "assets",
        .format_if_mount_failed = true,
        .read_only = false,
    };
    
    esp_err_t ret_2 = esp_vfs_littlefs_register(&conf_2);

    if (ret_2 != ESP_OK) {
        ESP_LOGE("FS", "assets mount failed: %s", esp_err_to_name(ret_2));
    } else {
        ESP_LOGI("FS", "assets mounted");
    }
}

std::string Book::toJSON() const {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "path", path.c_str());
    cJSON_AddStringToObject(root, "fileName", fileName.c_str());
    cJSON_AddStringToObject(root, "title", title.c_str());
    if (sortTitleRead) cJSON_AddStringToObject(root, "sortTitle", sortTitle.c_str());
    if (sortTitleRead) cJSON_AddStringToObject(root, "sortAuthor", sortAuthor.c_str());
    if (metadataVersion) cJSON_AddNumberToObject(root, "metadataVersion", metadataVersion);
    cJSON_AddStringToObject(root, "author", author.c_str());
    cJSON_AddNumberToObject(root, "totalPageCount", totalPageCount);
    cJSON_AddNumberToObject(root, "chapterCount", chapterCount);
    cJSON_AddNumberToObject(root, "currentPageChapterIndex", currentPageChapterIndex);
    cJSON_AddNumberToObject(root, "currentPageElementIndex", currentPageElementIndex);
    cJSON_AddNumberToObject(root, "currentPage", currentPage);
    cJSON_AddNumberToObject(root, "badParse", badParse);
    if (!parseError.empty()) cJSON_AddStringToObject(root, "parseError", parseError.c_str());
    cJSON_AddStringToObject(root, "parseFingerprint", parseFingerprint.c_str());
    cJSON_AddStringToObject(root, "fileFingerprint", fileFingerprint.c_str());
    cJSON_AddNumberToObject(root, "favorite", favorite);
    cJSON_AddNumberToObject(root, "wordCount", wordCount);

    // chapters
    cJSON *chapters = cJSON_CreateArray();
    for (int v : chapterPageCounts) {
        cJSON_AddItemToArray(chapters, cJSON_CreateNumber(v));
    }
    cJSON_AddItemToObject(root, "chapterPageCounts", chapters);

    // bookmarks (as arrays [page, chapter, element])
    cJSON *bmArray = cJSON_CreateArray();
    for (const BookMark &bm : bookMarks) {
        cJSON *arr = cJSON_CreateArray();
        cJSON_AddItemToArray(arr, cJSON_CreateNumber(bm.pageIndex));
        cJSON_AddItemToArray(arr, cJSON_CreateNumber(bm.chapterIndex));
        cJSON_AddItemToArray(arr, cJSON_CreateNumber(bm.elementIndex));
        cJSON_AddItemToArray(bmArray, arr);
    }
    cJSON_AddItemToObject(root, "bookMarks", bmArray);

    // render settings
    cJSON *r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "fontSize", renderSettings.fontSize);
    cJSON_AddNumberToObject(r, "fontBold", renderSettings.fontBold);
    cJSON_AddNumberToObject(r, "spacingUnits", SPACING_UNITS);
    cJSON_AddNumberToObject(r, "marginsHorizontal", spacingToJSON(renderSettings.marginsHorizontal));
    cJSON_AddNumberToObject(r, "marginsVertical", spacingToJSON(renderSettings.marginsVertical));
    cJSON_AddNumberToObject(r, "fontPoints", renderSettings.fontPoints);
    cJSON_AddNumberToObject(r, "lineHeight", spacingToJSON(renderSettings.lineHeight));
    cJSON_AddNumberToObject(r, "paragraphSpace", spacingToJSON(renderSettings.paragraphSpacing));
    cJSON_AddNumberToObject(r, "paragraphIndent", spacingToJSON(renderSettings.paragraphIndent));
    cJSON_AddNumberToObject(r, "statusHeight", renderSettings.statusHeight);
    cJSON_AddNumberToObject(r, "layout", renderSettings.layout);
    cJSON_AddNumberToObject(r, "fontUsage", renderSettings.fontUsage);
    cJSON_AddNumberToObject(r, "hyphenation", renderSettings.hyphenation);
    cJSON_AddStringToObject(r, "fontName", renderSettings.fontFamily.c_str());
    cJSON_AddItemToObject(root, "renderSettings", r);

    // cached images
    cJSON *imgArray = cJSON_CreateArray();
    for (const cachedImage &img : cachedImages) {
        cJSON *obj = cJSON_CreateObject();
        cJSON_AddStringToObject(obj, "filePath", img.filePath.c_str());
        cJSON_AddNumberToObject(obj, "width", img.width);
        cJSON_AddNumberToObject(obj, "height", img.height);
        cJSON_AddItemToArray(imgArray, obj);
    }
    cJSON_AddItemToObject(root, "cachedImages", imgArray);

    // finalize
    char *jsonStr = cJSON_PrintUnformatted(root);
    std::string result = jsonStr ? std::string(jsonStr) : "{}";
    if (jsonStr) cJSON_free(jsonStr);
    cJSON_Delete(root);
    return result;
}


Book *Book::fromJSON(const std::string &json) {
    cJSON *root = cJSON_Parse(json.c_str());
    if (!root) return nullptr;

    cJSON *jpath = cJSON_GetObjectItem(root, "path");
    cJSON *jfileName = cJSON_GetObjectItem(root, "fileName");
    cJSON *jtitle = cJSON_GetObjectItem(root, "title");
    cJSON *jauthor = cJSON_GetObjectItem(root, "author");
    cJSON *jpages = cJSON_GetObjectItem(root, "totalPageCount");
    

    if (!cJSON_IsString(jpath) || !cJSON_IsString(jtitle) || !cJSON_IsString(jauthor) || !cJSON_IsNumber(jpages)) {
        cJSON_Delete(root);
        return nullptr;
    }

    Book *book;
    if(cJSON_IsString(jfileName)) book = new Book(jpath->valuestring, jfileName->valuestring,jtitle->valuestring, jauthor->valuestring, jpages->valueint);
    else book = new Book(jpath->valuestring, jpath->valuestring,jtitle->valuestring, jauthor->valuestring, jpages->valueint);
    
    cJSON *jchapterCount = cJSON_GetObjectItem(root, "chapterCount");
    cJSON *jchapterPages = cJSON_GetObjectItem(root, "chapterPageCounts");
    cJSON *jread = cJSON_GetObjectItem(root, "currentPage");
    cJSON *jreadChapter = cJSON_GetObjectItem(root, "currentPageChapterIndex");
    cJSON *jreadElement = cJSON_GetObjectItem(root, "currentPageElementIndex");
    cJSON *jrender = cJSON_GetObjectItem(root, "renderSettings");
    cJSON *jbadParse = cJSON_GetObjectItem(root, "badParse");
    cJSON *jparseFingerprint = cJSON_GetObjectItem(root, "parseFingerprint");
    cJSON *jfileFingerprint = cJSON_GetObjectItem(root, "fileFingerprint");
    cJSON *jfavorite = cJSON_GetObjectItem(root, "favorite");
    cJSON *jbookMarks = cJSON_GetObjectItem(root, "bookMarks");
    cJSON *jcachedImages = cJSON_GetObjectItem(root, "cachedImages");
    cJSON *jwordCount = cJSON_GetObjectItem(root, "wordCount");
    cJSON *jsortTitle = cJSON_GetObjectItem(root, "sortTitle");
    cJSON *jsortAuthor = cJSON_GetObjectItem(root, "sortAuthor");
    if (cJSON_IsString(jsortTitle) && cJSON_IsString(jsortAuthor)) {
        book->sortTitle = jsortTitle->valuestring;
        book->sortAuthor = jsortAuthor->valuestring;
        book->sortTitleRead = true;
    }
    cJSON *jmetadataVersion = cJSON_GetObjectItem(root, "metadataVersion");
    book->metadataVersion = cJSON_IsNumber(jmetadataVersion) ? jmetadataVersion->valueint : 0;

    book->currentPageChapterIndex = cJSON_IsNumber(jreadChapter) ? jreadChapter->valueint : 0;
    book->currentPageElementIndex = cJSON_IsNumber(jreadElement) ? jreadElement->valueint : 0;
    book->chapterCount = cJSON_IsNumber(jchapterCount) ? jchapterCount->valueint : 0;
    book->currentPage = cJSON_IsNumber(jread) ? jread->valueint : 0;
    book->badParse = cJSON_IsNumber(jbadParse) ? jbadParse->valueint : false;
    cJSON *jparseError = cJSON_GetObjectItem(root, "parseError");
    book->parseError = cJSON_IsString(jparseError) ? jparseError->valuestring : "";
    book->parseFingerprint = cJSON_IsString(jparseFingerprint) ? jparseFingerprint->valuestring : "";
    book->fileFingerprint = cJSON_IsString(jfileFingerprint) ? jfileFingerprint->valuestring : "";
    book->favorite = cJSON_IsNumber(jfavorite) ? jfavorite->valueint : false;
    book->wordCount = cJSON_IsNumber(jwordCount) ? jwordCount->valueint : false;

    // chapterPageCounts
    if (jchapterPages && cJSON_IsArray(jchapterPages)) {
        int chapterLen = cJSON_GetArraySize(jchapterPages);
        for (int i = 0; i < chapterLen; ++i) {
            cJSON *item = cJSON_GetArrayItem(jchapterPages, i);
            book->chapterPageCounts.push_back(cJSON_IsNumber(item) ? item->valueint : 0);
        }
    }

    // bookmarks (supports both new array and old int formats)
    if (jbookMarks && cJSON_IsArray(jbookMarks)) {
        int bmLen = cJSON_GetArraySize(jbookMarks);
        for (int i = 0; i < bmLen; ++i) {
            cJSON *item = cJSON_GetArrayItem(jbookMarks, i);
            BookMark bm{};
            if (cJSON_IsArray(item)) {
                // new format [page, chapter, element]
                bm.pageIndex = cJSON_IsNumber(cJSON_GetArrayItem(item, 0)) ? cJSON_GetArrayItem(item, 0)->valueint : 0;
                bm.chapterIndex = cJSON_IsNumber(cJSON_GetArrayItem(item, 1)) ? cJSON_GetArrayItem(item, 1)->valueint : 0;
                bm.elementIndex = cJSON_IsNumber(cJSON_GetArrayItem(item, 2)) ? cJSON_GetArrayItem(item, 2)->valueint : 0;
            } else if (cJSON_IsNumber(item)) {
                // legacy integer format
                bm.pageIndex = item->valueint;
                bm.chapterIndex = 0;
                bm.elementIndex = 0;
            }
            book->bookMarks.push_back(bm);
        }
    }

    // cachedImages
    if (jcachedImages && cJSON_IsArray(jcachedImages)) {
        int imgLen = cJSON_GetArraySize(jcachedImages);
        for (int i = 0; i < imgLen; ++i) {
            cJSON *item = cJSON_GetArrayItem(jcachedImages, i);
            if (!cJSON_IsObject(item)) continue;

            cachedImage img{};

            cJSON *jp = cJSON_GetObjectItem(item, "filePath");
            cJSON *jw = cJSON_GetObjectItem(item, "width");
            cJSON *jh = cJSON_GetObjectItem(item, "height");

            if (cJSON_IsString(jp)) img.filePath = jp->valuestring;
            if (cJSON_IsNumber(jw)) img.width = jw->valueint;
            if (cJSON_IsNumber(jh)) img.height = jh->valueint;

            book->cachedImages.push_back(img);
        }
    }

    // renderSettings
    if (jrender && cJSON_IsObject(jrender)) {
        cJSON *jf = cJSON_GetObjectItem(jrender, "fontSize");
        cJSON *jb = cJSON_GetObjectItem(jrender, "fontBold");
        cJSON *su = cJSON_GetObjectItem(jrender, "spacingUnits");
        bool spacing = cJSON_IsNumber(su) && su->valueint == SPACING_UNITS; // else older units: repaginate
        cJSON *mh = cJSON_GetObjectItem(jrender, "marginsHorizontal");
        cJSON *mv = cJSON_GetObjectItem(jrender, "marginsVertical");
        cJSON *ls = cJSON_GetObjectItem(jrender, "lineHeight");
        cJSON *ps = cJSON_GetObjectItem(jrender, "paragraphSpace");
        cJSON *pi = cJSON_GetObjectItem(jrender, "paragraphIndent");
        cJSON *sh = cJSON_GetObjectItem(jrender, "statusHeight");
        cJSON *jl = cJSON_GetObjectItem(jrender, "layout");
        cJSON *ju = cJSON_GetObjectItem(jrender, "fontUsage");
        cJSON *jh = cJSON_GetObjectItem(jrender, "hyphenation");
        cJSON *fp = cJSON_GetObjectItem(jrender, "fontPoints");
        cJSON *fn = cJSON_GetObjectItem(jrender, "fontName");
        if (cJSON_IsNumber(jf)) book->renderSettings.fontSize = jf->valueint;
        if (cJSON_IsNumber(jb)) book->renderSettings.fontBold = jb->valueint;
        if (spacing && cJSON_IsNumber(mh)) book->renderSettings.marginsHorizontal = spacingFromJSON(mh->valuedouble);
        if (spacing && cJSON_IsNumber(mv)) book->renderSettings.marginsVertical = spacingFromJSON(mv->valuedouble);
        if (spacing && cJSON_IsNumber(ls)) book->renderSettings.lineHeight = spacingFromJSON(ls->valuedouble);
        if (spacing && cJSON_IsNumber(ps)) book->renderSettings.paragraphSpacing = spacingFromJSON(ps->valuedouble);
        if (spacing && cJSON_IsNumber(pi)) book->renderSettings.paragraphIndent = spacingFromJSON(pi->valuedouble);
        if (cJSON_IsNumber(sh)) book->renderSettings.statusHeight = sh->valueint;
        if (cJSON_IsNumber(jl)) book->renderSettings.layout = jl->valueint;
        if (cJSON_IsNumber(ju)) book->renderSettings.fontUsage = ju->valueint;
        if (cJSON_IsNumber(jh)) book->renderSettings.hyphenation = jh->valueint;
        if (cJSON_IsNumber(fp)) book->renderSettings.fontPoints = fp->valueint;
        if (cJSON_IsString(fn)) book->renderSettings.fontFamily = fn->valuestring;
    }

    cJSON_Delete(root);
    return book;
}



bool Book::matchesRenderSettings(const RenderSettings &current) const {
    return renderSettings.fontSize == current.fontSize &&
           renderSettings.fontBold == current.fontBold &&
           renderSettings.marginsHorizontal == current.marginsHorizontal &&
           renderSettings.marginsVertical == current.marginsVertical &&
           renderSettings.lineHeight == current.lineHeight &&
           renderSettings.paragraphSpacing == current.paragraphSpacing &&
           renderSettings.paragraphIndent == current.paragraphIndent &&
           renderSettings.statusHeight == current.statusHeight &&
           renderSettings.layout == current.layout &&
           renderSettings.fontUsage == current.fontUsage &&
           renderSettings.hyphenation == current.hyphenation &&
           renderSettings.fontPoints == current.fontPoints &&
           renderSettings.fontFamily == current.fontFamily;
}

Book::RenderSettings Book::getCurrentRenderSettings() {
    Device &dev = Device::getInstance();
    RenderSettings currentRS {
            dev.renderSettings.fontSize,
            dev.renderSettings.fontBold,
            dev.renderSettings.marginsHorizontal,
            dev.renderSettings.marginsVertical,
            dev.renderer->fontHandler.families[dev.renderSettings.fontFamily].name,
            dev.renderSettings.fontPoints,
            dev.renderSettings.lineHeight,
            dev.renderSettings.paragraphSpacing,
            dev.renderSettings.paragraphIndent,
            dev.renderer->statusHeight(),
            LAYOUT_VERSION,
            dev.renderSettings.fontUsage,
            dev.renderSettings.hyphenation,
        };
    return currentRS;
}

BookHandler::BookHandler()
{
    initFilesystem();
}

BookHandler::~BookHandler()
{
    // free all owned Book pointers
    for (auto &kv : indexedBooks) {
        delete kv.second;
    }
    indexedBooks.clear();
    // bookList contains pointers owned above, so clear it (no double delete)
    bookList.clear();
    authorList.clear();
}



static const char *bookDataPath()
{
    return Device::getInstance().deviceSettings.storeDataOnSD ? "/sdcard/book_data" : "/littlefs/books";
}

#define INDEX_NAME "library.idx"
#define JOURNAL_NAME "library.log"
#define POSITION_NAME "position"
#define INDEX_MAGIC "DIPTYX-LIBRARY 1"

// The index starts with a line naming its format and the firmware that wrote it, by its
// ELF SHA-256 prefix. Each book's JSON record follows, after a line holding its length.
bool BookHandler::loadIndex()
{
    std::string path = std::string(bookDataPath()) + "/" INDEX_NAME;
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return false;
    char firmware[9];
    esp_app_get_elf_sha256(firmware, sizeof(firmware));
    std::string header = std::string(INDEX_MAGIC " ") + firmware + "\n";
    char line[64];
    if (!fgets(line, sizeof line, f) || header != line) {
        fclose(f);
        ESP_LOGI(TAG, "Library index missing, damaged, or from other firmware: reading each book");
        return false;
    }
    // A record at a time, in one buffer reused for each. Reading the whole index at once
    // took a buffer the size of the file (1.8 MB for 670 books), and the books' records,
    // which live as long as the library, were allocated past it; freeing it then left them
    // stranded in the middle of PSRAM, halving the largest block a picture could have.
    std::map<std::string, Book*> books;
    std::string record;
    bool ok = true;
    while (fgets(line, sizeof line, f)) {
        unsigned long length = strtoul(line, nullptr, 10);
        if (!length || !strchr(line, '\n')) { ok = false; break; }
        record.resize(length);
        if (fread(&record[0], 1, length, f) != length || fgetc(f) != '\n') { ok = false; break; }
        Book *book = Book::fromJSON(record);
        if (!book) { ok = false; break; }
        books[book->path] = book;
    }
    fclose(f);
    if (!ok) {
        ESP_LOGW(TAG, "Library index damaged: reading each book");
        for (auto &kv : books) delete kv.second;
        return false;
    }

    // Books saved or deleted since the index was written are read again from their own
    // files, or dropped if their files are gone.
    int journaled = 0;
    std::string journalPath = std::string(bookDataPath()) + "/" JOURNAL_NAME;
    if (FILE *j = fopen(journalPath.c_str(), "r")) {
        std::set<std::string> names;
        char line[512];
        while (fgets(line, sizeof line, j)) {
            std::string name(line);
            while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) name.pop_back();
            if (!name.empty()) names.insert(name);
        }
        fclose(j);
        for (const auto &name : names) {
            for (auto it = books.begin(); it != books.end();)
                if (it->second->fileName == name) { delete it->second; it = books.erase(it); }
                else ++it;
            std::string file = std::string(bookDataPath()) + "/" + name + ".json";
            if (FILE *f = fopen(file.c_str(), "r")) {
                fseek(f, 0, SEEK_END);
                long length = ftell(f);
                fseek(f, 0, SEEK_SET);
                std::string json(length > 0 ? length : 0, '\0');
                bool got = length > 0 && fread(&json[0], 1, length, f) == (size_t)length;
                fclose(f);
                Book *book = got ? Book::fromJSON(json) : nullptr;
                if (book) books[book->path] = book;
            }
            journaled++;
        }
    }
    indexedBooks.swap(books);
    indexCurrent = journaled == 0;
    indexMayExist = true;
    ESP_LOGI(TAG, "Loaded %d books from the library index, %d of them again from their files", (int)indexedBooks.size(), journaled);
    return true;
}

// Note in the journal a book file about to be saved or deleted, while an index may be on
// disk.
void BookHandler::journal(const std::string &fileName)
{
    indexCurrent = false;
    if (!indexMayExist) return;
    std::string path = std::string(bookDataPath()) + "/" JOURNAL_NAME;
    FILE *j = fopen(path.c_str(), "a");
    if (!j || fprintf(j, "%s\n", fileName.c_str()) < 0) {
        // Without the note, the index might be believed over the book file, so drop it.
        if (j) fclose(j);
        invalidateIndex();
        return;
    }
    fclose(j);
}

// The index is written to a temporary file, then renamed, so a power cut leaves either the
// old index or none.
void BookHandler::writeIndex()
{
    if (indexCurrent) return;
    std::string base = bookDataPath();
    std::string path = base + "/" INDEX_NAME, temp = base + "/library.tmp";
    FILE *f = fopen(temp.c_str(), "w");
    if (!f) {
        ESP_LOGE(TAG, "Failed to write the library index");
        return;
    }
    char firmware[9];
    esp_app_get_elf_sha256(firmware, sizeof(firmware));
    bool ok = fprintf(f, INDEX_MAGIC " %s\n", firmware) > 0;
    for (auto &kv : indexedBooks) {
        std::string json = kv.second->toJSON();
        ok = ok && fprintf(f, "%u\n", (unsigned)json.size()) > 0 &&
             fwrite(json.data(), 1, json.size(), f) == json.size() && fputc('\n', f) != EOF;
    }
    ok = fclose(f) == 0 && ok;
    unlink(path.c_str());
    if (!ok || rename(temp.c_str(), path.c_str()) != 0) {
        ESP_LOGE(TAG, "Failed to write the library index");
        unlink(temp.c_str());
        unlink((base + "/" JOURNAL_NAME).c_str());
        indexMayExist = false;
        return;
    }
    unlink((base + "/" JOURNAL_NAME).c_str());
    indexCurrent = true;
    indexMayExist = true;
    ESP_LOGI(TAG, "Wrote the library index: %d books", (int)indexedBooks.size());
}

// The book files changed, or may change (on the computer, during file transfer), so delete
// the index and journal in both places book data can be kept.
void BookHandler::invalidateIndex()
{
    indexCurrent = false;
    if (!indexMayExist) return;
    unlink("/sdcard/book_data/" INDEX_NAME);
    unlink("/littlefs/books/" INDEX_NAME);
    unlink("/sdcard/book_data/" JOURNAL_NAME);
    unlink("/littlefs/books/" JOURNAL_NAME);
    indexMayExist = false;
}

void BookHandler::loadBooks()
{
    // Free existing books
    for (auto &kv : indexedBooks) {
        delete kv.second;
    }
    indexedBooks.clear();
    if (loadIndex()) return;
    indexCurrent = false;

    bool loadFromSD = Device::getInstance().deviceSettings.storeDataOnSD;
    const char *basePath = loadFromSD ? "/sdcard/book_data" : "/littlefs/books";

    DIR *dir = opendir(basePath);
    if (!dir) {
        ESP_LOGW(TAG, "No book storage directory found: %s", basePath);
        return;
    }

    // Reading the cached books advances the boot splash's progress from 10 to 50 percent.
    int total = 0, done = 0;
    for (struct dirent *e; (e = readdir(dir)) != nullptr;) total++;
    rewinddir(dir);
    NotificationHandler *notices = Device::getInstance().notificationHandler;

    struct dirent *entry;
    while ((entry = readdir(dir)) != nullptr) {
        if (notices) notices->drawSplashProgress(10 + 40 * done++ / std::max(1, total));
        if (entry->d_type == DT_DIR) continue;

        std::string filename(entry->d_name);
        if (!ends_with(filename.c_str(), ".json")) continue;

        std::string fullPath = std::string(basePath) + "/" + filename;

        FILE *f = fopen(fullPath.c_str(), "r");
        if (!f) {
            ESP_LOGW(TAG, "Failed to open %s", fullPath.c_str());
            continue;
        }

        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);

        if (size <= 0) {
            fclose(f);
            continue;
        }

        std::vector<char> buffer(size + 1);
        fread(buffer.data(), 1, size, f);
        fclose(f);
        buffer[size] = '\0';

        Book *book = Book::fromJSON(buffer.data());
        if (book) {
            indexedBooks[book->path] = book;
        } else {
            ESP_LOGW(TAG, "Invalid book JSON: %s", fullPath.c_str());
        }
    }

    closedir(dir);

    ESP_LOGI(
        TAG,
        "Loaded %d books from %s",
        indexedBooks.size(),
        loadFromSD ? "SD card" : "flash"
    );
}


// save this->indexedBooks to NVS
// The position file is one record of POSITION_SIZE bytes, rewritten in place. It is never
// truncated, so the file keeps its cluster, and only the record's sector and the directory
// entry's time are written.
#define POSITION_SIZE 512

void BookHandler::savePosition(const Book *book)
{
    if (!book) return;
    std::string path = std::string(bookDataPath()) + "/" POSITION_NAME;
    // The record holds the page, the chapter, and the text node the page begins at, then the
    // book's path, padded with spaces.
    char record[POSITION_SIZE];
    int length = snprintf(record, sizeof record, "%d %d %d\n%s\n", book->currentPage, book->currentPageChapterIndex,
                          book->currentPageElementIndex, book->path.c_str());
    if (length < 0 || length >= (int)sizeof record) return;
    memset(record + length, ' ', sizeof record - length);
    FILE *f = fopen(path.c_str(), "r+");
    if (!f) f = fopen(path.c_str(), "w"); // made once
    if (!f) {
        ESP_LOGE(TAG, "Failed to open %s for writing", path.c_str());
        return;
    }
    fwrite(record, 1, sizeof record, f);
    fclose(f);
    positionPath = book->path;
}

void BookHandler::restorePosition()
{
    std::string path = std::string(bookDataPath()) + "/" POSITION_NAME;
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return;
    int page, chapter, element;
    char bookPath[512];
    bool read = fscanf(f, "%d %d %d\n", &page, &chapter, &element) == 3 && fgets(bookPath, sizeof bookPath, f);
    fclose(f);
    if (!read) return;
    bookPath[strcspn(bookPath, "\n")] = 0;
    for (size_t end = strlen(bookPath); end > 0 && bookPath[end - 1] == ' '; end--) bookPath[end - 1] = 0;
    Book *book = findBookByPath(bookPath);
    if (!book || page < 0 || (book->totalPageCount > 0 && page >= book->totalPageCount)) return;
    ESP_LOGI(TAG, "Reading position %d (was %d) for %s", page, book->currentPage, bookPath);
    book->currentPage = page;
    book->currentPageChapterIndex = chapter;
    book->currentPageElementIndex = element;
    positionPath = book->path;
}

void BookHandler::saveBook(Book *book)
{
    if (!book) return;
    if (book->path == positionPath) savePosition(book); // so the position file is never behind

    const char *basePath = Device::getInstance().deviceSettings.storeDataOnSD ? "/sdcard/book_data" : "/littlefs/books";

    // Ensure directory exists
    struct stat st;
    if (stat(basePath, &st) != 0) {
        if (mkdir(basePath, 0777) != 0) {
            ESP_LOGE(TAG, "Failed to create directory: %s", basePath);
            return;
        }
    }

    std::string filename = std::string(basePath) + "/" + book->fileName + ".json";
    std::string jsonStr = book->toJSON();
    journal(book->fileName);

    FILE *f = fopen(filename.c_str(), "w");
    if (!f) {
        ESP_LOGE(TAG, "Failed to open %s for writing", filename.c_str());
        return;
    }

    size_t written = fwrite(jsonStr.c_str(), 1, jsonStr.size(), f);
    fclose(f);

    if (written != jsonStr.size()) {
        ESP_LOGE(TAG, "Short write when saving book metadata: %s", filename.c_str());
        return;
    }

    ESP_LOGI(
        TAG,
        "Saved book metadata (%s): %s",
        Device::getInstance().deviceSettings.storeDataOnSD ? "SD" : "FLASH",
        filename.c_str()
    );
}


void BookHandler::deleteBook(const std::string &bookPath)
{
    bool deleteFromSD = Device::getInstance().deviceSettings.storeDataOnSD;
    const char *basePath = deleteFromSD ? "/sdcard/book_data" : "/littlefs/books";

    std::string filename = std::string(basePath) + "/" + bookPath + ".json";

    journal(bookPath);
    if (remove(filename.c_str()) != 0) {
        ESP_LOGW(TAG, "Failed to delete book file: %s", filename.c_str());
    } else {
        ESP_LOGI(TAG, "Deleted book file: %s", filename.c_str());
    }

    auto it = indexedBooks.find(bookPath);
    if (it != indexedBooks.end()) {
        delete it->second;
        indexedBooks.erase(it);
    }
}

void BookHandler::transferDataToSD()
{
    invalidateIndex(); // the index stays behind; the next listing writes one where the data goes
    const char *flashPath = "/littlefs/books";
    const char *sdPath    = "/sdcard/book_data";

    // Ensure SD directory exists
    struct stat st;
    if (stat(sdPath, &st) != 0) {
        if (mkdir(sdPath, 0777) != 0) {
            ESP_LOGE(TAG, "Failed to create SD book_data directory");
            return;
        }
    }

    DIR *dir = opendir(flashPath);
    if (!dir) {
        ESP_LOGE(TAG, "Failed to open flash books directory");
        return;
    }

    struct dirent *entry;
    while ((entry = readdir(dir)) != nullptr) {
        if (entry->d_type == DT_DIR) continue;

        std::string filename(entry->d_name);
        if (!ends_with(filename.c_str(), ".json")) continue;

        std::string srcPath  = std::string(flashPath) + "/" + filename;
        std::string destPath = std::string(sdPath)    + "/" + filename;

        FILE *src = fopen(srcPath.c_str(), "r");
        if (!src) {
            ESP_LOGW(TAG, "Failed to open source file: %s", srcPath.c_str());
            continue;
        }

        FILE *dst = fopen(destPath.c_str(), "w");
        if (!dst) {
            ESP_LOGW(TAG, "Failed to open destination file: %s", destPath.c_str());
            fclose(src);
            continue;
        }

        char buffer[512];
        size_t bytes;
        while ((bytes = fread(buffer, 1, sizeof(buffer), src)) > 0) {
            fwrite(buffer, 1, bytes, dst);
        }

        fclose(src);
        fclose(dst);

        ESP_LOGI(TAG, "Transferred book metadata: %s", filename.c_str());
    }

    closedir(dir);

    ESP_LOGI(TAG, "Book data transfer from flash to SD completed");
}

void BookHandler::transferDataToFlash()
{
    invalidateIndex();
    const char *sdPath    = "/sdcard/book_data";
    const char *flashPath = "/littlefs/books";

    // Ensure flash directory exists
    struct stat st;
    if (stat(flashPath, &st) != 0) {
        if (mkdir(flashPath, 0777) != 0) {
            ESP_LOGE(TAG, "Failed to create flash books directory");
            return;
        }
    }

    DIR *dir = opendir(sdPath);
    if (!dir) {
        ESP_LOGE(TAG, "Failed to open SD book_data directory");
        return;
    }

    struct dirent *entry;
    while ((entry = readdir(dir)) != nullptr) {
        if (entry->d_type == DT_DIR) continue;

        std::string filename(entry->d_name);
        if (!ends_with(filename.c_str(), ".json")) continue;

        std::string srcPath  = std::string(sdPath)    + "/" + filename;
        std::string destPath = std::string(flashPath) + "/" + filename;

        FILE *src = fopen(srcPath.c_str(), "r");
        if (!src) {
            ESP_LOGW(TAG, "Failed to open source file: %s", srcPath.c_str());
            continue;
        }

        FILE *dst = fopen(destPath.c_str(), "w");
        if (!dst) {
            ESP_LOGW(TAG, "Failed to open destination file: %s", destPath.c_str());
            fclose(src);
            continue;
        }

        char buffer[512];
        size_t bytes;
        while ((bytes = fread(buffer, 1, sizeof(buffer), src)) > 0) {
            fwrite(buffer, 1, bytes, dst);
        }

        fclose(src);
        fclose(dst);

        ESP_LOGI(TAG, "Transferred book metadata: %s", filename.c_str());
    }

    closedir(dir);

    ESP_LOGI(TAG, "Book data transfer from SD to flash completed");
}


// A fingerprint of a book file: its size and modification time.
static std::string fileFingerprint(const std::string &path)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return "";
    return std::to_string((long long)st.st_size) + ":" + std::to_string((long long)st.st_mtime);
}

// A fingerprint of what parsing a book depended on: the firmware build, and the file's size
// and modification time.
static std::string parseFingerprint(const std::string &path)
{
    char firmware[9];
    esp_app_get_elf_sha256(firmware, sizeof(firmware));
    std::string file = fileFingerprint(path);
    return file.empty() ? std::string(firmware) : std::string(firmware) + ":" + file;
}

// Whether the parser fell back to the file path for a missing title, or to "unknown
// author". The metadata may be in a form a newer parser understands.
static bool incompleteMetadata(const Book *book)
{
    return book->title == book->path || book->author == "unknown author";
}

// Read a cached book's title and author again, keeping its reading position and
// bookmarks, and fingerprint the result if it is still incomplete.
static void refreshMetadata(Book *book, const std::string &path)
{
    if (rtc_isCurrentlyParsing(path))
    {
        // The previous refresh of this book crashed, so leave it until different firmware
        // or a new file changes its fingerprint.
        rtc_clearCurrentlyParsing();
    }
    else
    {
        rtc_setCurrentlyParsing(path);
        std::unique_ptr<FileParser> fileParser = createFileParser(path);
        Book fresh(path, book->fileName, "", "", 0, 0, std::vector<int>{}, book->renderSettings);
        if (fileParser && fileParser->load(&fresh))
        {
            book->title = fresh.title;
            book->author = fresh.author;
            book->sortTitle = fresh.sortTitle;
            book->sortAuthor = fresh.sortAuthor;
            book->sortTitleRead = fresh.sortTitleRead;
            book->metadataVersion = fresh.metadataVersion;
        }
        rtc_clearCurrentlyParsing();
    }
    book->parseFingerprint = incompleteMetadata(book) ? parseFingerprint(path) : "";
    book->fileFingerprint = fileFingerprint(path);
}

void BookHandler::listBooks(void)
{
    //if(authorList.empty()) authorList.emplace_back("Favorite books");
    const char *sdPath = "/sdcard";

    DIR *dir = opendir(sdPath);
    if (!dir) {
        ESP_LOGE(TAG, "Failed to open directory: %s", sdPath);
        return;
    }

    Device &dev = Device::getInstance();
    // if (dev.activeBookPath.empty()) dev.activeBookIndex = 0;

    // Step 1: Load all cached books from LittleFS
    loadBooks();  // fills indexedBooks with any JSON files found

    // Build current render settings snapshot
    Book::RenderSettings currentRS {
        dev.renderSettings.fontSize,
        dev.renderSettings.fontBold,
        dev.renderSettings.marginsHorizontal,
        dev.renderSettings.marginsVertical
    };

    // Step 2: Recursively scan /sdcard and process each EPUB
    std::vector<std::string> foundPaths;

    std::function<void(const std::string&)> scanDirectory;

    // A damaged filesystem can present a directory as its own descendant, so skip any
    // directory whose first cluster has been seen already.
    std::set<uint32_t> scannedClusters;

    scanDirectory = [&](const std::string& directoryPath)
    {
        uint32_t cluster = dev.sd ? dev.sd->directoryCluster(directoryPath) : 0;
        if (cluster && !scannedClusters.insert(cluster).second)
        {
            ESP_LOGE(TAG, "Not scanning %s: already scanned (cluster %lu); the filesystem may be damaged",
                     directoryPath.c_str(), cluster);
            return;
        }
        DIR* dir = opendir(directoryPath.c_str());

        if (dir == nullptr)
        {
            ESP_LOGE(TAG, "Failed to open directory: %s", directoryPath.c_str());
            return;
        }

        struct dirent* entry;

        while ((entry = readdir(dir)) != nullptr)
        {
            std::string entryName(entry->d_name);

            // Skip the current and parent directory entries
            if (entryName == "." || entryName == "..")
                continue;

            std::string fullPath = directoryPath + "/" + entryName;

            // Determine whether this entry is a directory
            bool isDirectory = (entry->d_type == DT_DIR);

            // DT_UNKNOWN can occur on filesystems that don't provide d_type.
            // Fall back to stat() to determine the entry type.
            if (entry->d_type == DT_UNKNOWN)
            {
                struct stat entryStat;

                if (stat(fullPath.c_str(), &entryStat) != 0)
                {
                    ESP_LOGW(TAG, "Failed to stat: %s", fullPath.c_str());
                    continue;
                }

                isDirectory = S_ISDIR(entryStat.st_mode);
            }

            if (isDirectory)
            {
                // Do not index these directories, at any depth: the fonts (and their
                // licenses), the books' records, and the hyphenation patterns, whose
                // licenses and index are plain text files and would be listed as books.
                if (entryName == "fonts" || entryName == "book_data" || entryName == "hyphenation")
                    continue;

                // Recursively scan subdirectories
                scanDirectory(fullPath);
                continue;
            }

            // Only index book files
            if (!checkValidFileExtension(entryName.c_str()))
                continue;

            // Store the full path and filename separately
            const std::string fileName = entryName;

            foundPaths.push_back(fullPath);
            // The scan advances the boot splash's progress from 50 percent, measured against
            // the number of cached books.
            if (dev.notificationHandler)
                dev.notificationHandler->drawSplashProgress(50 + 50 * (int)foundPaths.size() / std::max<int>(1, indexedBooks.size()));

            Book* book = nullptr;

            // Use the full path as the cache key to avoid filename collisions
            auto it = indexedBooks.find(fullPath);

            // A failure cached by a different firmware version, or for a different copy of
            // the file, gets another try.
            auto staleFailure = [&](const Book *cached) {
                return cached->badParse && cached->parseFingerprint != parseFingerprint(fullPath);
            };
            if (it != indexedBooks.end() && staleFailure(it->second))
            {
                ESP_LOGI(TAG, "Retrying earlier parse failure: %s", fullPath.c_str());
                delete it->second;
                indexedBooks.erase(it);
                it = indexedBooks.end();
            }

            if (it != indexedBooks.end())
            {
                // Cached book exists
                book = it->second;
                // A replaced file is read again, and paginated again when opened. Metadata
                // cached before files were fingerprinted is read again, once.
                std::string file = fileFingerprint(fullPath);
                if (book->fileFingerprint != file && !book->badParse)
                {
                    ESP_LOGI(TAG, "Refreshing metadata of a changed file: %s", fullPath.c_str());
                    if (!book->fileFingerprint.empty()) book->renderSettings.fontSize = -1;
                    refreshMetadata(book, fullPath);
                    saveBook(book);
                }
                // Incomplete metadata is read again under different firmware, and metadata
                // cached before sort titles were read is read again, once, as is a book
                // without a sort name read by earlier firmware.
                else if ((incompleteMetadata(book) && book->parseFingerprint != parseFingerprint(fullPath)) ||
                         (!book->sortTitleRead && !book->badParse) ||
                         ((book->sortAuthor.empty() || book->sortTitle.empty()) && !book->badParse &&
                          book->metadataVersion < Book::METADATA_VERSION))
                {
                    ESP_LOGI(TAG, "Refreshing incomplete metadata: %s", fullPath.c_str());
                    refreshMetadata(book, fullPath);
                    saveBook(book);
                }
                this->bookList.push_back(book);
            }
            else
            {
                for (auto it = indexedBooks.begin(); it != indexedBooks.end(); it++)
                {
                    if(fileName == it->second->fileName && !staleFailure(it->second))
                    {
                        book = it->second;
                        Book* newBook = new Book(*book);
                        newBook->path = fullPath;
                        this->bookList.push_back(newBook);
                        break;
                    }
                }
                if(book) continue;
                if(Device::getInstance().safeBoot) continue;

                if (rtc_isCurrentlyParsing(fullPath))
                {
                    // The previous attempt to parse this book crashed.
                    dev.notificationHandler->drawErrorNotification(fileName);

                    book = new Book(
                        fullPath,
                        fileName,
                        fileName,
                        "error during parsing",
                        0,
                        0,
                        std::vector<int>{},
                        currentRS
                    );

                    book->badParse = true;
                    book->parseFingerprint = parseFingerprint(fullPath);

                    this->bookList.push_back(book);
                    indexedBooks[fullPath] = book;

                    // Save immediately to LittleFS
                    saveBook(book);

                    rtc_clearCurrentlyParsing();
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
                else
                {
                    rtc_setCurrentlyParsing(fullPath);

                    std::unique_ptr<FileParser> fileParser =
                        createFileParser(fullPath);

                    ESP_LOGI(TAG, "Indexing new book: %s", fullPath.c_str());

                    vTaskDelay(pdMS_TO_TICKS(20));

                    book = new Book(
                        fullPath,
                        fileName,
                        "",
                        "",
                        0,
                        0,
                        std::vector<int>{},
                        currentRS
                    );

                    if (fileParser && fileParser->load(book))
                    {
                        // Show each book's indexing notice, except at boot, where the
                        // splash's progress bar stands for it.
                        if (!dev.notificationHandler->splashShown)
                            dev.notificationHandler->drawIndexingNotification(book->title);

                        // Force re-indexing when the book is opened
                        book->renderSettings.fontSize = -1;

                        if (incompleteMetadata(book))
                            book->parseFingerprint = parseFingerprint(fullPath);
                        book->fileFingerprint = fileFingerprint(fullPath);

                        this->bookList.push_back(book);
                        indexedBooks[fullPath] = book;

                        // Save immediately to LittleFS
                        saveBook(book);
                    }
                    else
                    {
                        // Parsing failed; retain the entry as malformed
                        dev.notificationHandler->drawErrorNotification(fileName, book->parseError);

                        book->title = fileName;
                        book->author = "error during parsing";
                        book->badParse = true;
                        book->parseFingerprint = parseFingerprint(fullPath);

                        this->bookList.push_back(book);
                        indexedBooks[fullPath] = book;

                        // Save immediately to LittleFS
                        saveBook(book);

                        vTaskDelay(pdMS_TO_TICKS(100));
                    }

                    rtc_clearCurrentlyParsing();
                }
            }

            // Initialize the active book path if necessary
            if (dev.activeBookPath.empty())
                dev.activeBookPath = fullPath;
        }

        closedir(dir);
    };

    // Start scanning from the SD card root
    scanDirectory(sdPath);



    // Step 3: Prune metadata for missing books (not found on SD card)
    const char* basePath =
        Device::getInstance().deviceSettings.storeDataOnSD
            ? "/sdcard/book_data"
            : "/littlefs/books";

    for (auto it = indexedBooks.begin(); it != indexedBooks.end();)
    {
        // The map key is now the full book path
        if (std::find(foundPaths.begin(), foundPaths.end(), it->first) == foundPaths.end())
        {
            Book* book = it->second;

            if (book->badParse)
            {
                // Metadata is still keyed by filename
                std::string metaFile =
                    std::string(basePath) + "/" + book->fileName + ".json";

                if (unlink(metaFile.c_str()) == 0)
                {
                    ESP_LOGI(TAG, "Pruned stale bad-parse metadata: %s", metaFile.c_str());
                }
                else
                {
                    ESP_LOGW(TAG, "Failed to remove stale bad-parse metadata: %s", metaFile.c_str());
                }
            }

            delete book;
            it = indexedBooks.erase(it);
            indexCurrent = false;
        }
        else
        {
            ++it;
        }
    }

    organize();
    writeIndex();
    restorePosition();

    // Step 5: Restore the active folder and book

    Book* activeBook = findBookByPath(dev.activeBookPath);

    // dev.activeFolder = nullptr;

    // if (activeBook != nullptr)
    // {
    //     dev.activeFolder = getParentFolder(activeBook);
    // }

    // If the active book or its group cannot be found,
    // leave activeFolder as nullptr.
}

// Group the books by author, by folder, and by the first letter of the title.
void BookHandler::organize()
{
    authorList.clear();
    folderList.clear();
    alphabeticList.clear();
    Folder parseErrorFolder("*Error during parsing");

    // Find an existing group or create a new one
    auto getOrCreateGroup = [](std::vector<Folder>& groups,
                           const std::string& name) -> Folder&
{
    for (auto& group : groups)
    {
        if (group.name == name)
            return group;
    }

    groups.emplace_back(name);
    return groups.back();
};

    // Organize books into all three lists
    for (Book* b : bookList)
    {
        if (b == nullptr)
            continue;

        if(b->badParse)
        {
            parseErrorFolder.bookList.push_back(b);
            continue;
        }

        // Group by author
        Folder &authorFolder = getOrCreateGroup(authorList, b->author);
        authorFolder.bookList.push_back(b);
        if (authorFolder.sortName.empty()) authorFolder.sortName = b->sortAuthor;

        // Group by parent folder, relative to /sdcard
        std::string folderName = "Root";
        const std::string root = "/sdcard/";
        const std::string& path = b->path;

        size_t lastSlash = path.find_last_of('/');

        if (lastSlash != std::string::npos)
        {
            std::string parentPath = path.substr(0, lastSlash);

            if (parentPath == "/sdcard")
            {
                folderName = "Root";
            }
            else if (parentPath.compare(0, root.size(), root) == 0)
            {
                folderName = parentPath.substr(root.size());
            }
            else
            {
                folderName = parentPath;
            }
        }

        getOrCreateGroup(folderList, folderName).bookList.push_back(b);

        // Group by the first letter of the title
        std::string letter = "#";

        if (!b->title.empty())
        {
            unsigned char firstChar =
                static_cast<unsigned char>(b->title[0]);

            if (std::isalpha(firstChar))
            {
                letter = std::string(
                    1, static_cast<char>(std::toupper(firstChar)));
            }
        }

        getOrCreateGroup(alphabeticList, letter).bookList.push_back(b);
    }
    if(parseErrorFolder.bookList.size()>0)
    {
        alphabeticList.push_back(parseErrorFolder);
        authorList.push_back(parseErrorFolder);
        folderList.push_back(parseErrorFolder);
    }

}

// A book file added or replaced while the device runs, as by the web server: read it as
// the listing at boot reads a new or changed file. Call organize() after the changes.
void BookHandler::addBook(const std::string &path)
{
    auto it = indexedBooks.find(path);
    if (it != indexedBooks.end())
    {
        Book *book = it->second;
        ESP_LOGI(TAG, "Refreshing metadata of a replaced file: %s", path.c_str());
        book->renderSettings.fontSize = -1;
        book->badParse = false;
        refreshMetadata(book, path);
        saveBook(book);
        return;
    }
    Device &dev = Device::getInstance();
    std::string fileName = path.substr(path.find_last_of('/') + 1);
    Book::RenderSettings currentRS {
        dev.renderSettings.fontSize,
        dev.renderSettings.fontBold,
        dev.renderSettings.marginsHorizontal,
        dev.renderSettings.marginsVertical
    };
    Book *book = new Book(path, fileName, "", "", 0, 0, std::vector<int>{}, currentRS);
    ESP_LOGI(TAG, "Indexing new book: %s", path.c_str());
    rtc_setCurrentlyParsing(path);
    std::unique_ptr<FileParser> fileParser = createFileParser(path);
    if (fileParser && fileParser->load(book))
    {
        book->renderSettings.fontSize = -1;
        if (incompleteMetadata(book)) book->parseFingerprint = parseFingerprint(path);
    }
    else
    {
        book->title = fileName;
        book->author = "error during parsing";
        book->badParse = true;
        book->parseFingerprint = parseFingerprint(path);
    }
    rtc_clearCurrentlyParsing();
    book->fileFingerprint = fileFingerprint(path);
    bookList.push_back(book);
    indexedBooks[path] = book;
    saveBook(book);
}

// A book file deleted while the device runs. Call organize() after the changes.
void BookHandler::removeBook(const std::string &path)
{
    auto it = indexedBooks.find(path);
    Book *indexed = it != indexedBooks.end() ? it->second : nullptr;
    for (auto b = bookList.begin(); b != bookList.end();)
    {
        if ((*b)->path != path) { ++b; continue; }
        if (*b != indexed) delete *b; // a copy of a book found elsewhere
        b = bookList.erase(b);
    }
    deleteBook(path);
}

Folder* BookHandler::getParentFolder(Book* book)
{
    if (book == nullptr)
        return nullptr;

    auto& device = Device::getInstance();

    std::vector<Folder>* groups = nullptr;

    switch (device.deviceSettings.bookSortingMethod)
    {
        case BookSortingMethod::Author:
            groups = &authorList;
            break;

        case BookSortingMethod::Folder:
            groups = &folderList;
            break;

        case BookSortingMethod::Alphabetical:
            groups = &alphabeticList;
            break;

        default:
            return nullptr;
    }

    for (auto& folder : *groups)
    {
        for (Book* candidate : folder.bookList)
        {
            if (candidate == book)
                return &folder;
        }
    }

    return nullptr;
}

Book* BookHandler::findBookByPath(std::string bookPath)
{
    auto it = indexedBooks.find(bookPath);

    if (it != indexedBooks.end())
        return it->second;

    return nullptr;
}



void BookHandler::refreshFavorites()
{
    // authorList[0].bookList.clear();
    // for (Book* b : bookList) {
    //     if(b->favorite)
    //     {
    //         authorList[0].bookList.push_back(b);
    //     }
    // }
}

void BookHandler::updateReadPage(const std::string &bookPath, int newPageCount) {
    auto it = indexedBooks.find(bookPath);
    if (it == indexedBooks.end()) return;

    Book *book = it->second;
    book->currentPage = newPageCount;

    saveBook(book); // only update this book's file
}

void BookHandler::reindexBook(Book *book) {
    if (!book) return;

    Reader reader;
    if (!reader.init(book, nullptr))
    {
        // The book cannot be read (it may have been listed by firmware that did not
        // notice why): remember that, rather than paginating it.
        book->badParse = true;
        book->parseFingerprint = parseFingerprint(book->path);
        saveBook(book);
        return;
    }
    reader.indexPages();
    book->renderSettings = book->getCurrentRenderSettings();

    saveBook(book); // only update this book's file
    ESP_LOGI(TAG, "Re-indexed and saved book: %s", book->title.c_str());
}

