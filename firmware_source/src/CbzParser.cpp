#include <algorithm>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <esp_log.h>
#include <map>
#include "frame.h"
#include "xmlTree.h"
#include "ZipFile.h"
#include "CbzParser.h"
#include "board.h"
#include "device.h"
#include <cstdio>
#include <cstring>
#include "styleHandler.h"
#include "esp_timer.h"
#include "byteSource.h"

namespace {
long readByteSource(void *source, char *buffer, size_t size)
{
    return (long)static_cast<ByteSource *>(source)->read(reinterpret_cast<uint8_t *>(buffer), size);
}

// ComicInfo.xml: the text of its root's Title and Writer children, each held to its first
// TREE_TEXT_MOST bytes, as a package's metadata is (more than Book::heldTitle keeps); or,
// given titlePiece, the Title's whole text, passed on as it streams.
struct ComicInfoStream : xml::XMLVisitor {
    int depth = 0;
    std::string *into = nullptr;
    std::string title, writer;
    std::function<void(std::string_view)> titlePiece;
    bool titleSeen = false;
    bool VisitEnter(const xml::XMLElement &element, const xml::XMLAttribute *) override
    {
        depth++;
        if (depth == 1) return strcmp(element.Name(), "ComicInfo") == 0;
        into = nullptr;
        if (depth == 2 && strcmp(element.Name(), "Title") == 0) into = &title, titleSeen = true;
        else if (depth == 2 && strcmp(element.Name(), "Writer") == 0) into = &writer;
        return into != nullptr;
    }
    bool VisitExit(const xml::XMLElement &) override
    {
        if (depth == 2) into = nullptr;
        depth--;
        return true;
    }
    bool Visit(const xml::XMLText &text) override
    {
        if (!into || depth != 2) return true;
        if (titlePiece && into == &title) {
            titlePiece(text.Value());
            return true;
        }
        size_t room = xml::XMLDocument::TREE_TEXT_MOST - std::min(into->size(), xml::XMLDocument::TREE_TEXT_MOST);
        size_t length = strlen(text.Value());
        into->append(text.Value(), std::min(room, length));
        if (length > room) {
            // Cut before a character the bound fell within.
            size_t keep = into->size();
            while (keep > 0 && (static_cast<unsigned char>((*into)[keep - 1]) & 0xc0) == 0x80) keep--;
            if (keep > 0 && static_cast<unsigned char>((*into)[keep - 1]) >= 0xc0) keep--;
            into->resize(keep);
        }
        return true;
    }
};
}

#define TAG "CBZ"

bool checkImageExtension(const std::string& fileName)
{
    if (fileName.empty() || fileName[0] == '.')
    {
        return false;
    }

    std::string extension = fileName.substr(fileName.find_last_of('.') + 1);

    // Convert extension to lowercase
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return std::tolower(c); });

    return extension == "jpg" ||
           extension == "jpeg" ||
           extension == "png";
}

CbzParser::CbzParser(const std::string &path)
    : FileParser(path),
      filePath(path),zip(path.c_str())
{
}

int CbzParser::getCurrentPageInChapter(int currentPage)
{
    return currentPage%2;
}

int CbzParser::getCurrentChapter(int currentPage)
{
    return currentPage/2;
}

bool CbzParser::load(Book *activeBook)
{
    this->activeBook = activeBook;
    activeBook->path = filePath;
    activeBook->author = "CBZ files";
    activeBook->title = activeBook->fileName;
    // A comic has no sort names to read; without these, the library would read it again
    // at every boot.
    activeBook->sortTitleRead = true;
    activeBook->seriesRead = true;
    activeBook->metadataVersion = Book::METADATA_VERSION;

    activeBook->chapterPageCounts.clear();
    activeBook->totalPageCount = 0;
    activeBook->chapterCount = 0;
    
    fileList = zip.get_file_list();
    for(int i=0;i<fileList.size();i++)
    {
       if(checkImageExtension(fileList[i])) 
       {
            imageList.push_back(fileList[i]);
       }
    }
    std::sort(imageList.begin(), imageList.end());
    int pages = imageList.size();
    if(pages%2) pages+=1;
    activeBook->totalPageCount = pages;
    for(int i=0;i<pages/2;i++)
    {
        activeBook->chapterPageCounts.push_back(2);
    }

    // ComicInfo.xml's Title and Writer, read as it streams: whole, it took memory for as
    // long as the file, and it was looked for under a root named container (container.xml's),
    // so no comic's title or writer was ever read.
    std::unique_ptr<ByteSource> stream = zip.open_stream("ComicInfo.xml");
    if (!stream)
    {
        ESP_LOGI(TAG, "No ComicInfo.xml");
        return true;
    }
    ComicInfoStream info;
    xml::XMLDocument doc;
    if (doc.ParseVisiting(readByteSource, stream.get(), &info) != xml::XML_SUCCESS)
        ESP_LOGE(TAG, "Could not parse ComicInfo.xml (%s)", doc.ErrorStr());
    if (!info.title.empty()) activeBook->title = Book::heldTitle(info.title);
    if (!info.writer.empty()) activeBook->author = info.writer;
    return true;
}

bool CbzParser::streamTitle(const std::function<void(std::string_view)> &piece)
{
    // Its inflating takes its windows from the frame, as a package's does (EpubParser::load).
    FrameLoan loan;
    std::unique_ptr<ByteSource> stream = zip.open_stream("ComicInfo.xml");
    if (!stream) return false;
    ComicInfoStream info;
    info.titlePiece = piece;
    xml::XMLDocument doc;
    doc.ParseVisiting(readByteSource, stream.get(), &info);
    return info.titleSeen;
}

int CbzParser::getTOCLength()
{
    return activeBook->totalPageCount/2;
}

int CbzParser::getChapterIndexFromTOCindex(int TOCitemIndex)
{
    return TOCitemIndex;
}

int CbzParser::getTocIndexFromChapterindex(int ChapteritemIndex)
{
    return ChapteritemIndex;
}

std::string CbzParser::getPath() {
  return filePath;
}

std::string CbzParser::getCoverImagePath() {
  return "";
}

std::string CbzParser::getTOCItemTitle(int chapterIndex) {
    return std::to_string(chapterIndex*2+1) + "-" + std::to_string(chapterIndex*2+2);
}


bool CbzParser::renderPageToBuffers(int pageNumber, unsigned char *leftScreenBuffer, unsigned char *rightScreenBuffer, int pageCacheIndex)
{
    //decode image, and render it to the pages
    Device::getInstance().renderer->framebuffer = leftScreenBuffer;
    Device::getInstance().renderer->clearScreenBuffer();
    ESP_LOGE(TAG, "rendering page %d",pageNumber);
    int time = esp_timer_get_time();
    ESP_LOGI(TAG, "timestamp 1 %d %lld",1,(long long)esp_timer_get_time());
    if(pageNumber<imageList.size())
    {
        Image image_left = Image(imageList[pageNumber],getPath());
         
        //image_left.prepare()
        image_left.zip = &(this->zip);
        image_left.draw(*Device::getInstance().renderer, 0, 0, EPD_HEIGHT, EPD_WIDTH, false);
    }
ESP_LOGI(TAG, "timestamp 2 %d %lld",1,(long long)esp_timer_get_time());
    Device::getInstance().renderer->framebuffer = rightScreenBuffer;
    Device::getInstance().renderer->clearScreenBuffer();
    if(pageNumber+1<imageList.size())
    {
        Image image_right = Image(imageList[pageNumber+1],getPath());
        //image_right.prepare();
        image_right.zip = &(this->zip);
        image_right.draw(*Device::getInstance().renderer, 0, 0, EPD_HEIGHT, EPD_WIDTH, false);
    }
    ESP_LOGI(TAG, "timestamp 3 %d %lld",1,(long long)esp_timer_get_time());
    int newTime = esp_timer_get_time();
    ESP_LOGI(TAG, "delta time %d",newTime - time);
    pageImagePresent[pageCacheIndex] = true;
    pageImagePixels[pageCacheIndex] = 2L * EPD_WIDTH * EPD_HEIGHT;
    return true;
}

bool CbzParser::indexChapters() {
    //cbz files don't really need indexing; each image is a single page
    activeBook->chapterPageCounts.clear();
    activeBook->totalPageCount = 0;
    activeBook->chapterCount = 0;
    
    fileList = zip.get_file_list();

    for(int i=0;i<fileList.size();i++)
    {
       if(checkImageExtension(fileList[i])) 
       {
            imageList.push_back(fileList[i]);
       }
    }
    std::sort(imageList.begin(), imageList.end());
    int pages = imageList.size();
    if(pages%2) pages+=1;
    activeBook->totalPageCount = pages;
    for(int i=0;i<pages/2;i++)
    {
        activeBook->chapterPageCounts.push_back(2);
    }

    return true;
}

bool CbzParser::blockPageOverlay() {
    return true;
}