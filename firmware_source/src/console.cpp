/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of this
 * software and associated documentation files (the "Software"), to deal in the Software
 * without restriction, including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
 * to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or
 * substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
 * PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
 * FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

#include "console.h"
#include "allocation.h"
#include "bookFontCache.h"
#include "bookHandler.h"
#include "bidiStored.h"
#include "bookMarkMenuHandler.h"
#include "cacheStats.h"
#include "catalog.h"
#include "cJSON.h"
#include "debugDump.h"
#include "device.h"
#include "esp_log.h"
#include "board.h"
#include "esp_timer.h"
#include "libraryCatalog.h"
#include "compiledChapter.h"
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "menuHandler.h"
#include "noteEditor.h"
#include "profile.h"
#include "reader.h"
#include <cstdio>
#include <cstring>
#include <string>

static const char *TAG = "EPD_MAIN";   // as the main loop's lines were tagged before

volatile bool Console::mainLoopRunning = false;

// When the console last received a line: a computer driving the device keeps it from standby,
// as a press does.
static volatile int64_t lineAt = 0;
// A notice the host asked to see ("show NAME"), which the main loop draws.
static char showRequest[24];
static volatile bool showRequested = false;
// The console's "set NAME=VALUE", for the main loop
static char setRequest[96];
static volatile bool setRequested = false;
// "select NAME": the shown menu's selection moved to the item of that name, which may be a
// long title in a script of three bytes a letter (164 bytes for a Kannada encyclopedia's,
// which 96 cut short mid-letter, so it was not found)
static char selectRequest[256];
static volatile bool selectRequested = false;
// A chapter the host asked to open in the book being read ("chapter N", by its place in
// the book's spine), or -1.
static volatile int chapterRequested = -1;
// The open book's chapters to check resuming partway in ("resume check [CHAPTER|all]"):
// -1 all, -2 none, -3 the reading position's.
static volatile int resumeCheckRequested = -2;
static volatile bool catalogBenchRequested = false;
// "toc": the open book's table of contents, an entry a line: its index, spine item, page as
// counted so far (no chapter is counted for it), and title.
static volatile bool tocRequested = false;

#if defined(DIPTYX_SIMULATOR) && !BOARD_PSRAM
// "bidi check DIR" (the simulator's X3): Unicode's conformance tests' inputs (DIR's
// BidiTest.txt, every tenth line, and BidiCharacterTest.txt) resolved on the card (Bidi::Stored) and in memory
// (Bidi::resolve, which passes them: tools/layout-check's bidi-check), each level compared;
// then paragraphs of 400 of BidiCharacterTest's inputs each, long enough to be on the card.
static std::string bidiCheckRequested;

// The simulator's (tools/simulator/host/sim.h): while one lives, this thread's allocations are
// the host's, outside the device's heap.
namespace Sim {
struct HostMemory {
    HostMemory();
    ~HostMemory();
};
}

static void bidiStoredCheck(const std::string &dir)
{
    // The check's own arrays are the host's: a joined paragraph's, in memory, is 16 KB.
    Sim::HostMemory host;
    static const char *const NAMES[] = {"L", "R", "AL", "EN", "ES", "ET", "AN", "CS", "NSM", "BN", "B", "S",
                                        "WS", "ON", "LRE", "LRO", "RLE", "RLO", "PDF", "LRI", "RLI", "FSI", "PDI"};
    Bidi::Stored stored;
    BookArray<uint8_t> out(BookArrays::bidi);
    long cases = 0, differ = 0;
    auto one = [&](const std::vector<Bidi::Class> &classes, const std::vector<uint32_t> *text, int direction) {
        size_t n = classes.size();
        std::vector<uint8_t> levels(n);
        int expected = Bidi::resolve(classes.data(), text ? text->data() : nullptr, n, direction, levels.data());
        // Gathered after a few characters of another paragraph, so the window is not at 0,
        // and resolved into the levels past a few others.
        stored.clear();
        for (int i = 0; i < 3; i++) stored.add('(');
        for (size_t i = 0; i < n; i++) {
            if (text) stored.add((*text)[i]);
            else stored.addClass(classes[i]);
        }
        out.clear();
        int got = stored.resolve(3, n, direction, out, 5);
        bool same = got == expected;
        for (size_t i = 0; same && i < n; i++) same = (uint8_t)out[5 + i] == levels[i];
        cases++;
        if (!same && differ++ < 10) printf("bidi check: case %ld of %u characters differs\n", cases, (unsigned)n);
    };
    // Every tenth of BidiTest's lines: through the stash, all of them took over a quarter hour.
    FILE *f = fopen((dir + "/BidiTest.txt").c_str(), "r");
    char line[2048];
    long lines = 0;
    while (f && fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '@' || line[0] == '\n' || lines++ % 10) continue;
        char *semi = strchr(line, ';');
        if (!semi) continue;
        *semi = 0;
        std::vector<Bidi::Class> classes;
        for (char *w = strtok(line, " \t"); w; w = strtok(nullptr, " \t"))
            for (int c = 0; c < (int)(sizeof NAMES / sizeof NAMES[0]); c++)
                if (strcmp(w, NAMES[c]) == 0) classes.push_back((Bidi::Class)c);
        int bits = atoi(semi + 1);
        if (bits & 1) one(classes, nullptr, -1);
        if (bits & 2) one(classes, nullptr, 0);
        if (bits & 4) one(classes, nullptr, 1);
    }
    if (f) fclose(f);
    long first = cases;
    f = fopen((dir + "/BidiCharacterTest.txt").c_str(), "r");
    std::vector<uint32_t> joined;
    std::vector<Bidi::Class> joinedClasses;
    int joinedCount = 0;
    while (f && fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        char *semi = strchr(line, ';');
        if (!semi) continue;
        *semi = 0;
        std::vector<uint32_t> text;
        std::vector<Bidi::Class> classes;
        for (char *w = strtok(line, " \t"); w; w = strtok(nullptr, " \t")) {
            text.push_back((uint32_t)strtoul(w, nullptr, 16));
            classes.push_back(Bidi::classOf(text.back()));
        }
        int direction = atoi(semi + 1);
        one(classes, &text, direction == 2 ? -1 : direction);
        joined.insert(joined.end(), text.begin(), text.end());
        joinedClasses.insert(joinedClasses.end(), classes.begin(), classes.end());
        if (++joinedCount == 400) {
            for (int d : {-1, 0, 1}) one(joinedClasses, &joined, d);
            joined.clear();
            joinedClasses.clear();
            joinedCount = 0;
        }
    }
    if (f) fclose(f);
    printf("bidi check: %ld of BidiTest's cases and %ld of BidiCharacterTest's and the joined; %ld differ\n", first,
           cases - first, differ);
    fflush(stdout);
}
#endif

// "catalog bench": the library's books written as a run of the catalog (catalog.h), on the
// card, then read back a screen of ten at a time in the author order, timed, before the
// library moves to it.
static void catalogBench()
{
    std::vector<Catalog::Book> books;
    for (Book *b : Device::getInstance().bookHandler->bookList) {
        if (!b) continue;
        Catalog::Book c;
        BookHandler::catalogFields(*b, c);
        books.push_back(std::move(c));
    }
    const std::string path = "/sdcard/book_data/catalog-bench";
    size_t n = books.size();
    int64_t t0 = esp_timer_get_time();
    bool written = Catalog::writeRun(path, 1, 1, 0, books);
    int64_t t1 = esp_timer_get_time();
    books.clear();
    books.shrink_to_fit();
    Catalog::Run run;
    if (!written || !run.open(path)) {
        printf("catalog bench: error the run was not %s (%s)\n", written ? "opened" : "written", strerror(errno));
        return;
    }
    printf("catalog bench: %u books written in %lld ms, opened in %lld ms\n", (unsigned)n,
           (long long)(esp_timer_get_time() - t0) / 1000 - (esp_timer_get_time() - t1) / 1000, (long long)(esp_timer_get_time() - t1) / 1000);
    static const char *names[] = {"author", "title", "folder", "author by date", "author by series", "path"};
    static_assert(sizeof names / sizeof *names == Catalog::ORDERS, "a name for each order");
    for (int o = 0; o < Catalog::ORDERS; o++) {
        int64_t from = esp_timer_get_time(), slowest = 0;
        int screens = 0;
        std::vector<Catalog::Book> shown;
        for (uint32_t first = 0; first < run.count(); first += 10, screens++) {
            int64_t s = esp_timer_get_time();
            run.screen((Catalog::Order)o, first, 10, shown);
            slowest = std::max(slowest, esp_timer_get_time() - s);
        }
        int64_t all = esp_timer_get_time() - from;
        printf("catalog bench: %s order: %d screens of ten in %lld ms (%.1f ms each, the slowest %.1f)\n", names[o], screens,
               (long long)all / 1000, all / 1000.0 / std::max(1, screens), slowest / 1000.0);
    }
    int64_t s = esp_timer_get_time();
    uint32_t found = run.lowerBound(Catalog::AUTHOR, "m");
    printf("catalog bench: a search in %.1f ms (position %u)\n", (esp_timer_get_time() - s) / 1000.0, (unsigned)found);
}
// A book the host asked to open by its path ("open PATH"), and a listing of the library's
// books it asked for ("library"); the main loop serves both, as it owns the books.
static char openRequest[256];
static volatile bool openRequested = false;
static volatile bool libraryRequested = false;
// A book whose pages, position, and saved fonts the host asked to forget ("cache forget
// PATH"), so its next opening is its first.
static char forgetRequest[256];
static volatile bool forgetRequested = false;
// Example networks in the menus ("wifi examples on" or "off"), or -1.
static volatile int exampleNetworksRequested = -1;
// What is on the screen, asked for with "screen": the main loop prints it, as it owns the
// menus; before the main loop runs, the console answers itself.
static volatile bool screenRequested = false;

int64_t Console::lastLineAt() { return lineAt; }

bool Console::needsLibrary()
{
    return libraryRequested || openRequested || selectRequested || setRequested || showRequested;
}

// Work printing more than a line is done in a task of its own: on the device the lines come
// on the USB task, which must be free to send what is written, or a write longer than the
// port's buffer waits for room that never comes and is cut short.
static void inTask(const char *name, void (*work)())
{
    xTaskCreate([](void *param) noexcept {
        auto work = reinterpret_cast<void (*)()>(param);
        Memory::guarded("console", [&] { work(); });
        vTaskDelete(nullptr);
    }, name, 4096, reinterpret_cast<void *>(work), 5, nullptr);
}

bool Console::line(const char *line)
{
    static const struct { const char *name; gpio_num_t pin; } buttons[] = {
        {"pageleft", PAGE_LEFT_BUTTON}, {"pageright", PAGE_RIGHT_BUTTON}, {"up", ARROW_UP_BUTTON},
        {"down", ARROW_DOWN_BUTTON}, {"left", ARROW_LEFT_BUTTON}, {"right", ARROW_RIGHT_BUTTON},
        {"middle", MIDDLE_BUTTON},
    };
    Device &device = Device::getInstance();
    if(line[0]) lineAt = esp_timer_get_time();
    if(strncmp(line, "open ", 5) == 0)
    {
        snprintf(openRequest, sizeof openRequest, "%s", line + 5);
        openRequested = true;
        device.consoleAsked = true;
        return true;
    }
    if(strcmp(line, "library") == 0)
    {
        libraryRequested = true;
        device.consoleAsked = true;
        return true;
    }
    if(strncmp(line, "chapter ", 8) == 0)
    {
        chapterRequested = atoi(line + 8);
        device.consoleAsked = true;   // work in the background gives way to it, as to "open"
        return true;
    }
    if(strcmp(line, "catalog bench") == 0)
    {
        catalogBenchRequested = true;
        return true;
    }
    if(strcmp(line, "toc") == 0)
    {
        tocRequested = true;
        return true;
    }
#if defined(DIPTYX_SIMULATOR) && !BOARD_PSRAM
    if(strncmp(line, "bidi check ", 11) == 0)
    {
        bidiCheckRequested = line + 11;
        return true;
    }
#endif
    // "compile on|off": whether chapters are laid out from their compiled copies
    // (compiledChapter.h), for checking them; reopen the book after, as chapters read
    // already are kept as they were read. "compile again" forgets the open book's compiled
    // chapters, so reopening it compiles them afresh.
    if(strncmp(line, "compile", 7) == 0 && (line[7] == 0 || line[7] == ' '))
    {
        const char *which = line + 7;
        while(*which == ' ') which++;
        if(strcmp(which, "on") == 0) Compiled::enable(true);
        else if(strcmp(which, "off") == 0) Compiled::enable(false);
        else if(strcmp(which, "again") == 0) Compiled::forget();
        printf("compile: %s\n", Compiled::enabled() ? "on" : "off");
        return true;
    }
    if(strncmp(line, "resume check", 12) == 0)
    {
        const char *which = line + 12;
        while(*which == ' ') which++;
        resumeCheckRequested = !*which ? -3 : strcmp(which, "all") == 0 ? -1 : atoi(which);
        return true;
    }
    // Answered at once, from here, to show the console is listening (the first line a host
    // sends after connecting is sometimes lost)
    if(strncmp(line, "ping", 4) == 0 && (line[4] == 0 || line[4] == ' '))
    {
        printf("pong%s\n", line + 4);
        return true;
    }
    if(strcmp(line, "screen") == 0)
    {
        if(mainLoopRunning) {
            screenRequested = true;
            device.consoleAsked = true;
        }
        else printf("screen: {\"mode\":\"starting\"}\n");
        return true;
    }
    if(strcmp(line, "wifi examples on") == 0 || strcmp(line, "wifi examples off") == 0)
    {
        exampleNetworksRequested = line[15] == 'n';
        return true;
    }
    if(strncmp(line, "type ", 5) == 0 || strncmp(line, "key ", 4) == 0)
    {
        // Typed as a keyboard types: into an open note, else an open text box.
#if BOARD_NOTES
        NoteEditor::instance().console(line);
#endif
        return true;
    }
    // "cache stats" prints each cache's counts, "cache reset" zeroes them, and "cache forget
    // PATH" makes the book's next opening its first (the main loop's).
    if(strcmp(line, "cache stats") == 0)
    {
        inTask("cacheStats", [] { CacheStats::print(stdout, "cache:"); });
        return true;
    }
    // "profile": each component's own time since the last asking, with -D DIPTYX_PROFILE.
    if(strcmp(line, "profile") == 0)
    {
#ifdef DIPTYX_PROFILE
        inTask("profile", [] { profileReport("profile"); });
#else
        printf("profile: off (build with -D DIPTYX_PROFILE)\n");
#endif
        return true;
    }
    if(strcmp(line, "cache reset") == 0)
    {
        CacheStats::reset();
        printf("cache: reset\n");
        return true;
    }
    // "cache budget NAME=BYTES...": a cache's budget (chapters, items, dithered) until the
    // firmware starts again; for measuring.
    if(strncmp(line, "cache budget", 12) == 0)
    {
        std::string out = "cache budget:";
        char name[32];
        unsigned long bytes;
        int used;
        for(const char *q = line + 12; sscanf(q, " %31[^=]=%lu%n", name, &bytes, &used) == 2; q += used)
            out += std::string(" ") + name + (CacheStats::setBudget(name, bytes) ? "=" + std::to_string(bytes) : " unknown");
        printf("%s\n", out.c_str());
        return true;
    }
    if(strncmp(line, "cache forget ", 13) == 0)
    {
        snprintf(forgetRequest, sizeof forgetRequest, "%s", line + 13);
        forgetRequested = true;
        device.consoleAsked = true;
        return true;
    }
    if(strncmp(line, "select ", 7) == 0)
    {
        snprintf(selectRequest, sizeof selectRequest, "%s", line + 7);
        selectRequested = true;
        device.consoleAsked = true;
        return true;
    }
    if(strncmp(line, "set ", 4) == 0)
    {
        snprintf(setRequest, sizeof setRequest, "%s", line + 4);
        setRequested = true;
        device.consoleAsked = true;
        return true;
    }
    if(strncmp(line, "show ", 5) == 0)
    {
        snprintf(showRequest, sizeof showRequest, "%s", line + 5);
        showRequested = true;
        device.consoleAsked = true;
        return true;
    }
    if(strncmp(line, "press ", 6) != 0) return false;
    bool known = false;
    uint32_t number = 0;
    for(const auto &button : buttons)
        if(strcmp(line + 6, button.name) == 0) {
            number = device.queueButton(button.pin, true);
            known = true;
        }
    // The press's number, which "ready" reports once its action is done
    if(known) ESP_LOGI(TAG, "%s: queued #%u", line, (unsigned)number);
    else ESP_LOGI(TAG, "%s: no such button", line);
    return true;
}

// Print what the screen shows as one line of JSON, "screen: {...}", for a host navigating
// without looking: a menu's items (MenuHandler::screenJson), the book and page being read,
// or the in-book menu and the position in its chapter or bookmark list.
static void printScreen()
{
    Device &device = Device::getInstance();
    std::string json;
    if(device.state == Device::State::Menu) json = device.menuHandler->screenJson();
    else if(device.state == Device::State::Reading && device.reader->book)
    {
        device.reader->openView();
        Book *book = device.reader->book;
        cJSON *root = cJSON_CreateObject();
        bool inMenu = device.reader->state == Reader::State::BookMarkMenu && device.reader->bookMarkMenuHandler;
        cJSON_AddStringToObject(root, "mode", inMenu ? "book menu" : "reading");
        cJSON_AddStringToObject(root, "book", book->title.c_str());
        cJSON_AddNumberToObject(root, "page", book->currentPage + 1);
        cJSON_AddNumberToObject(root, "pages", book->totalPageCount);
        if(inMenu)
        {
            BookMarkMenuHandler *menu = device.reader->bookMarkMenuHandler;
            cJSON *items = cJSON_AddArrayToObject(root, "items");
            for(auto &element : menu->menuElements) cJSON_AddItemToArray(items, cJSON_CreateString(element.text.c_str()));
            cJSON_AddNumberToObject(root, "selected", menu->currentMenuElementIndex);
            cJSON_AddNumberToObject(root, "listSelected", menu->currentVerticalElementIndex);
            cJSON_AddNumberToObject(root, "listLength", menu->maxVerticalElements);
            cJSON_AddBoolToObject(root, "listOpen", menu->listOpen);
        }
        char *text = cJSON_PrintUnformatted(root);
        json = text ? text : "{}";
        cJSON_free(text);
        cJSON_Delete(root);
    }
#if BOARD_NOTES
    else if(device.state == Device::State::Notes) json = NoteEditor::instance().screenJson();
#endif
    else json = device.state == Device::State::USB_FileTransfer ? "{\"mode\":\"transfer\"}" : "{\"mode\":\"manual\"}";
    printf("screen: %s\n", json.c_str());
}

// Text written as a JSON string's characters, as cJSON writes them: quotes, backslashes, and
// control characters escaped, the rest as it is. A piece of a string may end anywhere, even
// within a character, as each byte is written alone.
static void printJsonPiece(std::string_view text)
{
    for (unsigned char c : text) {
        switch (c) {
        case '"': fputs("\\\"", stdout); break;
        case '\\': fputs("\\\\", stdout); break;
        case '\b': fputs("\\b", stdout); break;
        case '\f': fputs("\\f", stdout); break;
        case '\n': fputs("\\n", stdout); break;
        case '\r': fputs("\\r", stdout); break;
        case '\t': fputs("\\t", stdout); break;
        default:
            if (c < 0x20) printf("\\u%04x", c);
            else putchar(c);
        }
    }
}

static void printJsonString(const std::string &text)
{
    putchar('"');
    printJsonPiece(text);
    putchar('"');
}

// A book of the library by its path on the card, "/sdcard" put in front of one without it.
static Book *libraryBook(std::string &path)
{
    if(path.rfind("/sdcard/", 0) != 0) path = "/sdcard" + std::string(path[0] == '/' ? "" : "/") + path;
    Book *found = nullptr;
    for(Book *book : Device::getInstance().bookHandler->bookList)
        if(book->path == path) found = book;
    return found;
}

bool Console::serve(bool &noticeShown)
{
    Device &device = Device::getInstance();
    MenuHandler *menuHandler = device.menuHandler;
    Reader *reader = device.reader;
    bool served = false;
    if(screenRequested)
    {
        screenRequested = false;
        printScreen();
    }
    if(setRequested)
    {
        setRequested = false;
        char *equals = strchr(setRequest, '=');
        // "set NAME=VALUE" sets it; "set NAME" tells its value
        std::string result = equals ? menuHandler->setByName(std::string(setRequest, equals - setRequest), equals + 1)
                                    : menuHandler->valueByName(setRequest);
        ESP_LOGI(TAG, "set %s: %s", setRequest, result.c_str());
        if(device.state==Device::State::Menu) menuHandler->drawMenu();
        served = true;
    }
    if(selectRequested)
    {
        selectRequested = false;
        int index = device.state==Device::State::Menu ? menuHandler->selectByName(selectRequest) : -1;
        if(index >= 0) ESP_LOGI(TAG, "select %s: %d", selectRequest, index);
        else ESP_LOGI(TAG, "select %s: no such item", selectRequest);
        served = true;
    }
    if(showRequested)
    {
        showRequested = false;
        bool shown = showNotice(showRequest);
        noticeShown |= shown;
        ESP_LOGI(TAG, "show %s: %s", showRequest, shown ? "shown" : "no such notice");
        served = true;
    }
    if(exampleNetworksRequested >= 0)
    {
        bool on = exampleNetworksRequested;
        exampleNetworksRequested = -1;
        menuHandler->showExampleNetworks(on);
        if(device.state==Device::State::Menu) menuHandler->drawMenu();
        ESP_LOGI(TAG, "wifi examples %s", on ? "on" : "off");
        served = true;
    }
    if(libraryRequested)
    {
        // One line a book, then an end line: a host finds a book's path here and opens it
        // with "open PATH", without walking the menus to it.
        libraryRequested = false;
        // The title is the book's whole one, written as it is read from the book where the
        // library holds it cut (Book::streamTitle).
        auto print = [](const std::string &path, const std::string &title, const std::string &author) {
            printf("library: {\"path\":");
            printJsonString(path);
            printf(",\"title\":\"");
            Book::streamTitle(path, title, printJsonPiece);
            printf("\",\"author\":");
            printJsonString(author);
            printf("}\n");
        };
        unsigned count = 0;
        if (BOARD_PSRAM) {
            for (Book *book : device.bookHandler->bookList) print(book->path, book->title, book->author);
            count = device.bookHandler->bookList.size();
        } else if (LibraryCatalog::update() >= 0)
            // Without PSRAM the library is the catalog's (libraryCatalog.h), in author order,
            // brought up to date first, as its runs are opened only as the library is entered.
            LibraryCatalog::forEach(Catalog::AUTHOR, [&](const Catalog::Book &book, const std::string &) {
                print(book.path, book.title, book.author);
                count++;
                return true;
            });
        printf("library: end %u\n", count);
    }
    if(openRequested)
    {
        // Open a book as the library's Center does, leaving the one being read as Center
        // leaves it, with its position saved.
        openRequested = false;
        noticeShown = false;
        std::string path = openRequest;
        // Without PSRAM no Book is kept for the library: a book on the card is opened by its
        // path, as the library's entry for it opens it (MenuHandler::openBookAt).
        struct stat st;
        Book *found = BOARD_PSRAM ? libraryBook(path) : nullptr;
        bool onCard = !BOARD_PSRAM && stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
        const char *outcome = "opened";
        if(!found && !onCard) outcome = "no such book";
        else if(device.state == Device::State::Reading && reader->state != Reader::State::Reading)
            outcome = "leave the book's menu first";
        else if(device.state != Device::State::Reading && device.state != Device::State::Menu)
            outcome = "not in the menus or a book";
        else
        {
            if(device.state == Device::State::Reading && reader->book)
            {
                device.bookHandler->saveBook(reader->book);
                device.state = Device::State::Menu;
            }
            // The book replaces the notice that memory ran out, if it is shown, and so its
            // wait for Close, which would otherwise take every press in the book.
            device.memoryNoticeShown = false;
            try {
                if (found) menuHandler->openBook(found);
                else menuHandler->openBookAt(path);
            } catch (...) {
                // The host waits for an outcome; the main loop's guard recovers.
                ESP_LOGI(TAG, "open %s: failed", path.c_str());
                throw;
            }
        }
        ESP_LOGI(TAG, "open %s: %s", path.c_str(), outcome);
        served = true;
    }
    if(forgetRequested)
    {
        // As if never opened: no page counts or starts, at its first page, and the books'
        // fonts gone from the card when the firmware next starts (the host restarts it, so
        // nothing kept in memory serves the opening either).
        forgetRequested = false;
        std::string path = forgetRequest;
        Book *found = BOARD_PSRAM ? libraryBook(path) : nullptr;
        const char *outcome = "forgotten";
        struct stat st;
        if(!BOARD_PSRAM)
        {
            // Without PSRAM no Book is kept for the library: the book's record is deleted, so
            // its next opening reads it as new.
            if(stat(path.c_str(), &st) != 0) outcome = "no such book";
            else if(device.state == Device::State::Reading && reader->book && reader->book->path == path)
                outcome = "leave the book first";
            else
            {
                device.bookHandler->deleteBook(path.substr(path.find_last_of('/') + 1));
                BookFontCache::forgetAtStart();
            }
        }
        else if(!found) outcome = "no such book";
        else if(device.state == Device::State::Reading && reader->book == found) outcome = "leave the book first";
        else
        {
            if(reader->book == found) reader->close();
            device.bookHandler->complete(found);
            found->chapterPageCounts.clear();
            found->chapterEstimated.clear();
            found->pageStarts.clear();
            found->tocPages.clear();
            found->locatedPage = -1;
            found->totalPageCount = 0;
            found->currentPage = 0;
            found->currentPageElementIndex = 0;
            found->currentPageChapterIndex = 0;
            device.bookHandler->saveBook(found);
            BookFontCache::forgetAtStart();
        }
        ESP_LOGI(TAG, "cache forget %s: %s", path.c_str(), outcome);
        served = true;
    }
    if(chapterRequested >= 0)
    {
        int chapter = chapterRequested;
        chapterRequested = -1;
        noticeShown = false;
        bool reading = device.state==Device::State::Reading && reader->book;
        if(reading) reader->openView();   // the page data, let go while the view was closed
        int chapters = reading ? (int)reader->book->chapterPageCounts.size() : 0;
        if(!reading) ESP_LOGI(TAG, "chapter %d: no book is open", chapter);
        else if(chapter < 0 || chapter >= chapters) ESP_LOGI(TAG, "chapter %d: no such chapter; the book has %d, from 0", chapter, chapters);
        else {
            reader->openChapter(chapter);
            ESP_LOGI(TAG, "chapter %d: opened", chapter);
        }
        served = true;
    }
    if(catalogBenchRequested)
    {
        catalogBenchRequested = false;
        catalogBench();
    }
#if defined(DIPTYX_SIMULATOR) && !BOARD_PSRAM
    if(!bidiCheckRequested.empty())
    {
        std::string dir;
        dir.swap(bidiCheckRequested);
        bidiStoredCheck(dir);
    }
#endif
    if(tocRequested)
    {
        tocRequested = false;
        if(device.state==Device::State::Reading && reader->book) reader->openView();
        FileParser *parser = device.state==Device::State::Reading && reader->book ? reader->fileParser.get() : nullptr;
        int entries = parser ? parser->getTOCLength() : 0;
        for(int i = 0; i < entries; i++)
            printf("toc: %d %d %d %s\n", i, parser->getChapterIndexFromTOCindex(i), parser->tocEntryPage(i, false),
                   parser->getTOCItemTitle(i).c_str());
        printf("toc: %d entries\n", entries);
    }
    if(resumeCheckRequested != -2)
    {
        int which = resumeCheckRequested;
        resumeCheckRequested = -2;
        bool reading = device.state==Device::State::Reading && reader->book && reader->fileParser;
        if(reading) reader->openView();
        if(!reading) ESP_LOGI(TAG, "resume check: no book is open");
        else {
            Book *book = reader->book;
            int chapters = (int)book->chapterPageCounts.size();
            int first = which == -1 ? 0 : which == -3 ? reader->fileParser->getCurrentChapter(book->currentPage) : which;
            int last = which == -1 ? chapters - 1 : first;
            int total = 0, resumed = 0, differ = 0;
            int64_t began = esp_timer_get_time();
            for(int chapter = first; chapter <= last && chapter < chapters; chapter++)
            {
                int s, r, d;
                reader->fileParser->checkResumes(chapter, s, r, d);
                if(s) ESP_LOGI(TAG, "resume check: chapter %d: %d spreads, %d resumed, %d differ", chapter, s, r, d);
                total += s; resumed += r; differ += d;
            }
            ESP_LOGI(TAG, "resume check: done: %d spreads, %d resumed, %d differ, %lld ms", total, resumed, differ,
                     (long long)((esp_timer_get_time() - began) / 1000));
            // The spreads drawn over the reader's own buffers are drawn again.
            reader->openPage();
        }
        served = true;
    }
    return served;
}
