#include "cacheStats.h"
#include "allocation.h"
#include "compiledChapter.h"
#include "profile.h"
#include <algorithm>
#include "frame.h"
#include "imageHandler.h"
#include "reader.h"
#include "esp_log.h"
#include <stdio.h>
#include <dirent.h>
#include <string>
#include <vector>
#include <functional>
#include "device.h"
#include "esp_timer.h"
#include "menuHandler.h"

static const char *TAG = "reader";

// The frame every screen of a board of one page is drawn in: its pages, menus, and notices.
unsigned char *boardFrame()
{
    static unsigned char *frame = (unsigned char *)calloc(FRAME_BYTES, 1);
    return frame;
}

// The loan's frame and how much of it is taken: blocks are taken from its start in turn, and
// all of it is free again once every one is given back. The blocks taken last are given back
// at once, as a stack's: a picture's resampler holds its blocks while the zip's read buffer is
// taken and given back again and again above them, which otherwise crept up the frame.
static unsigned char *loaned = nullptr;
static size_t loanUsed = 0;
static int loanBlocks = 0;
static const int LOAN_STACK = 32;
static uint32_t loanStarts[LOAN_STACK];   // where each block in the stack begins
static bool loanFreed[LOAN_STACK];        // given back, but under one still held
static int loanDepth = 0;

FrameLoan::FrameLoan()
{
    if (BOARD_PAGES != 1 || BOARD_PSRAM || loaned) return;
    unsigned char *frame = boardFrame();
    if (!frame) return;
    // A draft's grays are sent from the frame when it is finished: finish it first.
    Device::getInstance().renderer->epd.finishDrafts();
    loaned = frame;
    loanUsed = 0;
    loanBlocks = 0;
    loanDepth = 0;
    lent = true;
    DisplayList::clear();   // the frame no longer holds what it drew
}

FrameLoan::~FrameLoan()
{
    if (!lent) return;
    if (loanBlocks) ESP_LOGE(TAG, "frame loan: %d blocks not given back", loanBlocks);
    memset(loaned, 0, FRAME_BYTES);
    DisplayList::clear();
    loaned = nullptr;
}

void *FrameLoan::take(size_t size)
{
    if (!loaned) return nullptr;
    size_t at = (loanUsed + 7) & ~(size_t)7;
    if (at + size > FRAME_BYTES) return nullptr;
    loanUsed = at + size;
    loanBlocks++;
    if (loanDepth < LOAN_STACK) {
        loanStarts[loanDepth] = at;
        loanFreed[loanDepth++] = false;
    }
    else loanDepth = LOAN_STACK + 1;   // too many to follow: freed only once all are back
    return loaned + at;
}

bool FrameLoan::holds(const void *pointer)
{
    const unsigned char *p = static_cast<const unsigned char *>(pointer);
    return loaned && p >= loaned && p < loaned + FRAME_BYTES;
}

bool FrameLoan::give(void *pointer)
{
    if (!holds(pointer)) return false;
    if (--loanBlocks == 0) {
        loanUsed = 0;
        loanDepth = 0;
        return true;
    }
    if (loanDepth > LOAN_STACK) return true;
    uint32_t at = (uint32_t)(static_cast<unsigned char *>(pointer) - loaned);
    for (int i = loanDepth - 1; i >= 0; i--)
        if (loanStarts[i] == at && !loanFreed[i]) {
            loanFreed[i] = true;
            break;
        }
    // The blocks at the top given back free their room.
    while (loanDepth > 0 && loanFreed[loanDepth - 1]) loanUsed = loanStarts[--loanDepth];
    return true;
}

// The same, for C (stb_image.c).
extern "C" void *frameLoanTake(size_t size) { return FrameLoan::take(size); }
extern "C" int frameLoanGive(void *pointer) { return FrameLoan::give(pointer); }
extern "C" int frameLoanHolds(const void *pointer) { return FrameLoan::holds(pointer); }

Reader::Reader()
{
    // A board of one page has the one frame: no right pages, and no spreads laid out ahead,
    // a turn laying its page out after the press.
    if (BOARD_PAGES == 1) {
        leftPageFrameBuffer = boardFrame();
        leftPageFrameBufferNext = leftPageFrameBufferPrevious = nullptr;
        rightPageFrameBuffer = rightPageFrameBufferNext = rightPageFrameBufferPrevious = nullptr;
    } else {
        leftPageFrameBuffer = (unsigned char*)calloc(FRAME_BYTES,sizeof(unsigned char));
        leftPageFrameBufferNext = (unsigned char*)calloc(FRAME_BYTES,sizeof(unsigned char));
        leftPageFrameBufferPrevious = (unsigned char*)calloc(FRAME_BYTES,sizeof(unsigned char));
        rightPageFrameBuffer = (unsigned char*)calloc(FRAME_BYTES,sizeof(unsigned char));
        rightPageFrameBufferNext = (unsigned char*)calloc(FRAME_BYTES,sizeof(unsigned char));
        rightPageFrameBufferPrevious = (unsigned char*)calloc(FRAME_BYTES,sizeof(unsigned char));
    }
    // The open book's cached chapters and pictures give way when memory runs short.
    Memory::onShortage([] {
        Reader *reader = Device::getInstance().reader;
        bool freed = reader && reader->fileParser && reader->fileParser->releaseCaches();
        return Image::forgetDithered() || freed;
    });
}

Reader::~Reader()
{
    // A board of one page's frame is every screen's (boardFrame), and outlives its readers.
    if (BOARD_PAGES == 1) return;
    free(leftPageFrameBuffer);
    free(leftPageFrameBufferNext);
    free(leftPageFrameBufferPrevious);
    free(rightPageFrameBuffer);
    free(rightPageFrameBufferNext);
    free(rightPageFrameBufferPrevious);
}

inline uint8_t pop8(uint8_t v) {
    v = v - ((v >> 1) & 0x55);
    v = (v & 0x33) + ((v >> 2) & 0x33);
    return (((v + (v >> 4)) & 0x0F) * 0x01);
}

int countBlackPixels(unsigned char* framebuffer)
{
    size_t len = EPD_HEIGHT*EPD_WIDTH/8;
    int sum = 0;
    if (!framebuffer) return 0;
    for (size_t i = 0; i < len; i++)
        sum += pop8(framebuffer[i]);

    return sum;
}

bool Reader::init(Book *book,Renderer* renderer)
{
    this->renderer = renderer;
    Book *previous = this->book;
    this->book = book;
    this->currentBookPath = book->path;
    this->currentChapter = 0;
    closed = false;
    compiledAll = false;
    Device::getInstance().bookHandler->complete(book); // its page counts and bookmarks
    recordHash = hashRecord(*book);

    //fileParser = createFileParser(std::string("/sdcard/") + this->currentBookPath);
    fileParser = createFileParser(this->currentBookPath);
    if (previous && previous != book) {
        Device::getInstance().bookHandler->release(previous);
        Image::forgetDithered();
    }
    ESP_LOGI(TAG, "book path: %s", this->currentBookPath.c_str());
    if (fileParser->load(book))
    {
        ESP_LOGI(TAG, "book title: %s", (book->title).c_str());
        //ESP_LOGI(TAG, "first chapter: %s", (epub->get_spine_item(0)).c_str());
        // A book closed before its pages were all counted is shown once the chapters before
        // its reading position are (a reader for pagination alone, without a renderer,
        // estimates them again first).
        if(renderer && book->pagesEstimated())
        {
            withCompiled([&] { countChaptersBefore(fileParser->getCurrentChapter(book->currentPage), false); });
            fileParser->progressFrom = 0;
            fileParser->progressSpan = 100;
        }
        return true;
    }
    return false;
}

// The page data a record keeps, hashed (FNV-1a): a view closed with it unchanged since it was
// read has nothing to write.
uint32_t Reader::hashRecord(const Book &book)
{
    uint32_t h = 2166136261u;
    auto mix = [&h](long long v) {
        for (int i = 0; i < 8; i++) h = (h ^ (uint8_t)(v >> (8 * i))) * 16777619u;
    };
    auto ints = [&mix](const BookArray<int> &v) {
        mix((long long)v.size());
        for (int x : v) mix(x);
    };
    ints(book.chapterPageCounts);
    mix((long long)book.chapterEstimated.size());
    for (bool e : book.chapterEstimated) mix(e);
    ints(book.chapterSides);
    ints(book.chapterLastPages);
    ints(book.tocPages);
    // Kept in their own file, the starts are not the record's.
    mix((long long)(book.pageStarts.kept() ? 0 : book.pageStarts.chapters()));
    for (size_t c = 0; !book.pageStarts.kept() && c < book.pageStarts.chapters(); c++) {
        mix((long long)book.pageStarts.count((int)c));
        for (size_t p = 0; p < book.pageStarts.count((int)c); p++) {
            const Book::PageStart s = book.pageStarts.at((int)c, (int)p);
            mix(s.element), mix(s.offset), mix(s.bidi), mix(s.paragraph);
            mix(s.forced | s.usable << 1 | s.firstLetter << 2 | s.leadingSpace << 3);
        }
    }
    mix((long long)book.bookMarks.size());
    for (const Book::BookMark &m : book.bookMarks) mix(m.pageIndex), mix(m.chapterIndex), mix(m.elementIndex);
    return h;
}

void Reader::closeView()
{
    if (closed || !book || !fileParser) return;
    Device &device = Device::getInstance();
    // A save a press left owed is made first, from the page data it was for.
    device.bookHandler->saveOwed();
    if (hashRecord(*book) != recordHash) device.bookHandler->saveBook(book);
    else device.bookHandler->savePosition(book);
    // What release keeps of a book (its summary) and the little not saved: where opening
    // found the position, and the resume points (a fixed budget, Book::RESUME_BUDGET).
    int located = book->locatedPage;
    auto resumes = std::move(book->resumes);
    device.bookHandler->summarize(book);
    book->resumes = std::move(resumes);
    book->locatedPage = located;
    fileParser->closeView();
    Image::forgetDithered();
    if (renderer) {
        renderer->epd.finishDrafts();   // its grays from what the display list drew
        renderer->fontHandler.closeBookFaces();
    }
    closed = true;
}

void Reader::openView()
{
    if (!closed) return;
    closed = false;
    if (!book) return;
    Device::getInstance().bookHandler->complete(book);
    recordHash = hashRecord(*book);
}

void Reader::compileNeeded(const std::string &path)
{
    int64_t from = esp_timer_get_time();
    ESP_LOGI(TAG, "%s: compiled before it is laid out, the view closed", path.c_str());
    bool wasClosed = closed;
    closeView();
    bool compiled = fileParser->compileNeeded(path);
    // Never asked for again: a chapter the compiler could not compile is read from the book.
    if (!compiled) Compiled::refuse(path);
    if (!wasClosed) openView();
    ESP_LOGI(TAG, "%s: %s in %lld ms", path.c_str(), compiled ? "compiled" : "refused, read from the book",
             (long long)((esp_timer_get_time() - from) / 1000));
}

template <typename F> auto Reader::withCompiled(F &&work) -> decltype(work())
{
    for (;;) {
        try {
            return work();
        } catch (const Compiled::Needed &needed) {
            compileNeeded(needed.path);
        }
    }
}

void Reader::close()
{
    closed = false;   // the book's page data is let go anyway
    compiledAll = false;
    fileParser.reset();
    if (book) Device::getInstance().bookHandler->release(book);
    book = nullptr;
    std::string().swap(currentBookPath);   // the book's mode's, which the reader outlives
    Image::forgetDithered();
    // A reader made only to count a book's pages has no renderer.
    if (renderer) renderer->fontHandler.closeBook();
}

void Reader::doWhileListening(std::function<void()> func)
{
    Device::getInstance().clearButtonLatches();
    Device::getInstance().setLatchTimeOut(100000);

    func();
    Device::getInstance().clearDoubleTap();
    Device::getInstance().clearButtonLatches();
    Device::getInstance().setLatchTimeOut(100000);
}

// Lay out a spread beside the one shown (offset 2 or -2) into the next or previous buffers,
// giving way to a press: one waiting stops the layout, and the spread is laid out when a turn
// comes to it. Returns whether it is ready.
bool Reader::prerender(int offset)
{
    if (!leftPageFrameBufferNext) return false;   // nowhere to lay it out (a board of one page)
    bool next = offset > 0;
    fileParser->giveWayToInput = true;
    bool ready = renderPages(next ? leftPageFrameBufferNext : leftPageFrameBufferPrevious,
                             next ? rightPageFrameBufferNext : rightPageFrameBufferPrevious, next ? 2 : 0, offset);
    fileParser->giveWayToInput = false;
    (next ? nextReady : previousReady) = ready;
    if (!ready) ESP_LOGI(TAG, "the %s spread is left for later: a press is waiting", next ? "next" : "previous");
    return ready;
}

// Turns that found their spread laid out ahead (hits) or laid it out then (misses).
static CacheStats::Counter prerenderStats("prerendered spreads");

bool Reader::renderPages(unsigned char* leftPageFrameBuffer,unsigned char* rightPageFrameBuffer,int pageCacheIndex,int offset)
{
    if (BOARD_PSRAM) return renderPagesOnce(leftPageFrameBuffer, rightPageFrameBuffer, pageCacheIndex, offset);
    openView();
    // A picture decoded in the layout decoded beside the chapter's parse and style sheets,
    // which left the X3 4 KB at Programming Rust's cover; converted after, it has the room
    // they held.
    Image::Deferring deferring;
    bool ready = withCompiled([&] { return renderPagesOnce(leftPageFrameBuffer, rightPageFrameBuffer, pageCacheIndex, offset); });
    if (!Image::owing()) return ready;
    {
        // The frame lent while they are converted, as the spread is drawn again after from its
        // start: a picture read from the book is inflated twice, out of the zip and as a
        // PNG, each inflater's window up to 32 KB, which the heap alone could not give
        // (Programming Rust's chapter 21 on the X3: its pictures were left out).
        FrameLoan loan;
        Image::convertOwed();
    }
    return withCompiled([&] { return renderPagesOnce(leftPageFrameBuffer, rightPageFrameBuffer, pageCacheIndex, offset); });
}

bool Reader::renderPagesOnce(unsigned char* leftPageFrameBuffer,unsigned char* rightPageFrameBuffer,int pageCacheIndex,int offset)
{
    Memory::NoAllocation noAllocation("present");
    // Each spread's layout is timed, for measuring opening and turning (tools/cache-test).
    int64_t from = esp_timer_get_time();
    // A spread laid out ahead gives way to a press waiting, even before its chapter is counted.
    auto givingWay = [&]() { return fileParser->giveWayToInput && Device::getInstance().inputPending(); };
    if(givingWay()) return false;
    // No page is drawn from an estimate. A spread in a chapter still estimated is laid out
    // from that chapter as far as it, numbered from the chapter's start (in italics while the
    // chapters before are estimated, and moved with the position as they are counted), the
    // chapter's estimate raised to cover it, rather than after the whole chapter is counted
    // (entering a long chapter waited for its count, 25.9 s in Golestan). A neighboring spread
    // is found from the reading position's chapter, and one that runs past an estimated
    // chapter's end (it ends before the spread's right page) has its chapter counted first, as
    // only the real count says where the next chapter begins.
    int position = book->currentPage;
    bool drawn = false;
    auto estimated = [&](int chapter) {
        return chapter < (int)book->chapterEstimated.size() && book->chapterEstimated[chapter];
    };
    // A chapter that ran out is counted, and the spread looked for in the next, as laid out.
    for(int tries = 0; !drawn && book->pagesEstimated() && tries < 3; tries++)
    {
        int chapter = fileParser->getCurrentChapter(book->currentPage);
        if(!estimated(chapter)) chapter = fileParser->getCurrentChapter(book->currentPage + offset);
        if(!estimated(chapter)) break;
        int laid = fileParser->renderInEstimatedChapter(book->currentPage + offset, leftPageFrameBuffer, rightPageFrameBuffer,
                                                        pageCacheIndex, chapter);
        if(laid < 0) return false;
        drawn = laid > 0;
        if(drawn || chapter != fileParser->getCurrentChapter(book->currentPage)) break;
        // Turns may have taken the position past the chapter's real end, which its count
        // would keep it within: they go on into the chapters after it, as far past the
        // chapter's start as they went.
        int into = book->currentPage - fileParser->getCurrentPageAbsolute(chapter, 0);
        bool counted = fileParser->countChapter(chapter, fileParser->giveWayToInput);
        if(givingWay()) return false;
        if(!counted) break;
        if(!offset && into >= 0)
            book->currentPage = spreadOf(std::min(fileParser->getCurrentPageAbsolute(chapter, 0) + into,
                                                  std::max(0, book->totalPageCount - 1)));
    }
    for(int tries = 0; !drawn && book->pagesEstimated() && tries < (int)book->chapterPageCounts.size(); tries++)
    {
        int chapter = fileParser->getCurrentChapter(book->currentPage + offset);
        if(chapter >= (int)book->chapterEstimated.size() || !book->chapterEstimated[chapter]) break;
        if(book->currentPage + offset == book->locatedPage) break;   // known to be there
        fileParser->countChapter(chapter, fileParser->giveWayToInput);
        if(givingWay()) return false;
    }
    // A count that moved the reading position leaves the spread laid out on its other side
    // as it was numbered before.
    if(offset && book->currentPage != position) (offset > 0 ? previousReady : nextReady) = false;
    int page = book->currentPage + offset;
    if(drawn || fileParser->renderPageToBuffers(page,leftPageFrameBuffer,rightPageFrameBuffer,pageCacheIndex))
    {
        ESP_LOGI(TAG, "timing: spread at page %d (offset %d) laid out in %lld ms", page, offset,
                 (long long)((esp_timer_get_time() - from) / 1000));
        // Numbers that rest on estimates are set in italics.
        bool pageEstimated = !book->pagesKnownBefore(fileParser->getCurrentChapter(page));
        this->renderer->drawPageOverlay(leftPageFrameBuffer,page+1,book->totalPageCount,pageEstimated,book->pagesEstimated());
        if(BOARD_PAGES > 1) this->renderer->drawPageOverlay(rightPageFrameBuffer,page+2,book->totalPageCount,pageEstimated,book->pagesEstimated());
        if(checkBookMark()) renderer->drawBookMark(statusPage(leftPageFrameBuffer, rightPageFrameBuffer),true);
        return true;
    }
    return false;
}

void Reader::showBookMarkChange()
{
    if(checkBookMark()) renderer->drawBookMark(shownStatusPage(),true);
    else
    {
        renderPages(leftPageFrameBuffer, rightPageFrameBuffer, 1);
        if(!fileParser->blockPageOverlay()) renderer->drawBattery(shownStatusPage(),Device::getInstance().getBatteryPercentage());
    }
}

void Reader::refreshStatus()
{
    openView();
    if(owed != Owed::None) return;   // drawn with what is owed
    if(!fileParser || fileParser->blockPageOverlay()) return;
    int level = Device::getInstance().getBatteryPercentage();
    for(unsigned char *page : {shownStatusPage(), statusPage(leftPageFrameBufferNext, rightPageFrameBufferNext),
                               statusPage(leftPageFrameBufferPrevious, rightPageFrameBufferPrevious)})
        if(page) renderer->drawBattery(page, level);
    // A few pixels change, so no full refresh is owed for it.
    bool owed = renderer->epd.idleRefreshPending;
    renderer->epd.deferFullRefresh = true;
    renderer->epd.DisplayPicturePartial(BOARD_PAGES == 1, shownStatusPage(), 0, 0, EPD_HEIGHT, EPD_WIDTH);
    renderer->epd.deferFullRefresh = false;
    renderer->epd.idleRefreshPending = owed;
}

// Whether the shown spread's pictures call for a full update, as they and the spread before
// them are compared: pictures covering a quarter of a page or more, as a turn leaves a faint
// ghost of a large picture, but small ones, such as initials and ornaments, turn cleanly.
bool Reader::pictureRefresh() const
{
    return fileParser->pageImagePixels[1] * 4 >= (long)EPD_WIDTH * EPD_HEIGHT;
}

// Whether this update is to be full for pictures: leaving a spread with large pictures, which
// a turn would leave a ghost of, or, with grayPictureEntry, arriving at one too.
bool Reader::needsPictureRefresh() const
{
    bool now = pictureRefresh();
    if (!grayPictureEntry) return imagePreviouslyPresent;
    return imagePreviouslyPresent != now || now;
}

void Reader::openPage()
{
    openView();
    // Spreads begin on even pages, whichever page a chapter or an entry begins on.
    if (book) book->currentPage = spreadOf(book->currentPage);
    owe(Owed::Open);
}

// Record what the screen owes, keeping the most asked for: turns, as they add up, are drawn
// from the spreads laid out beside the one shown when they come to one spread; a spread laid
// out afresh covers them. Unless the main loop is acting on input, it is drawn at once.
void Reader::owe(Owed what)
{
    owed = std::max(owed, what);
    if (Device::getInstance().deferDraws) Device::getInstance().drawOwed = true;
    else drawOwed();
}

void Reader::settle()
{
    if (owed != Owed::None) drawOwed();
}

// A turn pressed while the panels showed the last one stopped that turn's prerendering of the
// spread beyond, and was drawn once they were done: laid out (0.47 s for prose on the device)
// only then, its update after. Its spread is laid out while they update instead. The reading
// position has already moved by the turns owed; the spread is the one beside the shown.
void Reader::prepareOwed()
{
    openView();
    if (!book || state != State::Reading || owed != Owed::Turn || shownStale) return;
    if (turnsOwed != 1 && turnsOwed != -1) return;
    if (!leftPageFrameBufferNext) return;
    if (turnsOwed > 0 ? nextReady : previousReady) return;
    int offset = BOARD_PAGES * turnsOwed;
    book->currentPage -= offset;
    prerender(offset);
    book->currentPage += offset;
}

void Reader::dropOwed()
{
    shownStale |= turnsOwed != 0;
    owed = Owed::None;
    turnsOwed = 0;
}

void Reader::drawOwed()
{
    openView();
    Owed what = owed;
    int turns = turnsOwed;
    if (!book || Device::getInstance().state != Device::State::Reading) { dropOwed(); return; }
    if (what == Owed::Menu) {
        owed = Owed::None;
        if (state == State::BookMarkMenu && bookMarkMenuHandler) doWhileListening([&]() {bookMarkMenuHandler->drawMenu();});
        return;
    }
    if (state != State::Reading) { dropOwed(); return; }
    owed = Owed::None;
    turnsOwed = 0;
    if (what == Owed::None) return;
    if (what == Owed::Turn && !shownStale) {
        if (turns == 0) return;   // turned back to the spread shown
        // Without spreads laid out ahead, a turn lays its page out where it is shown.
        if ((turns == 1 || turns == -1) && leftPageFrameBufferNext) {
            // From the spread shown to the one laid out beside it.
            book->currentPage -= BOARD_PAGES * turns;
            if (turns > 0) showNext();
            else showPrevious();
            return;
        }
    }
    showPage();
}

void Reader::showPage()
{
    Memory::NoAllocation noAllocation("present");
    openView();
    shownStale = false;
    Device::getInstance().clearButtonLatches();
    Device::getInstance().setLatchTimeOut(100000);
    int64_t from = esp_timer_get_time();
    renderPages(leftPageFrameBuffer, rightPageFrameBuffer,1);
    PROFILE_LOG(TAG, "timing: spread laid out in %lld ms", (long long)((esp_timer_get_time() - from) / 1000));
    profileReport("spread");
    if(needsPictureRefresh()) renderer->epd.forceRefresh();
    imagePreviouslyPresent=pictureRefresh();
    if(!fileParser->blockPageOverlay()) renderer->drawBattery(shownStatusPage(),Device::getInstance().getBatteryPercentage());
    // The spread replaces the opening notice, whose progress bar must not be drawn again
    // while the spreads beside it are laid out: in gray, its redraw sends the notice's whole
    // left page.
    Device::getInstance().notificationHandler->endIndexing();
    this->renderer->epd.DisplayPictureBoth(
        leftPageFrameBuffer,
        rightPageFrameBuffer,
        [this]() {
            nextReady = previousReady = false;
            int64_t from = esp_timer_get_time();
            prerender(BOARD_PAGES);
            int64_t next = esp_timer_get_time();
            profileReport("next spread");
            if (book->currentPage >= BOARD_PAGES) prerender(-BOARD_PAGES);
            profileReport("previous spread");
            PROFILE_LOG(TAG, "timing: next spread laid out in %lld ms, previous in %lld ms",
                     (long long)((next - from) / 1000), (long long)((esp_timer_get_time() - next) / 1000));
        }
    );
    book->currentPageElementIndex = fileParser->pageElementIndex[1]; //store what chapter and html element the current page is at
    book->currentPageChapterIndex = fileParser->pageChapterIndex[1];
    ESP_LOGD(TAG, "image present array: %d %d %d",
         static_cast<int>(fileParser->pageImagePresent[0]),
         static_cast<int>(fileParser->pageImagePresent[1]),
         static_cast<int>(fileParser->pageImagePresent[2]));
    
}

// Where a double press stops: each chapter file's start, and each table of contents entry's
// page, so a book of a few files of several chapters each goes chapter by chapter. The
// entries of the files around the reading position are looked for first if they have not
// been (their files counted); the others stand at their files' starts until then. Spreads
// begin on even pages.
std::vector<int> Reader::chapterStops()
{
    openView();
    std::vector<int> stops;
    for(size_t chapter = 0; chapter < book->chapterPageCounts.size(); chapter++)
        stops.push_back(spreadOf(fileParser->getCurrentPageAbsolute(chapter, 0)));
    int here = fileParser->getCurrentChapter(book->currentPage);
    int before = book->currentPage > 0 ? fileParser->getCurrentChapter(book->currentPage - 1) : here;
    for(int i = 0; i < fileParser->getTOCLength(); i++)
    {
        int chapter = fileParser->getChapterIndexFromTOCindex(i);
        int page = withCompiled([&] { return fileParser->tocEntryPage(i, chapter == here || chapter == before); });
        if(page >= 0) stops.push_back(spreadOf(page));
    }
    std::sort(stops.begin(), stops.end());
    stops.erase(std::unique(stops.begin(), stops.end()), stops.end());
    return stops;
}

void Reader::nextChapter()
{
    std::vector<int> stops = chapterStops();
    auto next = std::upper_bound(stops.begin(), stops.end(), book->currentPage);
    if(next != stops.end() && *next < book->totalPageCount) book->currentPage = *next;
    openPage();
}

void Reader::openChapter(int chapter)
{
    openView();
    if(chapter < 0 || chapter >= (int)book->chapterPageCounts.size()) return;
    book->currentPage = fileParser->getCurrentPageAbsolute(chapter,0);
    openPage();
}

void Reader::prevChapter()
{
    std::vector<int> stops = chapterStops();
    auto at = std::lower_bound(stops.begin(), stops.end(), book->currentPage);
    book->currentPage = at == stops.begin() ? 0 : *(at - 1);
    openPage();
}

// The table of contents entry the page is in: the last whose page is not after it.
int Reader::tocIndexAt(int page)
{
    openView();
    int found = 0, foundPage = -1;
    for(int i = 0; i < fileParser->getTOCLength(); i++)
    {
        int at = spreadOf(fileParser->tocEntryPage(i, false));
        if(at <= page && at >= foundPage) { found = i; foundPage = at; }
    }
    return found;
}

void Reader::showNext()
{
    Device::getInstance().clearButtonLatches();
    Device::getInstance().setLatchTimeOut(100000);
    // The next spread, if a press stopped its prerendering, is laid out now.
    if(nextReady) prerenderStats.hit();
    else
    {
        prerenderStats.miss();
        renderPages(leftPageFrameBufferNext, rightPageFrameBufferNext, 2, BOARD_PAGES);
    }
    book->currentPage += BOARD_PAGES;


    if(!fileParser->blockPageOverlay()) renderer->drawBattery(statusPage(leftPageFrameBufferNext, rightPageFrameBufferNext),Device::getInstance().getBatteryPercentage());
    ESP_LOGD(TAG, "image present array: %d %d %d",
         static_cast<int>(fileParser->pageImagePresent[0]),
         static_cast<int>(fileParser->pageImagePresent[1]),
         static_cast<int>(fileParser->pageImagePresent[2]));
    std::rotate(fileParser->pageChapterIndex.begin(), fileParser->pageChapterIndex.begin() + 1, fileParser->pageChapterIndex.end());
    std::rotate(fileParser->pageElementIndex.begin(), fileParser->pageElementIndex.begin() + 1, fileParser->pageElementIndex.end());
    std::rotate(fileParser->pageImagePresent.begin(), fileParser->pageImagePresent.begin() + 1, fileParser->pageImagePresent.end());
    std::rotate(fileParser->pageImagePixels.begin(), fileParser->pageImagePixels.begin() + 1, fileParser->pageImagePixels.end());
    std::rotate(fileParser->pageRightElement.begin(), fileParser->pageRightElement.begin() + 1, fileParser->pageRightElement.end());
    std::rotate(fileParser->pageRightOffset.begin(), fileParser->pageRightOffset.begin() + 1, fileParser->pageRightOffset.end());
    std::rotate(fileParser->pageRightForced.begin(), fileParser->pageRightForced.begin() + 1, fileParser->pageRightForced.end());
    std::rotate(fileParser->pageRightBidi.begin(), fileParser->pageRightBidi.begin() + 1, fileParser->pageRightBidi.end());
    std::rotate(fileParser->pageRightParagraph.begin(), fileParser->pageRightParagraph.begin() + 1, fileParser->pageRightParagraph.end());
    std::rotate(fileParser->pageRightChapter.begin(), fileParser->pageRightChapter.begin() + 1, fileParser->pageRightChapter.end());
    if(needsPictureRefresh()) 
    {
        if(Device::getInstance().deviceSettings.smartImageDetect)
        {
            if( (100*abs(countBlackPixels(leftPageFrameBufferNext)-countBlackPixels(leftPageFrameBuffer)))/PAGE_PIXELS>15 ||  
            (100*abs(countBlackPixels(rightPageFrameBufferNext)-countBlackPixels(rightPageFrameBuffer)))/PAGE_PIXELS>15) //if the image is small and the overall page blackness level doesn't change too much, we don't need a full refresh
            {
                renderer->epd.forceRefresh();
            }
        }
        else   
        {
            renderer->epd.forceRefresh();
        }
    }
    imagePreviouslyPresent=pictureRefresh();

    this->renderer->epd.DisplayPictureBoth(
        leftPageFrameBufferNext,
        rightPageFrameBufferNext,
        [this]() {
            memcpy(leftPageFrameBufferPrevious, leftPageFrameBuffer, FRAME_BYTES);
            memcpy(rightPageFrameBufferPrevious, rightPageFrameBuffer, FRAME_BYTES);
            memcpy(leftPageFrameBuffer, leftPageFrameBufferNext, FRAME_BYTES);
            memcpy(rightPageFrameBuffer, rightPageFrameBufferNext, FRAME_BYTES);
            previousReady = true;   // the spread just left
            prerender(BOARD_PAGES);
        }
    );
    book->currentPageElementIndex = fileParser->pageElementIndex[1]; //store what chapter and html element the current page is at
    book->currentPageChapterIndex = fileParser->pageChapterIndex[1];
    ESP_LOGD(TAG, "image present array: %d %d %d",
         static_cast<int>(fileParser->pageImagePresent[0]),
         static_cast<int>(fileParser->pageImagePresent[1]),
         static_cast<int>(fileParser->pageImagePresent[2]));

}

void Reader::showPrevious()
{
    Device::getInstance().clearButtonLatches();
    Device::getInstance().setLatchTimeOut(100000);
    {
        // The previous spread, if a press stopped its prerendering, is laid out now.
        if(previousReady) prerenderStats.hit();
        else
        {
            prerenderStats.miss();
            renderPages(leftPageFrameBufferPrevious, rightPageFrameBufferPrevious, 0, -BOARD_PAGES);
        }
        book->currentPage -= BOARD_PAGES;
        if(!fileParser->blockPageOverlay()) renderer->drawBattery(statusPage(leftPageFrameBufferPrevious, rightPageFrameBufferPrevious),Device::getInstance().getBatteryPercentage());
        ESP_LOGD(TAG, "image present array: %d %d %d",
         static_cast<int>(fileParser->pageImagePresent[0]),
         static_cast<int>(fileParser->pageImagePresent[1]),
         static_cast<int>(fileParser->pageImagePresent[2]));
        std::rotate(fileParser->pageChapterIndex.begin(), fileParser->pageChapterIndex.begin() + 2, fileParser->pageChapterIndex.end());
        std::rotate(fileParser->pageElementIndex.begin(), fileParser->pageElementIndex.begin() + 2, fileParser->pageElementIndex.end());
        std::rotate(fileParser->pageImagePresent.begin(), fileParser->pageImagePresent.begin() + 2, fileParser->pageImagePresent.end());
        std::rotate(fileParser->pageImagePixels.begin(), fileParser->pageImagePixels.begin() + 2, fileParser->pageImagePixels.end());
        std::rotate(fileParser->pageRightElement.begin(), fileParser->pageRightElement.begin() + 2, fileParser->pageRightElement.end());
        std::rotate(fileParser->pageRightOffset.begin(), fileParser->pageRightOffset.begin() + 2, fileParser->pageRightOffset.end());
        std::rotate(fileParser->pageRightForced.begin(), fileParser->pageRightForced.begin() + 2, fileParser->pageRightForced.end());
        std::rotate(fileParser->pageRightBidi.begin(), fileParser->pageRightBidi.begin() + 2, fileParser->pageRightBidi.end());
        std::rotate(fileParser->pageRightParagraph.begin(), fileParser->pageRightParagraph.begin() + 2, fileParser->pageRightParagraph.end());
    std::rotate(fileParser->pageRightChapter.begin(), fileParser->pageRightChapter.begin() + 2, fileParser->pageRightChapter.end());
        
        if(needsPictureRefresh()) 
        {
            if(Device::getInstance().deviceSettings.smartImageDetect)
            {
                if( (100*abs(countBlackPixels(leftPageFrameBufferPrevious)-countBlackPixels(leftPageFrameBuffer)))/PAGE_PIXELS>15 ||  
                (100*abs(countBlackPixels(rightPageFrameBufferPrevious)-countBlackPixels(rightPageFrameBuffer)))/PAGE_PIXELS>15) //if the image is small and the overall page blackness level doesn't change too much, we don't need a full refresh
                {
                    renderer->epd.forceRefresh();
                }    
            }
            else
            {
                renderer->epd.forceRefresh();
            } 
        }
        imagePreviouslyPresent=pictureRefresh();

        this->renderer->epd.DisplayPictureBoth(
            leftPageFrameBufferPrevious,
            rightPageFrameBufferPrevious,
            [this]() {
                memcpy(leftPageFrameBufferNext, leftPageFrameBuffer, FRAME_BYTES);
                memcpy(rightPageFrameBufferNext, rightPageFrameBuffer, FRAME_BYTES);
                memcpy(leftPageFrameBuffer, leftPageFrameBufferPrevious, FRAME_BYTES);
                memcpy(rightPageFrameBuffer, rightPageFrameBufferPrevious, FRAME_BYTES);
                nextReady = true;   // the spread just left
                previousReady = false;
                if(book->currentPage>=BOARD_PAGES) prerender(-BOARD_PAGES);
            }
        );
        book->currentPageElementIndex = fileParser->pageElementIndex[1]; //store what chapter and html element the current page is at
        book->currentPageChapterIndex = fileParser->pageChapterIndex[1];
        ESP_LOGD(TAG, "image present array: %d %d %d",
         static_cast<int>(fileParser->pageImagePresent[0]),
         static_cast<int>(fileParser->pageImagePresent[1]),
         static_cast<int>(fileParser->pageImagePresent[2]));
    }
}

// Paginating a book: every chapter estimated, the chapters before the reading position's
// counted, then the position found in its chapter, laid out only that far, so the book
// opens; its chapter is counted when the next spread is drawn, and the rest by
// paginateInBackground.
void Reader::indexPages(void)
{
    openView();
    fileParser->beginIndexing();
    if(!book->pagesEstimated()) return;
    int chapter = std::clamp(book->currentPageChapterIndex, 0, (int)book->chapterPageCounts.size() - 1);
    withCompiled([&] { countChaptersBefore(chapter, true); });
    withCompiled([&] { fileParser->locatePosition(chapter); });
    fileParser->progressFrom = 0;
    fileParser->progressSpan = 100;
}

// The chapters before the reading position's still estimated, counted before the book is
// shown. Counted later, while it is read, each would renumber the pages being read, and one
// whose count is odd (a chapter may begin on the next page) moves every page after it to the
// other side of its spread, so a turn would show a page again on the other side. The opening
// notice's bar runs over them all, and the position's chapter when locating follows.
void Reader::countChaptersBefore(int chapter, bool locating)
{
    if(!book->pagesEstimated()) return;
    int remaining = 0;
    for(int k = 0; k < chapter && k < (int)book->chapterEstimated.size(); k++)
        if(book->chapterEstimated[k]) remaining++;
    int parts = remaining + (locating ? 1 : 0);
    int done = 0;
    for(int k = 0; k < chapter && book->pagesEstimated() && k < (int)book->chapterEstimated.size(); k++)
    {
        if(!book->chapterEstimated[k]) continue;
        fileParser->progressFrom = 100 * done / std::max(1, parts);
        fileParser->progressSpan = 100 / std::max(1, parts);
        fileParser->countChapter(k, false);
        done++;
    }
    fileParser->progressFrom = 100 * done / std::max(1, parts);
    fileParser->progressSpan = 100 - fileParser->progressFrom;
    if(remaining) ESP_LOGI(TAG, "counted the %d chapters before the reading position's", remaining);
}

// For a host following the device: "busy:" as a book's background pagination starts and
// "done:" once it has nothing more to do.
bool Reader::paginateInBackground()
{
    static const Book *reported = nullptr;
    // Counting that runs out of memory stops for the book, which goes on being read with
    // the estimates it has, rather than the book being closed as the main loop would. The
    // pages' starts recorded may belong to a chapter left half counted, so they are dropped,
    // and spreads are laid out from their chapters' starts instead.
    static const Book *givenUp = nullptr;
    if(book && book == givenUp) return false;
    bool more;
    int position = book ? book->currentPage : 0;
    try {
        openView();
        more = withCompiled([&] { return paginateStep(); });
        // A count that moved the reading position leaves the spreads laid out beside it
        // numbered, and perhaps split, as before: they are laid out again when turned to.
        if(book && book->currentPage != position) nextReady = previousReady = false;
    } catch (const std::bad_alloc &) {
        Memory::report("background pagination", "out of memory; the rest of the book stays estimated");
        givenUp = book;
        if(book && !book->pageStarts.kept()) book->pageStarts.clear();
        if(book) decltype(book->resumes)().swap(book->resumes);
        if(reported == book && book) ESP_LOGI(TAG, "done: paginating %s", book->title.c_str());
        reported = nullptr;
        return false;
    }
    if(more && reported != book) {
        reported = book;
        ESP_LOGI(TAG, "busy: paginating %s", book->title.c_str());
    }
    if(!more && reported == book && book) {
        reported = nullptr;
        ESP_LOGI(TAG, "done: paginating %s", book->title.c_str());
    }
    return more;
}

bool Reader::compileAhead()
{
    // Compiling that runs out of memory stops for the book; its chapters are compiled as they
    // are opened instead.
    static const Book *givenUp = nullptr;
    if(!book || !fileParser || book == givenUp || compiledAll || state != State::Reading) return false;
    if(!closed) compileFrom = fileParser->getCurrentChapter(book->currentPage);
    closeView();
    try {
        bool more = fileParser->compileAhead(compileFrom);
        compiledAll = !more;
        return more;
    } catch (const std::bad_alloc &) {
        Memory::report("compiling ahead", "out of memory; the book's chapters are compiled as they are opened");
        givenUp = book;
        return false;
    }
}

bool Reader::paginateStep()
{
    if(!book || !fileParser) return false;
    if(!book->pagesEstimated())
    {
        // Every chapter counted: the pages' starts of the chapter being read and the next,
        // when this session has not laid them out, so turning through them is quick. A text
        // or comic book records none, and its "count" did nothing and found more to do, for
        // as long as the book was open: the main loop never rested.
        if(!fileParser->recordsPageStarts()) return false;
        int from = fileParser->getCurrentChapter(book->currentPage);
        for(int chapter = from; chapter <= from + 1 && chapter < (int)book->chapterPageCounts.size(); chapter++)
        {
            if(book->chapterPageCounts[chapter] <= 2) continue;   // one spread: drawn from its start anyway
            if(!book->pageStarts.empty(chapter)) continue;
            fileParser->countChapter(chapter, true);
            return true;
        }
        return false;
    }
    int chapters = (int)book->chapterEstimated.size();
    int from = fileParser->getCurrentChapter(book->currentPage);
    int chapter = -1;
    for(int k = 0; k < chapters && chapter < 0; k++)
        if(book->chapterEstimated[(from + k) % chapters]) chapter = (from + k) % chapters;
    if(chapter < 0) return false;
    bool counted = fileParser->countChapter(chapter, true);
    // Still estimated, its count ran out of memory: counting the book stops, as it would
    // only run out again (paginateInBackground).
    if(counted && chapter < (int)book->chapterEstimated.size() && book->chapterEstimated[chapter]) throw std::bad_alloc();
    // The record is saved as chapters are counted, so a book closed half-counted carries on
    // where it stopped; at most every ten seconds, as each save writes the card.
    static int64_t savedAt = 0;
    int64_t now = esp_timer_get_time();
    if(counted && (!book->pagesEstimated() || now - savedAt >= 10000000))
    {
        savedAt = now;
        Device::getInstance().bookHandler->saveBook(book);
        if(!book->pagesEstimated()) ESP_LOGI(TAG, "paginated: %d pages", book->totalPageCount);
    }
    // With every chapter counted, the pages' starts are still to record (the branch above).
    return true;
}

void Reader::addBookMark()
{
    openView();
    for(int i=0;i<book->bookMarks.size();i++)
    {
        if(book->bookMarks[i].pageIndex==book->currentPage)
        {
            book->bookMarks.erase(book->bookMarks.begin() + i);
            return;
        }
    }

    book->bookMarks.push_back(Book::BookMark(book->currentPage,fileParser->pageChapterIndex[1],fileParser->pageElementIndex[1])); //store the data on the current bookmark
}

bool Reader::checkBookMark()
{
    openView();
    for(int i=0;i<book->bookMarks.size();i++)
    {
        if(book->bookMarks[i].pageIndex==book->currentPage)
        {
            return true;
        }
    }
    return false;
}

int Reader::findCurrentBookMarkIndex()
{
    openView();
    for(int i=0;i<book->bookMarks.size();i++)
    {
        if(book->bookMarks[i].pageIndex==book->currentPage)
        {
            return i;
        }
    }
    return -1;
}

bool Reader::previewRightPage(unsigned char *buffer)
{
    openView();
    int chapter = fileParser->pageRightChapter[1] >= 0 ? fileParser->pageRightChapter[1] : fileParser->pageChapterIndex[1];
    return fileParser->renderPreview(chapter, fileParser->pageRightElement[1],
                                     fileParser->pageRightOffset[1], fileParser->pageRightForced[1],
                                     fileParser->pageRightBidi[1], fileParser->pageRightParagraph[1], buffer);
}

// Leave the book for Book settings, which return to it.
void Reader::openBookSettings()
{
    openView();
    Device::getInstance().state=Device::State::Menu;
    Device::getInstance().bookHandler->saveBook(book);
    Device::getInstance().saveAppState();
    Device::getInstance().menuHandler->openBookSettings(book);
}

bool Reader::bookMenuItemHasList() const
{
    if (state != State::BookMarkMenu || !bookMarkMenuHandler) return false;
    auto id = bookMarkMenuHandler->menuElements[bookMarkMenuHandler->currentMenuElementIndex].ID;
    return id == BookMarkMenuHandler::MenuElementID::GotoChapter || id == BookMarkMenuHandler::MenuElementID::GotoMark;
}

bool Reader::bookMenuListOpen() const
{
    return state == State::BookMarkMenu && bookMarkMenuHandler && bookMarkMenuHandler->listOpen;
}

void Reader::setBookMenuListOpen(bool open)
{
    if (state != State::BookMarkMenu || !bookMarkMenuHandler) return;
    bookMarkMenuHandler->listOpen = open;
    owe(Owed::Menu);
}

void Reader::closeBookMenu()
{
    if (state != State::BookMarkMenu) return;
    state = State::Reading;
    delete bookMarkMenuHandler; bookMarkMenuHandler = nullptr;
    renderer->epd.forceRefresh();
    openPage();
}

void Reader::rightButtonAction() //the right and left buttons are no longer used
{
    // if(state==State::Reading)
    // {
    //     //Device::buzz();
    //     nextChapter();
    //     //Device::getInstance().bookHandler->saveBook(book);
    // }
    // //Device::buzz();
}

void Reader::leftButtonAction()
{
    // if(state==State::Reading)
    // {
    //     //Device::buzz();
    //     prevChapter();
    //     //Device::getInstance().bookHandler->saveBook(book);
    // }
    // //Device::buzz();
}

void Reader::upButtonAction()
{
    openView();
    if(state==State::Reading)
    {
        settle();   // the menu is drawn over the spread shown
        state = State::BookMarkMenu;
        bookMarkMenuHandler = new BookMarkMenuHandler(book,renderer,fileParser.get(),leftPageFrameBuffer,rightPageFrameBuffer);
        bookMarkMenuHandler->bookMarkOnPage = checkBookMark();
        //bookMarkMenuHandler->currentTocIndex = epub->get_toc_index_for_spine_index(getCurrentChapter(book->currentPage));
        bookMarkMenuHandler->currentTocIndex = tocIndexAt(book->currentPage);
        bookMarkMenuHandler->selectedBookMarkIndex = findCurrentBookMarkIndex();
        owe(Owed::Menu);
    }
    else if(state==State::BookMarkMenu)
    {
        bookMarkMenuHandler->moveVertical(-1, ARROW_UP_BUTTON);
        owe(Owed::Menu);
    }
}

void Reader::downButtonAction()
{
    openView();
    if(state==State::Reading)
    {
        settle();   // the mark is drawn on the spread shown
        addBookMark();
        showBookMarkChange();
        this->renderer->epd.DisplayPictureBoth(leftPageFrameBuffer,rightPageFrameBuffer);
        //Device::getInstance().bookHandler->saveBook(book);
    }
    else if(state==State::BookMarkMenu)
    {
        //Device::buzz();
        // if(bookMarkMenuHandler->selectedBookMarkIndex<  static_cast<int>(book->bookMarks.size())-1) bookMarkMenuHandler->selectedBookMarkIndex++;
        // bookMarkMenuHandler->drawMenu();
        if(bookMarkMenuHandler->menuElements[bookMarkMenuHandler->currentMenuElementIndex].ID==BookMarkMenuHandler::MenuElementID::GotoChapter || bookMarkMenuHandler->menuElements[bookMarkMenuHandler->currentMenuElementIndex].ID==BookMarkMenuHandler::MenuElementID::GotoMark)
        {
            bookMarkMenuHandler->moveVertical(1, ARROW_DOWN_BUTTON);
            owe(Owed::Menu);
        }
        else
        {
            state = State::Reading;
            delete bookMarkMenuHandler; bookMarkMenuHandler = nullptr;
            openPage();
        }

    }

}

// A page button turns a page; pressed twice quickly (Device settings' "Double press"), it
// moves to the next chapter, or back to the start of this one (the one before, from its
// start), from the page the first press turned from. Page Up and Page Down on a keyboard
// jump from where the reader is.
void Reader::turnPage(bool forward)
{
    openView();
    Device &device = Device::getInstance();
    if(device.doubleTapDetected)
    {
        if(!device.pageKey && turnedFrom >= 0) book->currentPage = turnedFrom;
        device.clearDoubleTap();
        turnedFrom = -1;
        if(forward) nextChapter();
        else prevChapter();
        return;
    }
    turnedFrom = book->currentPage;
    // Past the last spread, or before the first, the book's menu opens.
    if(forward ? book->currentPage >= book->totalPageCount - BOARD_PAGES : book->currentPage < BOARD_PAGES) middleButtonAction();
    else
    {
        book->currentPage += forward ? BOARD_PAGES : -BOARD_PAGES;
        turnsOwed += forward ? 1 : -1;
        owe(Owed::Turn);
    }
    device.clearDoubleTap();
    device.monitorDoubleTap(forward ? PAGE_RIGHT_BUTTON : PAGE_LEFT_BUTTON);
}

void Reader::leftPageAction()
{
    openView();
    if(state==State::Reading)
    {
        turnPage(false);
    }
    else if(state==State::BookMarkMenu)
    {
        //Device::buzz();
        bookMarkMenuHandler->currentMenuElementIndex-=1;
        bookMarkMenuHandler->listOpen = BOARD_PAGES > 1;   // another item's list opens when it is chosen
        if(bookMarkMenuHandler->currentMenuElementIndex<0) bookMarkMenuHandler->currentMenuElementIndex=bookMarkMenuHandler->menuElements.size()-1;
        if(bookMarkMenuHandler->menuElements[bookMarkMenuHandler->currentMenuElementIndex].ID==BookMarkMenuHandler::MenuElementID::GotoChapter) bookMarkMenuHandler->currentVerticalElementIndex = bookMarkMenuHandler->currentTocIndex+1;
        else bookMarkMenuHandler->currentVerticalElementIndex = 0;
        owe(Owed::Menu);
    }
}

void Reader::rightPageAction()
{
    openView();
    if(state==State::Reading)
    {
        turnPage(true);
    }
    else if(state==State::BookMarkMenu)
    {
        //Device::buzz();
        bookMarkMenuHandler->currentMenuElementIndex+=1;
        bookMarkMenuHandler->listOpen = BOARD_PAGES > 1;
        if(bookMarkMenuHandler->currentMenuElementIndex>bookMarkMenuHandler->menuElements.size()-1) bookMarkMenuHandler->currentMenuElementIndex=0;
        if(bookMarkMenuHandler->menuElements[bookMarkMenuHandler->currentMenuElementIndex].ID==BookMarkMenuHandler::MenuElementID::GotoChapter) bookMarkMenuHandler->currentVerticalElementIndex = bookMarkMenuHandler->currentTocIndex+1;
        else bookMarkMenuHandler->currentVerticalElementIndex = 0;
        owe(Owed::Menu);
    }
}


void Reader::middleButtonAction()
{
    openView();
    if(state==State::Reading)
    {
        // Without PSRAM, the book's mode ends for the menus' (MenuHandler::changeToMenus),
        // which saves and closes it, once this press returns.
        if (!BOARD_PSRAM) {
            Device::getInstance().menuHandler->askChangeToMenus();
            return;
        }
        settle();   // the position saved is the spread's, recorded as it is drawn
        Device::getInstance().state=Device::State::Menu;
        //Device::getInstance()->saveAppState();
        renderer->epd.forceRefresh();

        //std::static_pointer_cast<BookElement> (
        //std::static_pointer_cast<MenuElement>(Device::getInstance().menuHandler->currentElement)->children[
        //std::static_pointer_cast<MenuElement>(Device::getInstance().menuHandler->currentElement)->selectedChildIndex
        //])->elementDescription = std::to_string(book->currentPage+1) + "/" + std::to_string(book->totalPageCount); //update the pagecount of the book icon //actually book descriptions auto update now

        Device::getInstance().bookHandler->saveLater(book);
        Device::getInstance().menuHandler->drawMenu();
        Device::getInstance().saveAppState();
        //Device::buzz();
    }
    else if(state==State::BookMarkMenu)
    {
        // if(bookMarkMenuHandler->selectedBookMarkIndex!=-1) book->currentPage=book->bookMarks[bookMarkMenuHandler->selectedBookMarkIndex];
        // state = State::Reading;
        // delete bookMarkMenuHandler; bookMarkMenuHandler = nullptr;
        // openPage();
        if(bookMarkMenuHandler->menuElements[bookMarkMenuHandler->currentMenuElementIndex].ID==BookMarkMenuHandler::MenuElementID::BookSettings)
        {
            state = State::Reading;
            delete bookMarkMenuHandler; bookMarkMenuHandler = nullptr;
            openBookSettings();
        }
        else if(bookMarkMenuHandler->menuElements[bookMarkMenuHandler->currentMenuElementIndex].ID==BookMarkMenuHandler::MenuElementID::Return)
        {
            //Device::buzz();
                state = State::Reading;
            delete bookMarkMenuHandler; bookMarkMenuHandler = nullptr;
            renderer->epd.forceRefresh();
            openPage();
            //Device::getInstance().bookHandler->saveBook(book);
        }
        else if(bookMarkMenuHandler->menuElements[bookMarkMenuHandler->currentMenuElementIndex].ID==BookMarkMenuHandler::MenuElementID::NextChapt)
        {
            //Device::buzz();
            state = State::Reading;
            delete bookMarkMenuHandler; bookMarkMenuHandler = nullptr;
            renderer->epd.forceRefresh();
            nextChapter();
            //Device::getInstance().bookHandler->saveBook(book);
        }
        else if(bookMarkMenuHandler->menuElements[bookMarkMenuHandler->currentMenuElementIndex].ID==BookMarkMenuHandler::MenuElementID::PrevChapt)
        {
            //Device::buzz();
            state = State::Reading;
            delete bookMarkMenuHandler; bookMarkMenuHandler = nullptr;
            renderer->epd.forceRefresh();
            prevChapter();
            //Device::getInstance().bookHandler->saveBook(book);
        }
        else if(bookMarkMenuHandler->menuElements[bookMarkMenuHandler->currentMenuElementIndex].ID==BookMarkMenuHandler::MenuElementID::AddMark)
        {
            settle();
            addBookMark();
            bookMarkMenuHandler->bookMarkOnPage = !bookMarkMenuHandler->bookMarkOnPage;
            showBookMarkChange(); // the bar is drawn over the left page again below
            doWhileListening([&]() {bookMarkMenuHandler->drawMenu();});
            this->renderer->epd.DisplayPictureBoth(leftPageFrameBuffer,rightPageFrameBuffer);
            //Device::getInstance().bookHandler->saveBook(book);
        }
        else if(bookMarkMenuHandler->menuElements[bookMarkMenuHandler->currentMenuElementIndex].ID==BookMarkMenuHandler::MenuElementID::GotoMark)
        {
            if(bookMarkMenuHandler->currentVerticalElementIndex!=0)
            {
                //Device::buzz();
                book->currentPage=book->bookMarks[bookMarkMenuHandler->currentVerticalElementIndex-1].pageIndex;
                state = State::Reading;
                delete bookMarkMenuHandler; bookMarkMenuHandler = nullptr;
                openPage();  
            }
        }
        else if(bookMarkMenuHandler->menuElements[bookMarkMenuHandler->currentMenuElementIndex].ID==BookMarkMenuHandler::MenuElementID::GotoChapter)
        {
            if(bookMarkMenuHandler->currentVerticalElementIndex!=0)
            {
                //Device::buzz();
                int entry = bookMarkMenuHandler->currentVerticalElementIndex - 1;
                int page = withCompiled([&] { return fileParser->tocEntryPage(entry, true); });
                if(page >= 0) book->currentPage = spreadOf(page);
                state = State::Reading;
                delete bookMarkMenuHandler; bookMarkMenuHandler = nullptr;
                openPage();  
            }
        }
        
    }
}
