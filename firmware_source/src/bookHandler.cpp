#include <cstring>
#include "allocation.h"
#include "bookHandler.h"
#include "bookRecord.h"
#include "translation.h"
#include "notificationHandler.h"
#include "htmlParser.h"
#include "reader.h"
#include "UIElements.h"
#include "libraryCatalog.h"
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

// Whether a folder's entry is itself a folder: from the entry where the C library says (as
// ESP-IDF's and glibc's do), else from the file (MinGW's dirent has no type, for the
// simulator's Windows build).
static bool directoryEntry(const char *folder, const struct dirent *entry)
{
#ifdef DT_DIR
    (void)folder;
    return entry->d_type == DT_DIR;
#else
    struct stat st;
    return stat((std::string(folder) + "/" + entry->d_name).c_str(), &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static const char *TAG = "Bookhandler";
// No book's record comes near this (they are a few KB); a length past it is damage, in the
// index or a record file, which is read as unreadable rather than allocated, as the index is
// read at boot, before the main loop could catch a failed allocation.
static const long MAX_RECORD_BYTES = 1024 * 1024;

RTC_NOINIT_ATTR char rtc_currently_parsing_book[MAX_BOOK_NAME] = {0};

bool checkValidFileExtension(const char *filename) {
    if (!filename || filename[0] == '.') {
        return false;   // reject hidden files
    }

    const char *ext = strrchr(filename, '.');
    return ext && (strcasecmp(ext, ".epub") == 0 || strcasecmp(ext, ".txt")==0 || strcasecmp(ext, ".cbz")==0);
}


// Set by refreshAtRestart for the next start's listing; kept in RTC memory through the restart.
static RTC_NOINIT_ATTR uint32_t refreshMagic;
#define REFRESH_MAGIC 0x52464c42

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

std::string Book::heldTitle(std::string_view whole)
{
    if (whole.size() <= TITLE_HELD + 3) return std::string(whole);
    // Cut before a character's first byte, so no character is cut.
    size_t keep = TITLE_HELD;
    while (keep > 0 && (static_cast<unsigned char>(whole[keep]) & 0xc0) == 0x80) keep--;
    return std::string(whole.substr(0, keep)) + "…";
}

bool Book::titleCut(const std::string &held)
{
    return held.size() >= TITLE_HELD && held.size() <= TITLE_HELD + 3 && held.compare(held.size() - 3, 3, "…") == 0;
}

void Book::streamTitle(const std::string &path, const std::string &held, const std::function<void(std::string_view)> &piece)
{
    if (titleCut(held)) {
        std::unique_ptr<FileParser> parser = createFileParser(path);
        if (parser && parser->streamTitle(piece)) return;
    }
    piece(held);
}

std::string Book::wholeTitle(const std::string &path, const std::string &held)
{
    if (!titleCut(held)) return held;
    std::string whole;
    streamTitle(path, held, [&](std::string_view part) { whole.append(part); });
    return whole;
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
    this->chapterPageCounts.assign(chapterPageCounts.begin(), chapterPageCounts.end());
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
    this->series = other.series;
    this->seriesIndex = other.seriesIndex;
    this->seriesRead = other.seriesRead;
    this->published = other.published;
    this->metadataVersion = other.metadataVersion;
    this->totalPageCount = other.totalPageCount;
    this->chapterCount = other.chapterCount;
    this->chapterPageCounts = other.chapterPageCounts;
    this->chapterEstimated = other.chapterEstimated;
    this->chapterSides = other.chapterSides;
    this->chapterLastPages = other.chapterLastPages;
    this->currentPage = other.currentPage;
    this->renderSettings = other.renderSettings;
    this->wordCount = other.wordCount;
    this->parseFingerprint = other.parseFingerprint;
    this->fileFingerprint = other.fileFingerprint;
    this->partial = other.partial;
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
    esp_vfs_littlefs_conf_t conf = {};
    conf.base_path = "/littlefs";
    conf.partition_label = "bookStorage";
    conf.format_if_mount_failed = true;
    conf.read_only = false;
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
        ESP_LOGI("FS", "LittleFS mounted. Partition size: total: %zu, used: %zu", total, used);
    }
    ensureBooksDir();

    //mount the assets filesystem. System epubs are stored here
    esp_vfs_littlefs_conf_t conf_2 = {};
    conf_2.base_path = "/assets";
    conf_2.partition_label = "assets";
    conf_2.format_if_mount_failed = true;
    conf_2.read_only = false;
    
    esp_err_t ret_2 = esp_vfs_littlefs_register(&conf_2);

    if (ret_2 != ESP_OK) {
        ESP_LOGE("FS", "assets mount failed: %s", esp_err_to_name(ret_2));
    } else {
        ESP_LOGI("FS", "assets mounted");
    }
}

std::string Book::toJSON(bool summary) const {
    cJSON *root = cJSON_CreateObject();
    if (summary) cJSON_AddTrueToObject(root, "partial");
    cJSON_AddStringToObject(root, "path", path.c_str());
    cJSON_AddStringToObject(root, "fileName", fileName.c_str());
    cJSON_AddStringToObject(root, "title", title.c_str());
    if (sortTitleRead) cJSON_AddStringToObject(root, "sortTitle", sortTitle.c_str());
    if (sortTitleRead) cJSON_AddStringToObject(root, "sortAuthor", sortAuthor.c_str());
    if (seriesRead) cJSON_AddStringToObject(root, "series", series.c_str());
    if (seriesRead && !series.empty()) cJSON_AddNumberToObject(root, "seriesIndex", seriesIndex);
    if (!published.empty()) cJSON_AddStringToObject(root, "published", published.c_str());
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

    // The page counts and bookmarks, which only the book's own record holds (see partial)
    if (!summary) {
        cJSON *chapters = cJSON_CreateArray();
        for (size_t i = 0; i < chapterPageCounts.size(); i++) {
            bool estimated = i < chapterEstimated.size() && chapterEstimated[i];
            cJSON_AddItemToArray(chapters, cJSON_CreateNumber(estimated ? -chapterPageCounts[i] : chapterPageCounts[i]));
        }
        cJSON_AddItemToObject(root, "chapterPageCounts", chapters);
        if (!chapterSides.empty()) {
            cJSON *sides = cJSON_CreateArray();
            for (int side : chapterSides) cJSON_AddItemToArray(sides, cJSON_CreateNumber(side));
            cJSON_AddItemToObject(root, "chapterSides", sides);
        }
        if (!chapterLastPages.empty()) {
            cJSON *lasts = cJSON_CreateArray();
            for (int last : chapterLastPages) cJSON_AddItemToArray(lasts, cJSON_CreateNumber(last));
            cJSON_AddItemToObject(root, "chapterLastPages", lasts);
        }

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

        // Where each page of each chapter laid out begins (pageStarts), so the book reopens
        // at its position, and the spread before, without laying the chapter out from its
        // start to find them: four numbers a page, the text node, the characters before the
        // page in it, the flags (PAGE_START_FLAGS), and how many text nodes before it its
        // bidirectional paragraph began (-1 for none). They belong to the page counts, and
        // go with them when the render settings or the layout change. Without PSRAM none are
        // written: as a tree of numbers, a long book's were tens of kilobytes at each save.
        if (BOARD_PSRAM && pageStarts.chapters()) {
            cJSON *chaptersStarts = cJSON_CreateArray();
            for (size_t c = 0; c < pageStarts.chapters(); c++) {
                cJSON *flat = cJSON_CreateArray();
                for (size_t p = 0; p < pageStarts.count((int)c); p++) {
                    const PageStart s = pageStarts.at((int)c, (int)p);
                    int flags = (s.forced ? 1 : 0) | (s.usable ? 2 : 0) | (s.firstLetter ? 4 : 0) | (s.leadingSpace ? 8 : 0) | s.bidi << 4;
                    cJSON_AddItemToArray(flat, cJSON_CreateNumber(s.element));
                    cJSON_AddItemToArray(flat, cJSON_CreateNumber(s.offset));
                    cJSON_AddItemToArray(flat, cJSON_CreateNumber(flags));
                    cJSON_AddItemToArray(flat, cJSON_CreateNumber(s.paragraph < 0 ? -1 : s.element - s.paragraph));
                }
                cJSON_AddItemToArray(chaptersStarts, flat);
            }
            cJSON_AddItemToObject(root, "pageStarts", chaptersStarts);
        }
        if (!tocPages.empty()) {
            cJSON *pages = cJSON_CreateArray();
            for (int page : tocPages) cJSON_AddItemToArray(pages, cJSON_CreateNumber(page));
            cJSON_AddItemToObject(root, "tocPages", pages);
        }
    }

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
    cJSON_AddNumberToObject(r, "chapterStart", renderSettings.chapterStart);
    cJSON_AddStringToObject(r, "fontName", renderSettings.fontFamily.c_str());
    cJSON_AddItemToObject(root, "renderSettings", r);


    // finalize
    char *jsonStr = cJSON_PrintUnformatted(root);
    std::string result = jsonStr ? std::string(jsonStr) : "{}";
    if (jsonStr) cJSON_free(jsonStr);
    cJSON_Delete(root);
    return result;
}


Book *Book::fromJSON(const std::string &json) {
    cJSON *root = cJSON_Parse(json.c_str());
    auto unwind_root = Memory::onUnwind([&] { if (root) cJSON_Delete(root); });
    if (!root) return nullptr;

    cJSON *jpath = cJSON_GetObjectItem(root, "path");
    cJSON *jfileName = cJSON_GetObjectItem(root, "fileName");
    cJSON *jtitle = cJSON_GetObjectItem(root, "title");
    cJSON *jauthor = cJSON_GetObjectItem(root, "author");
    cJSON *jpages = cJSON_GetObjectItem(root, "totalPageCount");
    

    if (!cJSON_IsString(jpath) || !cJSON_IsString(jtitle) || !cJSON_IsString(jauthor) || !cJSON_IsNumber(jpages)) {
        Memory::released(root, cJSON_Delete);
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
    cJSON *jpartial = cJSON_GetObjectItem(root, "partial");
    cJSON *jstarts = cJSON_GetObjectItem(root, "pageStarts");
    cJSON *jtocPages = cJSON_GetObjectItem(root, "tocPages");
    if (cJSON_IsArray(jtocPages)) {
        cJSON *item;
        cJSON_ArrayForEach(item, jtocPages) book->tocPages.push_back(cJSON_IsNumber(item) ? item->valueint : -1);
    }
    cJSON *jwordCount = cJSON_GetObjectItem(root, "wordCount");
    cJSON *jsortTitle = cJSON_GetObjectItem(root, "sortTitle");
    cJSON *jsortAuthor = cJSON_GetObjectItem(root, "sortAuthor");
    if (cJSON_IsString(jsortTitle) && cJSON_IsString(jsortAuthor)) {
        book->sortTitle = jsortTitle->valuestring;
        book->sortAuthor = jsortAuthor->valuestring;
        book->sortTitleRead = true;
    }
    cJSON *jseries = cJSON_GetObjectItem(root, "series");
    if (cJSON_IsString(jseries)) {
        book->series = jseries->valuestring;
        cJSON *jseriesIndex = cJSON_GetObjectItem(root, "seriesIndex");
        book->seriesIndex = cJSON_IsNumber(jseriesIndex) ? (float)jseriesIndex->valuedouble : 0;
        book->seriesRead = true;
    }
    cJSON *jpublished = cJSON_GetObjectItem(root, "published");
    if (cJSON_IsString(jpublished)) book->published = jpublished->valuestring;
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

    // The arrays are walked once each: cJSON_GetArrayItem(array, i) follows the list from its
    // head, so indexing made a book of many chapters or pictures cost the square of their
    // number, and the library's records took 10 s to read rather than 1.

    // chapterPageCounts
    if (jchapterPages && cJSON_IsArray(jchapterPages)) {
        cJSON *item;
        bool anyEstimated = false;
        cJSON_ArrayForEach(item, jchapterPages) {
            int count = cJSON_IsNumber(item) ? item->valueint : 0;
            book->chapterPageCounts.push_back(count < 0 ? -count : count);
            book->chapterEstimated.push_back(count < 0);
            anyEstimated |= count < 0;
        }
        if (!anyEstimated) book->chapterEstimated.clear();
    }
    cJSON *jsides = cJSON_GetObjectItem(root, "chapterSides");
    if (jsides && cJSON_IsArray(jsides)) {
        cJSON *item;
        cJSON_ArrayForEach(item, jsides) book->chapterSides.push_back(cJSON_IsNumber(item) ? item->valueint : -1);
    }
    cJSON *jlasts = cJSON_GetObjectItem(root, "chapterLastPages");
    if (jlasts && cJSON_IsArray(jlasts)) {
        cJSON *item;
        cJSON_ArrayForEach(item, jlasts) book->chapterLastPages.push_back(cJSON_IsNumber(item) ? item->valueint : -1);
    }

    // pageStarts, a chapter's starts in fours; kept only for a book whose chapters they fit,
    // and without PSRAM not at all (Book::toJSON writes none there).
    if (BOARD_PSRAM && cJSON_IsArray(jstarts) && cJSON_GetArraySize(jstarts) <= (int)book->chapterPageCounts.size()) {
        cJSON *chapter;
        int c = 0;
        cJSON_ArrayForEach(chapter, jstarts) {
            std::vector<PageStart> starts;
            int n = cJSON_IsArray(chapter) ? cJSON_GetArraySize(chapter) / 4 : 0;
            starts.reserve(n);
            cJSON *item = cJSON_IsArray(chapter) ? chapter->child : nullptr;
            for (int i = 0; i < n && item && item->next && item->next->next && item->next->next->next; i++) {
                PageStart s;
                s.element = item->valueint;
                s.offset = item->next->valueint;
                int flags = item->next->next->valueint;
                s.forced = flags & 1;
                s.usable = flags & 2;
                s.firstLetter = flags & 4;
                s.leadingSpace = flags & 8;
                s.bidi = (flags >> 4) & 15;
                int before = item->next->next->next->valueint;
                s.paragraph = before < 0 ? -1 : s.element - before;
                starts.push_back(s);
                item = item->next->next->next->next;
            }
            book->pageStarts.assign(c++, starts.data(), starts.size());
        }
    }

    // bookmarks (supports both new array and old int formats)
    if (jbookMarks && cJSON_IsArray(jbookMarks)) {
        cJSON *item;
        cJSON_ArrayForEach(item, jbookMarks) {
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

    book->partial = cJSON_IsTrue(jpartial);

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
        cJSON *jc = cJSON_GetObjectItem(jrender, "chapterStart");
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
        if (cJSON_IsNumber(jc)) book->renderSettings.chapterStart = jc->valueint;
        if (cJSON_IsNumber(fp)) book->renderSettings.fontPoints = fp->valueint;
        if (cJSON_IsString(fn)) book->renderSettings.fontFamily = fn->valuestring;
    }

    Memory::released(root, cJSON_Delete);
    return book;
}



bool Book::pagesKnownBefore(int chapter) const
{
    for (int i = 0; i < chapter && i < (int)chapterEstimated.size(); i++)
        if (chapterEstimated[i]) return false;
    return true;
}

void Book::keepResumes(int chapter, std::vector<Resume> &&points, int nearChapter)
{
    if (chapter < 0) return;
    if ((int)resumes.size() <= chapter) resumes.resize(chapter + 1);
    resumes[chapter] = std::move(points);
    auto bytes = [](const std::vector<Resume> &list) {
        size_t n = 0;
        for (const Resume &r : list) n += sizeof r + r.reopen.capacity();
        return n;
    };
    size_t total = 0;
    for (const auto &list : resumes) total += bytes(list);
    while (total > RESUME_BUDGET) {
        int farthest = -1;
        for (int c = 0; c < (int)resumes.size(); c++)
            if (c != chapter && !resumes[c].empty() &&
                (farthest < 0 || std::abs(c - nearChapter) > std::abs(farthest - nearChapter)))
                farthest = c;
        if (farthest < 0) {
            // This chapter's alone are over the budget: keep every other one until they fit.
            if (resumes[chapter].size() < 2) break;
            std::vector<Resume> half;
            for (size_t i = 0; i < resumes[chapter].size(); i += 2) half.push_back(std::move(resumes[chapter][i]));
            total -= bytes(resumes[chapter]);
            resumes[chapter] = std::move(half);
            total += bytes(resumes[chapter]);
            continue;
        }
        total -= bytes(resumes[farthest]);
        decltype(resumes)::value_type().swap(resumes[farthest]);
    }
}

void Book::addResumes(int chapter, std::vector<Resume> &&found, int nearChapter)
{
    if (chapter < 0 || found.empty()) return;
    std::vector<Resume> all;
    if (chapter < (int)resumes.size()) all = std::move(resumes[chapter]);
    for (Resume &r : found) all.push_back(std::move(r));
    std::sort(all.begin(), all.end(), [](const Resume &a, const Resume &b) { return a.offset < b.offset; });
    all.erase(std::unique(all.begin(), all.end(), [](const Resume &a, const Resume &b) { return a.offset == b.offset; }),
              all.end());
    if (all.size() > RESUMES_PER_CHAPTER) {
        std::vector<Resume> kept;
        size_t n = all.size(), want = RESUMES_PER_CHAPTER;
        for (size_t k = 0; k < want; k++) kept.push_back(std::move(all[(k * (n - 1) + (want - 1) / 2) / (want - 1)]));
        all.swap(kept);
    }
    keepResumes(chapter, std::move(all), nearChapter);
}

void Book::keepFoundResumes(int chapter, std::vector<Resume> &found, int nearChapter)
{
    if (BOARD_PSRAM) {
        addResumes(chapter, std::move(found), nearChapter);
        return;
    }
    try {
        addResumes(chapter, std::vector<Resume>(found), nearChapter);
    } catch (const std::bad_alloc &) {
        // Kept, a copy in a full book pool closed the book (What If? on the X3).
        ESP_LOGW(TAG, "chapter %d: no memory to keep its resume points; they are let go", chapter);
        if (chapter >= 0 && chapter < (int)resumes.size()) std::vector<Resume>().swap(resumes[chapter]);
    }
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
           renderSettings.chapterStart == current.chapterStart &&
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
            dev.renderSettings.chapterStart,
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
// The index's version, in its first line ("DIPTYX-LIBRARY 2"). Raise it when the index's
// format changes, or how records are written into it, as LAYOUT_VERSION is raised for
// layout: an index of another version is not read, and the books' own records are read
// instead. A change to what records hold is not one; records check that themselves
// (metadataVersion, parseFingerprint, render settings), from the index or their files.
// It was the firmware build's ELF SHA-256 prefix until 2026-12-09, which read every
// record again (a minute for 671 books) at each update.
// An index is kept current through the journal, which upstream's firmware does not keep:
// after it has run, positions it saved may be lost to the index.
// Version 3 (2026-12-11) holds summaries (Book::partial): 2's whole records, every
// chapter's page count and every picture's size among them, took 2.8 s to parse and 5 s to
// write for 671 books.
#define INDEX_VERSION 3

// The index starts with its version line. Each book's JSON record follows, after a line
// holding its length.
bool BookHandler::loadIndex()
{
    std::string path = std::string(bookDataPath()) + "/" INDEX_NAME;
    FILE *f = fopen(path.c_str(), "r");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    if (!f) return false;
    // picolibc gives a file a 128-byte buffer (BUFSIZ), and reads through it: 1.3 s for the
    // index's 1.5 MB, against 0.9 s through one of 32 KB.
    char *buffer = (char *)heap_caps_malloc(32768, MALLOC_CAP_CONTENT);
    if (buffer) setvbuf(f, buffer, _IOFBF, 32768);
    struct FreeAfter { char *p; ~FreeAfter() { heap_caps_free(p); } } freeBuffer{buffer};
    std::string header = "DIPTYX-LIBRARY " + std::to_string(INDEX_VERSION) + "\n";
    char line[64];
    if (!fgets(line, sizeof line, f) || header != line) {
        Memory::released(f, fclose);
        ESP_LOGI(TAG, "Library index missing, damaged, or of another version: reading each book");
        return false;
    }
    // A record at a time, in one buffer reused for each. Reading the whole index at once
    // took a buffer the size of the file (1.8 MB for 670 books), and the books' records,
    // which live as long as the library, were allocated past it; freeing it then left them
    // stranded in the middle of PSRAM, halving the largest block a picture could have.
    std::map<std::string, Book*> books;
    std::string record;
    bool ok = true;
    int64_t started = esp_timer_get_time(), reading = 0, parsing = 0;
    while (true) {
        int64_t t0 = esp_timer_get_time();
        if (!fgets(line, sizeof line, f)) break;
        unsigned long length = strtoul(line, nullptr, 10);
        if (!length || length > (unsigned long)MAX_RECORD_BYTES || !strchr(line, '\n')) { ok = false; break; }
        record.resize(length);
        if (fread(&record[0], 1, length, f) != length || fgetc(f) != '\n') { ok = false; break; }
        int64_t t1 = esp_timer_get_time();
        Book *book = Book::fromJSON(record);
        if (!book) { ok = false; break; }
        books[book->path] = book;
        int64_t t2 = esp_timer_get_time();
        reading += t1 - t0;
        parsing += t2 - t1;
    }
    snprintf(indexTimings, sizeof indexTimings, "index %lld ms reading, %lld ms parsing, %lld ms in all",
             (long long)(reading / 1000), (long long)(parsing / 1000), (long long)((esp_timer_get_time() - started) / 1000));
    ESP_LOGI(TAG, "Library %s", indexTimings);
    Memory::released(f, fclose);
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
        auto unwind_j = Memory::onUnwind([&] { if (j) fclose(j); });
        std::set<std::string> names;
        char line[512];
        while (fgets(line, sizeof line, j)) {
            std::string name(line);
            while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) name.pop_back();
            if (!name.empty()) names.insert(name);
        }
        Memory::released(j, fclose);
        for (const auto &name : names) {
            for (auto it = books.begin(); it != books.end();)
                if (it->second->fileName == name) { delete it->second; it = books.erase(it); }
                else ++it;
            if (Book *book = BookRecord::readIn(bookDataPath(), name)) {
                summarize(book);
                books[book->path] = book;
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
    auto unwind_j = Memory::onUnwind([&] { if (j) fclose(j); });
    if (!j || fprintf(j, "%s\n", fileName.c_str()) < 0) {
        // Without the note, the index might be believed over the book file, so drop it.
        if (j) Memory::released(j, fclose);
        invalidateIndex();
        return;
    }
    Memory::released(j, fclose);
}

// A book's record, by its file name (bookRecord.h).
static Book *readRecord(const std::string &fileName)
{
    return BookRecord::readIn(bookDataPath(), fileName);
}

bool BookHandler::indexReady()
{
    if (refreshMagic == REFRESH_MAGIC) return false; // to be read afresh
    FILE *f = fopen((std::string(bookDataPath()) + "/" INDEX_NAME).c_str(), "r");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    if (!f) return false;
    char line[64];
    bool ready = fgets(line, sizeof line, f) && std::string(line) == "DIPTYX-LIBRARY " + std::to_string(INDEX_VERSION) + "\n";
    Memory::released(f, fclose);
    return ready;
}

// The page counts and bookmarks come from the record; what the book holds otherwise is kept,
// as it may be newer (a position, metadata read again). A record that cannot be read leaves
// the book without page counts, so it is paginated when it opens.
void BookHandler::complete(Book *book)
{
    if (!book || !book->partial) return;
    book->partial = false;
    Book *record = readRecord(book->fileName);
    if (!record) {
        ESP_LOGW(TAG, "No record to complete %s from", book->path.c_str());
        return;
    }
    book->chapterPageCounts.swap(record->chapterPageCounts);
    book->chapterEstimated.swap(record->chapterEstimated);
    book->chapterSides.swap(record->chapterSides);
    book->chapterLastPages.swap(record->chapterLastPages);
    book->bookMarks.swap(record->bookMarks);
    book->pageStarts.swap(record->pageStarts);
    book->tocPages.swap(record->tocPages);
    delete record;
}

void BookHandler::release(Book *book)
{
    if (!book || book->partial) return;
    saveBook(book);
    summarize(book);
}

void BookHandler::summarize(Book *book)
{
    if (!book || book->partial) return;
    // Swapped with empty vectors rather than cleared, so their storage is freed.
    decltype(book->chapterPageCounts)().swap(book->chapterPageCounts);
    decltype(book->chapterEstimated)().swap(book->chapterEstimated);
    decltype(book->chapterSides)().swap(book->chapterSides);
    decltype(book->chapterLastPages)().swap(book->chapterLastPages);
    decltype(book->bookMarks)().swap(book->bookMarks);
    // Kept in a file, its starts cost no memory and stay there, the file kept open with the
    // book: a book summarized as it is being read again keeps them.
    if (!book->pageStarts.kept()) book->pageStarts.clear();
    decltype(book->resumes)().swap(book->resumes);
    decltype(book->tocPages)().swap(book->tocPages);
    book->locatedPage = -1;
    book->partial = true;
}

void BookHandler::forgetBooks(const Book *keep)
{
    saveOwed();
    auto listed = [&](const Book *book) { return std::find(bookList.begin(), bookList.end(), book) != bookList.end(); };
    auto forget = [&](Book *book) {
        if (!book || book == keep || book == manual) return;
        release(book);
        delete book;
    };
    // The index's books are the list's, but a book read before the listing may be in neither.
    for (auto it = indexedBooks.begin(); it != indexedBooks.end();) {
        if (it->second == keep) { ++it; continue; }
        if (!listed(it->second) && it->second != openedEarly) forget(it->second);
        it = indexedBooks.erase(it);
    }
    if (openedEarly && !listed(openedEarly)) forget(openedEarly);
    if (openedEarly != keep) openedEarly = nullptr;
    for (Book *book : bookList) forget(book);
    bookList.erase(std::remove_if(bookList.begin(), bookList.end(), [&](const Book *book) { return book != keep; }),
                   bookList.end());
    authorList.clear();
    folderList.clear();
    alphabeticList.clear();
    if (!BOARD_PSRAM) {
        // As a mode ends (MenuHandler::changeToBook), the manual too, and the lists' storage,
        // so nothing of the mode's is left.
        if (manual && manual != keep) {
            release(manual);
            delete manual;
            manual = nullptr;
        }
        decltype(bookList)(bookList.begin(), bookList.end()).swap(bookList);
        // Read again from the position file when a book is next opened.
        if (!keep) std::string().swap(positionPath);
        decltype(authorList)().swap(authorList);
        decltype(folderList)().swap(folderList);
        decltype(alphabeticList)().swap(alphabeticList);
    }
}

static std::string parseFingerprint(const std::string &path);

Book *BookHandler::openBeforeListing(const std::string &path)
{
    // The manual is opened after the listing, as findBookByPath finds it: the caller deletes
    // a book it cannot show, and the manual is never the library's.
    if (path == MANUAL_PATH) return nullptr;
    std::string name = path.substr(path.find_last_of('/') + 1);
    Book *book = readRecord(name);
    struct stat st;
    // A book that could not be read by other firmware, or in another state of its file, is
    // tried again, as the listing would (parseFingerprint).
    if (!book || book->path != path || book->partial || (book->badParse && book->parseFingerprint == parseFingerprint(path)) ||
        stat(path.c_str(), &st) != 0) {
        delete book;
        return nullptr;
    }
    book->badParse = false;
    // The position file may be ahead of the record.
    FILE *f = fopen((std::string(bookDataPath()) + "/" POSITION_NAME).c_str(), "r");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    if (f) {
        int page, chapter, element;
        char bookPath[512];
        bool read = fscanf(f, "%d %d %d\n", &page, &chapter, &element) == 3 && fgets(bookPath, sizeof bookPath, f);
        Memory::released(f, fclose);
        if (read) {
            bookPath[strcspn(bookPath, "\n")] = 0;
            for (size_t end = strlen(bookPath); end > 0 && bookPath[end - 1] == ' '; end--) bookPath[end - 1] = 0;
            if (path == bookPath && page >= 0 && (book->totalPageCount <= 0 || page < book->totalPageCount)) {
                book->currentPage = page;
                book->currentPageChapterIndex = chapter;
                book->currentPageElementIndex = element;
                positionPath = path;
            }
        }
    }
    openedEarly = book;
    return book;
}

// The index is written to a temporary file, then renamed, so a power cut leaves either the
// old index or none.
void BookHandler::writeIndex()
{
    if (indexCurrent) return;
    std::string base = bookDataPath();
    std::string path = base + "/" INDEX_NAME, temp = base + "/library.tmp";
    FILE *f = fopen(temp.c_str(), "w");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    if (!f) {
        ESP_LOGE(TAG, "Failed to write the library index");
        return;
    }
    // Through a buffer of 32 KB, as it is read: picolibc's 128 bytes took 2.5 s for 671 books.
    char *buffer = (char *)heap_caps_malloc(32768, MALLOC_CAP_CONTENT);
    if (buffer) setvbuf(f, buffer, _IOFBF, 32768);
    struct FreeAfter { char *p; ~FreeAfter() { heap_caps_free(p); } } freeBuffer{buffer};
    bool ok = fprintf(f, "DIPTYX-LIBRARY %d\n", INDEX_VERSION) > 0;
    for (auto &kv : indexedBooks) {
        std::string json = kv.second->toJSON(true);
        ok = ok && fprintf(f, "%u\n", (unsigned)json.size()) > 0 &&
             fwrite(json.data(), 1, json.size(), f) == json.size() && fputc('\n', f) != EOF;
    }
    ok = Memory::released(f, fclose) == 0 && ok;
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

void BookHandler::refreshAtRestart()
{
    invalidateIndex();
    refreshMagic = REFRESH_MAGIC;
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
    bool loaded = loadIndex();
    if (!loaded) indexCurrent = false;
    // The book already open stands for its path.
    struct TakeOpened {
        BookHandler *handler;
        ~TakeOpened() {
            Book *open = handler->openedEarly;
            if (!open) return;
            auto it = handler->indexedBooks.find(open->path);
            if (it != handler->indexedBooks.end() && it->second != open) delete it->second;
            handler->indexedBooks[open->path] = open;
        }
    } takeOpened{this};
    if (loaded) return;

    bool loadFromSD = Device::getInstance().deviceSettings.storeDataOnSD;
    const char *basePath = loadFromSD ? "/sdcard/book_data" : "/littlefs/books";

    DIR *dir = opendir(basePath);
    auto unwind_dir = Memory::onUnwind([&] { if (dir) closedir(dir); });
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
    int64_t tOpen = 0, tRead = 0, tParse = 0, tProgress = 0, tStart = esp_timer_get_time();
    while ((entry = readdir(dir)) != nullptr) {
        int64_t p0 = esp_timer_get_time();
        if (notices) notices->drawSplashProgress(10 + 40 * done++ / std::max(1, total));
        tProgress += esp_timer_get_time() - p0;
        if (directoryEntry(basePath, entry)) continue;

        std::string filename(entry->d_name), recordName;
        if (!BookRecord::isRecord(filename, &recordName)) continue;

        std::string fullPath = std::string(basePath) + "/" + filename;
        if (ends_with(filename.c_str(), ".book")) {
            int64_t r0 = esp_timer_get_time();
            Book *book = BookRecord::read(fullPath);
            summarize(book);
            tParse += esp_timer_get_time() - r0;
            if (book) indexedBooks[book->path] = book;
            else ESP_LOGW(TAG, "Invalid book record: %s", fullPath.c_str());
            continue;
        }
        // A record as JSON, of the firmware before, unless the book has its own since; it is
        // written again as its own when the book is next read alone (BookRecord::readIn).
        struct stat own;
        if (stat(BookRecord::path(basePath, recordName).c_str(), &own) == 0) continue;

        int64_t o0 = esp_timer_get_time();
        FILE *f = fopen(fullPath.c_str(), "r");
        auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
        tOpen += esp_timer_get_time() - o0;
        if (!f) {
            ESP_LOGW(TAG, "Failed to open %s", fullPath.c_str());
            continue;
        }

        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);

        if (size <= 0 || size > MAX_RECORD_BYTES) {
            Memory::released(f, fclose);
            continue;
        }

        int64_t r0 = esp_timer_get_time();
        std::vector<char> buffer(size + 1);
        size_t read = fread(buffer.data(), 1, size, f);
        Memory::released(f, fclose);
        if (read != (size_t)size) {
            // A record cut short (a card error) is left out, as one that does not parse is.
            ESP_LOGW(TAG, "%s: read %zu of %ld bytes", filename.c_str(), read, size);
            continue;
        }
        buffer[size] = '\0';
        int64_t r1 = esp_timer_get_time();
        tRead += r1 - r0;

        Book *book = Book::fromJSON(buffer.data());
        summarize(book);
        tParse += esp_timer_get_time() - r1;
        if (book) {
            indexedBooks[book->path] = book;
        } else {
            ESP_LOGW(TAG, "Invalid book JSON: %s", fullPath.c_str());
        }
    }

    Memory::released(dir, closedir);
    ESP_LOGI(TAG, "Book records: %lld ms opening, %lld ms reading, %lld ms parsing, %lld ms on progress, %lld ms in all",
             (long long)(tOpen / 1000), (long long)(tRead / 1000), (long long)(tParse / 1000), (long long)(tProgress / 1000),
             (long long)((esp_timer_get_time() - tStart) / 1000));

    ESP_LOGI(
        TAG,
        "Loaded %zu books from %s",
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
    book->pageStarts.flush();   // its starts, kept in their own file, whole when the position is
    std::string path = std::string(bookDataPath()) + "/" POSITION_NAME;
    // The record holds the page, the chapter, and the text node the page begins at, then the
    // book's path, padded with spaces.
    char record[POSITION_SIZE];
    int length = snprintf(record, sizeof record, "%d %d %d\n%s\n", book->currentPage, book->currentPageChapterIndex,
                          book->currentPageElementIndex, book->path.c_str());
    if (length < 0 || length >= (int)sizeof record) return;
    memset(record + length, ' ', sizeof record - length);
    FILE *f = fopen(path.c_str(), "r+");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    if (!f) f = fopen(path.c_str(), "w"); // made once
    if (!f) {
        ESP_LOGE(TAG, "Failed to open %s for writing", path.c_str());
        return;
    }
    fwrite(record, 1, sizeof record, f);
    Memory::released(f, fclose);
    positionPath = book->path;
}

void BookHandler::restorePosition()
{
    std::string path = std::string(bookDataPath()) + "/" POSITION_NAME;
    FILE *f = fopen(path.c_str(), "r");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    if (!f) return;
    int page, chapter, element;
    char bookPath[512];
    bool read = fscanf(f, "%d %d %d\n", &page, &chapter, &element) == 3 && fgets(bookPath, sizeof bookPath, f);
    Memory::released(f, fclose);
    if (!read) return;
    bookPath[strcspn(bookPath, "\n")] = 0;
    for (size_t end = strlen(bookPath); end > 0 && bookPath[end - 1] == ' '; end--) bookPath[end - 1] = 0;
    Book *book = findBookByPath(bookPath);
    if (!book || page < 0 || (book->totalPageCount > 0 && page >= book->totalPageCount)) return;
    if (book == openedEarly) return; // open, and ahead of the file
    ESP_LOGI(TAG, "Reading position %d (was %d) for %s", page, book->currentPage, bookPath);
    book->currentPage = page;
    book->currentPageChapterIndex = chapter;
    book->currentPageElementIndex = element;
    positionPath = book->path;
}

void BookHandler::saveBook(Book *book)
{
    if (!book) return;
    complete(book); // or its page counts and bookmarks would be lost from its record
    if (book->path == positionPath) savePosition(book); // so the position file is never behind
    book->pageStarts.flush();   // its starts, kept in their own file, with the record

    const char *basePath = Device::getInstance().deviceSettings.storeDataOnSD ? "/sdcard/book_data" : "/littlefs/books";

    // Ensure directory exists
    struct stat st;
    if (stat(basePath, &st) != 0) {
        if (mkdir(basePath, 0777) != 0) {
            ESP_LOGE(TAG, "Failed to create directory: %s", basePath);
            return;
        }
    }

    // Its record (bookRecord.h); then its record as JSON, of the firmware before, if it has
    // one still.
    std::string filename = BookRecord::path(basePath, book->fileName);
    journal(book->fileName);
    if (!BookRecord::write(*book, filename)) return;
    unlink(BookRecord::jsonPath(basePath, book->fileName).c_str());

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

    std::string filename = BookRecord::path(basePath, bookPath);

    journal(bookPath);
    // Its record, and its record as JSON if the firmware before left one.
    bool removedJson = remove(BookRecord::jsonPath(basePath, bookPath).c_str()) == 0;
    if (remove(filename.c_str()) != 0 && !removedJson) {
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
    auto unwind_dir = Memory::onUnwind([&] { if (dir) closedir(dir); });
    if (!dir) {
        ESP_LOGE(TAG, "Failed to open flash books directory");
        return;
    }

    struct dirent *entry;
    while ((entry = readdir(dir)) != nullptr) {
        if (directoryEntry(flashPath, entry)) continue;

        std::string filename(entry->d_name);
        if (!BookRecord::isRecord(filename)) continue;

        std::string srcPath  = std::string(flashPath) + "/" + filename;
        std::string destPath = std::string(sdPath)    + "/" + filename;

        FILE *src = fopen(srcPath.c_str(), "r");
        auto unwind_src = Memory::onUnwind([&] { if (src) fclose(src); });
        if (!src) {
            ESP_LOGW(TAG, "Failed to open source file: %s", srcPath.c_str());
            continue;
        }

        FILE *dst = fopen(destPath.c_str(), "w");
        auto unwind_dst = Memory::onUnwind([&] { if (dst) fclose(dst); });
        if (!dst) {
            ESP_LOGW(TAG, "Failed to open destination file: %s", destPath.c_str());
            Memory::released(src, fclose);
            continue;
        }

        char buffer[512];
        size_t bytes;
        while ((bytes = fread(buffer, 1, sizeof(buffer), src)) > 0) {
            fwrite(buffer, 1, bytes, dst);
        }

        Memory::released(src, fclose);
        Memory::released(dst, fclose);

        ESP_LOGI(TAG, "Transferred book metadata: %s", filename.c_str());
    }

    Memory::released(dir, closedir);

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
    auto unwind_dir = Memory::onUnwind([&] { if (dir) closedir(dir); });
    if (!dir) {
        ESP_LOGE(TAG, "Failed to open SD book_data directory");
        return;
    }

    struct dirent *entry;
    while ((entry = readdir(dir)) != nullptr) {
        if (directoryEntry(sdPath, entry)) continue;

        std::string filename(entry->d_name);
        if (!BookRecord::isRecord(filename)) continue;

        std::string srcPath  = std::string(sdPath)    + "/" + filename;
        std::string destPath = std::string(flashPath) + "/" + filename;

        FILE *src = fopen(srcPath.c_str(), "r");
        auto unwind_src = Memory::onUnwind([&] { if (src) fclose(src); });
        if (!src) {
            ESP_LOGW(TAG, "Failed to open source file: %s", srcPath.c_str());
            continue;
        }

        FILE *dst = fopen(destPath.c_str(), "w");
        auto unwind_dst = Memory::onUnwind([&] { if (dst) fclose(dst); });
        if (!dst) {
            ESP_LOGW(TAG, "Failed to open destination file: %s", destPath.c_str());
            Memory::released(src, fclose);
            continue;
        }

        char buffer[512];
        size_t bytes;
        while ((bytes = fread(buffer, 1, sizeof(buffer), src)) > 0) {
            fwrite(buffer, 1, bytes, dst);
        }

        Memory::released(src, fclose);
        Memory::released(dst, fclose);

        ESP_LOGI(TAG, "Transferred book metadata: %s", filename.c_str());
    }

    Memory::released(dir, closedir);

    ESP_LOGI(TAG, "Book data transfer from SD to flash completed");
}


// A fingerprint of a book file: its size and modification time.
static std::string fileFingerprint(uint64_t size, time_t modified)
{
    return std::to_string((long long)size) + ":" + std::to_string((long long)modified);
}
static std::string fileFingerprint(const std::string &path)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return "";
    return fileFingerprint(st.st_size, st.st_mtime);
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
        // Only what is copied below is wanted: not the spine, contents, or pictures.
        if (fileParser) fileParser->metadataOnly = true;
        Book fresh(path, book->fileName, "", "", 0, 0, std::vector<int>{}, book->renderSettings);
        if (fileParser && fileParser->load(&fresh))
        {
            book->title = fresh.title;
            book->author = fresh.author;
            book->sortTitle = fresh.sortTitle;
            book->sortAuthor = fresh.sortAuthor;
            book->sortTitleRead = fresh.sortTitleRead;
            book->series = fresh.series;
            book->seriesIndex = fresh.seriesIndex;
            book->seriesRead = fresh.seriesRead;
            book->published = fresh.published;
            book->metadataVersion = fresh.metadataVersion;
        }
        rtc_clearCurrentlyParsing();
    }
    // This firmware has tried, whether or not the book could be read: it is not tried again
    // until a new file or different firmware, rather than at every boot.
    book->sortTitleRead = true;
    book->seriesRead = true;
    book->metadataVersion = Book::METADATA_VERSION;
    book->parseFingerprint = incompleteMetadata(book) ? parseFingerprint(path) : "";
    book->fileFingerprint = fileFingerprint(path);
}

void BookHandler::listBooks(bool loaded, bool writeIndexNow)
{
    //if(authorList.empty()) authorList.emplace_back("Favorite books");
    const char *sdPath = "/sdcard";

    DIR *dir = opendir(sdPath);
    auto unwind_dir = Memory::onUnwind([&] { if (dir) closedir(dir); });
    if (!dir) {
        ESP_LOGE(TAG, "Failed to open directory: %s", sdPath);
        return;
    }
    Memory::released(dir, closedir);

    Device &dev = Device::getInstance();
    // if (dev.activeBookPath.empty()) dev.activeBookIndex = 0;

    // Step 1: Load all cached books from LittleFS
    // Refreshing the library: the index unread, so every record comes from its own file, and
    // every book's details read again below.
    bool refreshAll = refreshMagic == REFRESH_MAGIC;
    refreshMagic = 0;
    if (refreshAll) {
        ESP_LOGI(TAG, "Refreshing the library: every record from its file, every book read again");
        unlink((std::string(bookDataPath()) + "/" INDEX_NAME).c_str());
    }
    int64_t tStart = esp_timer_get_time();
    if (!loaded) loadBooks();  // fills indexedBooks with any JSON files found
    int64_t tLoaded = esp_timer_get_time();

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
        // The directory read in one pass through FatFS, its entries with their sizes and
        // times: opening it through the VFS as well, and a stat of each book, each searched
        // the card again (about 1.3 s of a 2 s scan of 671 books in 78 folders).
        uint32_t cluster = 0;
        std::vector<SDCard::DirectoryEntry> entries;
        if (!dev.sd || !dev.sd->readDirectory(directoryPath, cluster, entries))
        {
            ESP_LOGE(TAG, "Failed to open directory: %s", directoryPath.c_str());
            return;
        }
        if (cluster && !scannedClusters.insert(cluster).second)
        {
            ESP_LOGE(TAG, "Not scanning %s: already scanned (cluster %lu); the filesystem may be damaged",
                     directoryPath.c_str(), (unsigned long)cluster);
            return;
        }

        for (const SDCard::DirectoryEntry &entry : entries)
        {
            const std::string &entryName = entry.name;

            // Skip the current and parent directory entries
            if (entryName == "." || entryName == "..")
                continue;

            std::string fullPath = directoryPath + "/" + entryName;
            bool isDirectory = entry.directory;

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
            // the file, gets another try, as every one does when the library is refreshed.
            auto staleFailure = [&](const Book *cached) {
                return cached->badParse && (refreshAll || cached->parseFingerprint != parseFingerprint(fullPath));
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
                std::string file = fileFingerprint(entry.size, entry.modified);
                if (book->fileFingerprint != file && !book->badParse)
                {
                    ESP_LOGI(TAG, "Refreshing metadata of a changed file: %s", fullPath.c_str());
                    if (!book->fileFingerprint.empty()) book->renderSettings.fontSize = -1;
                    refreshMetadata(book, fullPath);
                    saveBook(book);
                }
                // Incomplete metadata is read again under different firmware, and metadata
                // cached before sort titles, series, or dates were read is read again, once.
                else if (refreshAll || (incompleteMetadata(book) && book->parseFingerprint != parseFingerprint(fullPath)) ||
                         (!book->sortTitleRead && !book->badParse) ||
                         (!book->seriesRead && !book->badParse) ||
                         (book->metadataVersion < Book::METADATA_VERSION && !book->badParse))
                {
                    ESP_LOGI(TAG, "Refreshing metadata (incomplete %d, sort titles read %d, series read %d, version %d): %s",
                             (int)incompleteMetadata(book), (int)book->sortTitleRead, (int)book->seriesRead, book->metadataVersion,
                             fullPath.c_str());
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
                    if (!quietListing) dev.notificationHandler->drawErrorNotification(fileName);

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
                        if (!dev.notificationHandler->splashShown && !dev.notificationHandler->splashDueAt && !quietListing)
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
                        if (!quietListing) dev.notificationHandler->drawErrorNotification(fileName, book->parseError);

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
    };

    // Start scanning from the SD card root
    scanDirectory(sdPath);
    int64_t tScanned = esp_timer_get_time();



    // Step 3: Prune metadata for missing books (not found on SD card)
    const char* basePath =
        Device::getInstance().deviceSettings.storeDataOnSD
            ? "/sdcard/book_data"
            : "/littlefs/books";

    for (auto it = indexedBooks.begin(); it != indexedBooks.end();)
    {
        // The map key is now the full book path
        if (std::find(foundPaths.begin(), foundPaths.end(), it->first) == foundPaths.end() && it->second != openedEarly)
        {
            Book* book = it->second;

            if (book->badParse)
            {
                // Metadata is still keyed by filename: its record, and any JSON one left
                std::string metaFile = BookRecord::path(basePath, book->fileName);
                bool removedJson = unlink(BookRecord::jsonPath(basePath, book->fileName).c_str()) == 0;

                if (unlink(metaFile.c_str()) == 0 || removedJson)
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

    int64_t tPruned = esp_timer_get_time();
    organize();
    int64_t tOrganized = esp_timer_get_time();
    if (writeIndexNow) writeIndex();
    int64_t tWritten = esp_timer_get_time();
    restorePosition();
    snprintf(listTimings, sizeof listTimings, "records %lld ms, scan %lld ms, prune %lld ms, organize %lld ms, index written %lld ms, position %lld ms",
             (long long)((tLoaded - tStart) / 1000), (long long)((tScanned - tLoaded) / 1000), (long long)((tPruned - tScanned) / 1000),
             (long long)((tOrganized - tPruned) / 1000), (long long)((tWritten - tOrganized) / 1000),
             (long long)((esp_timer_get_time() - tWritten) / 1000));
    ESP_LOGI(TAG, "Library listed: %s", listTimings);

}

// Group the books by author, by folder, and by the first letter of the title.
void BookHandler::organize()
{
    authorList.clear();
    folderList.clear();
    alphabeticList.clear();
    // Its name is the interface's, unlike the others' (an author's, a folder's, a letter), and
    // it sorts first by a key of its own, whatever the language.
    Folder parseErrorFolder(_("Error during parsing"));
    parseErrorFolder.sortName = "\x01";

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
        // TRANSLATORS: the group of books at the top of the card, in the library sorted by
        // folder.
        std::string folderName = N_("Root");
        const std::string root = "/sdcard/";
        const std::string& path = b->path;

        size_t lastSlash = path.find_last_of('/');

        if (lastSlash != std::string::npos)
        {
            std::string parentPath = path.substr(0, lastSlash);

            if (parentPath == "/sdcard")
            {
                folderName = N_("Root");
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
    LibraryCatalog::cardChanged();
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

// Folded to lower case (ASCII), for keys that sort as the library does.
static std::string foldKey(const std::string &s)
{
    std::string f = s;
    for (char &c : f)
        if (c >= 'A' && c <= 'Z') c = c - 'A' + 'a';
    return f;
}

bool BookHandler::catalogReadsBooks = false;

bool BookHandler::catalogEntry(const std::string &path, uint64_t size, time_t modified, Catalog::Book &entry)
{
    std::string fileName = path.substr(path.find_last_of('/') + 1);
    std::string file = fileFingerprint(size, modified);
    Book *book = catalogReadsBooks ? nullptr : readRecord(fileName);
    auto unwind_book = Memory::onUnwind([&] { delete book; });
    // The record serves when it is this file's, and was not a failure of other firmware or of
    // another state of the file (parseFingerprint), which is tried again as listBooks would.
    if (book && (book->path != path || book->fileFingerprint != file || book->partial ||
                 (book->badParse && book->parseFingerprint != parseFingerprint(path)))) {
        delete book;
        book = nullptr;
    }
    // A record read by firmware that read less of the metadata (no dates, before) has it
    // read again, keeping its place and marks, as the listing at boot does.
    if (book && !book->badParse && book->metadataVersion < Book::METADATA_VERSION) {
        ESP_LOGI(TAG, "Refreshing metadata (version %d): %s", book->metadataVersion, path.c_str());
        refreshMetadata(book, path);
        if (!catalogReadsBooks) saveBook(book);
    }
    if (!book) {
        // Read as addBook reads a new book, its record written, but kept in no list.
        Device &dev = Device::getInstance();
        Book::RenderSettings currentRS {dev.renderSettings.fontSize, dev.renderSettings.fontBold,
                                        dev.renderSettings.marginsHorizontal, dev.renderSettings.marginsVertical};
        book = new Book(path, fileName, "", "", 0, 0, std::vector<int>{}, currentRS);
        ESP_LOGI(TAG, "Cataloguing new book: %s", path.c_str());
        rtc_setCurrentlyParsing(path);
        std::unique_ptr<FileParser> fileParser = createFileParser(path);
        if (fileParser) fileParser->metadataOnly = true;
        if (fileParser && fileParser->load(book)) {
            book->renderSettings.fontSize = -1;
            if (incompleteMetadata(book)) book->parseFingerprint = parseFingerprint(path);
        } else {
            book->title = fileName;
            book->author = "error during parsing";
            book->badParse = true;
            book->parseFingerprint = parseFingerprint(path);
        }
        rtc_clearCurrentlyParsing();
        book->fileFingerprint = file;
        if (!catalogReadsBooks) saveBook(book);
    }
    entry = Catalog::Book();
    entry.fileSize = (uint32_t)size;
    entry.fileTime = (uint32_t)modified;
    catalogFields(*book, entry);
    delete book;
    book = nullptr;
    return true;
}

std::string BookHandler::detail(const Book &book)
{
    std::string line;
    if (!book.series.empty()) {
        line = book.series;
        if (book.seriesIndex > 0) {
            char place[24];
            if (book.seriesIndex == (float)(int)book.seriesIndex) snprintf(place, sizeof place, " %d", (int)book.seriesIndex);
            else snprintf(place, sizeof place, " %g", (double)book.seriesIndex);
            line += place;
        }
    }
    if (book.published.size() >= 4) {
        if (!line.empty()) line += " · ";
        line += book.published.substr(0, 4);
    }
    return line;
}

void BookHandler::catalogFields(const Book &book, Catalog::Book &entry)
{
    entry.title = book.title;
    entry.author = book.author;
    entry.path = book.path;
    entry.record = book.fileName + ".book";   // bookRecord.h
    entry.progress = book.totalPageCount > 1 ? (uint16_t)std::min(1000, 1000 * book.currentPage / book.totalPageCount) : 0;
    entry.flags = (book.favorite ? Catalog::FAVORITE : 0) | (book.badParse ? Catalog::PARSE_ERROR : 0);
    entry.detail = detail(book);
    // Its keys, as the library sorts (catalog.h): by its sort author, then its title in each
    // of the orders an author's books are listed in (BookOrder); by its title alone; and by
    // its folder, then title. The title is its sort title, or its title without a leading
    // article. A part's bytes run to its NUL or a byte below any letter (1), so a shorter
    // name comes first: a book titled as a series, before the series.
    std::string sortAuthor = foldKey(book.sortAuthor.empty() ? book.author : book.sortAuthor);
    std::string title = foldKey(sortTitle(&book));
    std::string folder = book.path.substr(0, book.path.rfind('/'));
    // By date: YYYY-MM-DD, a missing month or day as 00, so the dated books come in order
    // and those without a date, after them, by title.
    std::string date = book.published.empty() ? std::string("~") : book.published;
    if (date.size() == 4) date += "-00";
    if (date.size() == 7) date += "-00";
    // By series: its name without a leading article, then its place, in fixed digits; a book
    // of no series, by its title, among the series.
    std::string series = title;
    if (!book.series.empty()) {
        char place[24];
        snprintf(place, sizeof place, "%012.4f", std::max(0.0f, std::min(book.seriesIndex, 9999999.0f)));
        series = foldKey(withoutArticle(book.series.c_str())) + '\1' + place + '\1' + title;
    }
    entry.key[Catalog::AUTHOR] = sortAuthor + '\0' + title;
    entry.key[Catalog::AUTHOR_DATE] = sortAuthor + '\0' + date + '\1' + title;
    entry.key[Catalog::AUTHOR_SERIES] = sortAuthor + '\0' + series;
    for (Catalog::Order o : {Catalog::AUTHOR, Catalog::AUTHOR_DATE, Catalog::AUTHOR_SERIES}) entry.groupName[o] = book.author;
    entry.key[Catalog::TITLE] = title;
    entry.key[Catalog::FOLDER] = foldKey(folder) + '\0' + title;
    entry.groupName[Catalog::FOLDER] = folder;
}

// A book file deleted while the device runs. Call organize() after the changes.
void BookHandler::removeBook(const std::string &path)
{
    LibraryCatalog::cardChanged();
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

Book *BookHandler::manualBook()
{
    if (manual) return manual;
    std::string fingerprint = fileFingerprint(MANUAL_PATH);
    Book *book = readRecord(MANUAL_RECORD);
    if (book && (book->path != MANUAL_PATH || book->fileFingerprint != fingerprint || book->badParse)) {
        ESP_LOGI(TAG, "The manual has changed: its record is set aside");
        delete book;
        book = nullptr;
    }
    if (!book) {
        Device &dev = Device::getInstance();
        Book::RenderSettings rs {
            dev.renderSettings.fontSize,
            dev.renderSettings.fontBold,
            dev.renderSettings.marginsHorizontal,
            dev.renderSettings.marginsVertical
        };
        book = new Book(MANUAL_PATH, MANUAL_RECORD, "", "", 0, 0, std::vector<int>{}, rs);
        std::unique_ptr<FileParser> parser = createFileParser(MANUAL_PATH);
        if (!parser || !parser->load(book)) {
            ESP_LOGE(TAG, "The manual cannot be read");
            delete book;
            return nullptr;
        }
        book->renderSettings.fontSize = -1; // paginated when it opens
        book->fileFingerprint = fingerprint;
    }
    manual = book;
    return manual;
}

Book* BookHandler::findBookByPath(std::string bookPath)
{
    if (bookPath == MANUAL_PATH) return manualBook();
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

