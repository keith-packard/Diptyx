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

// The Xteink X3's start and main loop, in place of the Diptyx's main.cpp, as the simulator's
// (tools/simulator/host/sim.cpp) stand in for it there. This first one reads no library: it
// opens the first book at the top of the card, or the one last read, and the console
// (the C3's USB-Serial/JTAG port) takes the commands the firmware's console does
// (console.h), such as "open PATH" and "press NAME".
#include "board.h"
#include "allocation.h"
#include "bookFontCache.h"
#include "cachePool.h"
#include "bookHandler.h"
#include "console.h"
#include "debugDump.h"
#include "displayList.h"
#include "device.h"
#include "frame.h"
#include "menuHandler.h"
#include "miniCSS.h"
#include "pointStore.h"
#include "ninep.h"
#include "notificationHandler.h"
#include "reader.h"
#include "renderer.h"
#include "translation.h"
#include "x3Io.h"
#include "SDCard.h"
#include "cJSON.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include <dirent.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#include <atomic>

#include "imageHandler.h"
#include "libraryCatalog.h"

static const char *TAG = "x3";

static void memoryReport(const char *when)
{
    ESP_LOGI(TAG, "memory %s: %u free, largest %u, least ever %u", when, (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT), (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT));
}

// TEMPORARY: every used block with its first 16 bytes, for telling owners apart by content.
// The walk holds the heap's lock, so it gathers a hundred blocks at a time and prints after.
static void heapBlocks()
{
    struct Entry {
        void *at;
        uint32_t size;
        uint8_t head[16];
    };
    struct Chunk {
        size_t skip, seen, count;
        Entry entries[100];
    };
    // Allocated as the command runs, not kept in static data.
    std::unique_ptr<Chunk> owned(new (std::nothrow) Chunk);
    if (!owned) {
        printf("blocks: no memory for the list\n");
        return;
    }
    Chunk &c = *owned;
    for (size_t from = 0;; from += 100) {
        c.skip = from;
        c.seen = 0;
        c.count = 0;
        heap_caps_walk(MALLOC_CAP_8BIT, [](walker_heap_into_t, walker_block_info_t block, void *user) {
            Chunk &c = *static_cast<Chunk *>(user);
            if (!block.used) return true;
            if (c.seen++ < c.skip) return true;
            if (c.count >= 100) return false;
            Entry &e = c.entries[c.count++];
            e.at = block.ptr;
            e.size = block.size;
            memcpy(e.head, block.ptr, block.size < 16 ? block.size : 16);
            return true;
        }, &c);
        for (size_t i = 0; i < c.count; i++) {
            Entry &e = c.entries[i];
            printf("block %p %5lu", e.at, (unsigned long)e.size);
            for (int k = 0; k < 16; k++) printf(" %02x", e.head[k]);
            printf(" |");
            for (int k = 0; k < 16; k++) putchar(e.head[k] >= 32 && e.head[k] < 127 ? e.head[k] : '.');
            printf("|\n");
        }
        if (c.count < 100) break;
    }
    printf("blocks end\n");
}

// The heap block by block (heap_caps_walk), for a map of where the memory goes: each block of
// a kilobyte or more, in use or free, and the smaller ones totaled. Its sizes name their
// owners well enough (a frame is 104,544 bytes, an inflating window 32 KB). The walk holds
// the heap's lock, so it only gathers, into fixed storage; printing, which may allocate,
// comes after.
void heapCensus(const char *when)
{
    struct Block {
        void *at;
        unsigned size;
        bool used;
    };
    struct Totals {
        size_t smallUsed = 0, smallFree = 0, smallUsedCount = 0, smallFreeCount = 0, bigUsed = 0, bigFree = 0;
        size_t count = 0;
        Block blocks[96];
    };
    static Totals t;
    t = Totals();
    heap_caps_walk(MALLOC_CAP_8BIT, [](walker_heap_into_t, walker_block_info_t block, void *user) {
        Totals &t = *static_cast<Totals *>(user);
        if (block.size >= 1024) {
            if (t.count < sizeof t.blocks / sizeof t.blocks[0]) t.blocks[t.count++] = {block.ptr, (unsigned)block.size, block.used};
            (block.used ? t.bigUsed : t.bigFree) += block.size;
        } else if (block.used) {
            t.smallUsed += block.size;
            t.smallUsedCount++;
        } else {
            t.smallFree += block.size;
            t.smallFreeCount++;
        }
        return true;
    }, &t);
    printf("census %s: blocks of 1 KB or more:\n", when);
    for (size_t i = 0; i < t.count; i++)
        printf("census:   %s %6u at %p\n", t.blocks[i].used ? "used" : "free", t.blocks[i].size, t.blocks[i].at);
    printf("census %s: large used %u, large free %u; small used %u in %u blocks, small free %u in %u\n", when,
           (unsigned)t.bigUsed, (unsigned)t.bigFree, (unsigned)t.smallUsed, (unsigned)t.smallUsedCount, (unsigned)t.smallFree,
           (unsigned)t.smallFreeCount);
}

// TEMPORARY: a main loop that makes no pass for 120 s has the code addresses on its saved stack
// kept in RTC memory, and the chip restarted; the next start prints them, for addr2line.
static std::atomic<uint32_t> passes{0};
static const uint32_t STALL_MAGIC = 0x57a11ed;
RTC_NOINIT_ATTR static uint32_t stallMagic, stallCount, stallWords[96];

static void stallMonitor(void *task) noexcept
{
    uint32_t last = passes, still = 0;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        // A 9P session holds the main task for as long as a host copies; a request within the
        // last minute is progress.
        if (passes != last || esp_timer_get_time() - Ninep::lastRequest() < 60 * 1000000LL) {
            last = passes;
            still = 0;
            continue;
        }
        // Two minutes: a book's first opening inflates its chapters onto the card, which took
        // Programming Rust past 15 s.
        // Ten, the bound kept from when a chapter compiled ahead in one pass could take minutes:
        // to be narrowed once a single pass's longest is measured.
        if (++still < 600) continue;
        uint32_t *sp = *(uint32_t **)task;   // the TCB's first word: its saved stack pointer
        stallCount = 0;
        for (int i = 0; i < 2000 && stallCount < 96; i++) {
            uint32_t w = sp[i];
            if ((w >= 0x42000000 && w < 0x42800000) || (w >= 0x40380000 && w < 0x403e0000)) stallWords[stallCount++] = w;
        }
        stallMagic = STALL_MAGIC;
        esp_restart();
    }
}

// TEMPORARY: the last few passes that threw, kept for the console's "stall" (a log line is
// lost when no host is reading the console).
RTC_NOINIT_ATTR static uint32_t failMagic, failCount;
static const uint32_t FAIL_MAGIC = 0xfa11ed02;
RTC_NOINIT_ATTR static char failWhat[4][96];

// A pass of the main loop threw, most likely for want of memory (Device::recoverFromShortage),
// first kept in RTC memory, for the stall report after a restart.
static void recoverFromShortage(const char *what) noexcept
{
    if (failMagic != FAIL_MAGIC) {
        failMagic = FAIL_MAGIC;
        failCount = 0;
    }
    snprintf(failWhat[failCount % 4], sizeof failWhat[0], "%lld s: %s; %u free, largest %u", (long long)(esp_timer_get_time() / 1000000),
             what, (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    failCount++;
    Device::recoverFromShortage(what);
}

// TEMPORARY: the code addresses on the main task's saved stack now, for addr2line ("where"):
// asked a few times, where a main loop that seems stuck is. The console's task runs only while
// the main task is switched out (the C3 has one core), so its saved stack pointer holds.
static TaskHandle_t mainTaskHandle;
static void reportWhere()
{
    if (!mainTaskHandle) return;
    uint32_t *sp = *(uint32_t **)mainTaskHandle;
    Device &device = Device::getInstance();
    printf("where: latch in %lld ms, %d queued, latched", (long long)((device.latchTimeOut - esp_timer_get_time()) / 1000),
           device.buttonEventCount);
    for (int i = 0; i < 7; i++) printf(" %d%s", device.buttonLatchedStates[i], device.heldByKey[i] ? "h" : "");
    printf("; drawOwed %d\n", (int)device.drawOwed);
    printf("where: pass %u:", (unsigned)passes.load());
    int shown = 0;
    for (int i = 0; i < 2000 && shown < 64; i++) {
        uint32_t w = sp[i];
        if ((w >= 0x42000000 && w < 0x42800000) || (w >= 0x40380000 && w < 0x403e0000)) {
            printf(" 0x%08lx", (unsigned long)w);
            shown++;
        }
    }
    printf("\n");
}

static void reportStall()
{
    if (failMagic == FAIL_MAGIC)
        for (uint32_t i = failCount > 4 ? failCount - 4 : 0; i < failCount; i++) printf("stall: pass threw at %s\n", failWhat[i % 4]);
    if (stallMagic != STALL_MAGIC) {
        printf("stall: none recorded\n");
        return;
    }
    printf("stall: the main loop stopped; %u code addresses on its stack:\nstall:", (unsigned)stallCount);
    for (uint32_t i = 0; i < stallCount && i < 96; i++) printf(" 0x%08lx", (unsigned long)stallWords[i]);
    printf("\n");
}

// The X3's keys (x3Io.h) as the Diptyx's buttons, by the screen each is pressed on, kept
// until it is let go, so a press that changes the screen (Confirm opening the in-book menu)
// is not taken again by the screen it opens. The menus need only the bottom row:
//   a page:          Back the library, Confirm the in-book menu, Left and Up the page before,
//                    Right and Down the page after (held, the chapter);
//   the in-book menu: Left and Right along its bar, Confirm the item, opening the list of
//                    Contents or Go to, Back closing the menu; in a list, Left and Right up
//                    and down it, Confirm the entry, Back back to the bar;
//   the menus:       Left and Up up, Right and Down down, Confirm open, Back back; a choice
//                    offered, Left and Right between its choices; a setting changed in
//                    place (line height, paragraph spacing), Confirm marks it, Left and
//                    Right step its value, Confirm keeps it, Back leaves it as it was.
// The edge buttons do as Left and Right do. Moving keys repeat while held (X3Io::holdAs,
// let go by the input task as the button is); Back and Confirm act once.
static bool dispatchButtonKey(const Device::ButtonEvent &event)
{
    if (event.page != X3Io::KEY_PAGE || event.usage >= X3Io::KEYS) return false;
    Device &device = Device::getInstance();
    int key = event.usage;
    if (!event.down) return false;   // let go already, by the input task
    bool before = key == X3Io::LEFT || key == X3Io::UP;   // else Right or Down
    Reader *reader = device.reader;
    gpio_num_t pin = GPIO_NUM_NC;
    if (device.state == Device::State::Reading && reader && reader->state == Reader::State::Reading) {
        pin = key == X3Io::BACK ? MIDDLE_BUTTON : key == X3Io::CONFIRM ? ARROW_UP_BUTTON : before ? PAGE_LEFT_BUTTON : PAGE_RIGHT_BUTTON;
    } else if (device.state == Device::State::Reading && reader && reader->state == Reader::State::BookMarkMenu) {
        bool list = reader->bookMenuListOpen();
        if (key == X3Io::BACK) {
            if (list) reader->setBookMenuListOpen(false);
            else reader->closeBookMenu();
            return true;
        }
        if (key == X3Io::CONFIRM) {
            if (!list && reader->bookMenuItemHasList()) {
                reader->setBookMenuListOpen(true);
                return true;
            }
            pin = MIDDLE_BUTTON;
        } else if (list) pin = before ? ARROW_UP_BUTTON : ARROW_DOWN_BUTTON;
        else pin = before ? PAGE_LEFT_BUTTON : PAGE_RIGHT_BUTTON;
    } else {
        MenuHandler *menus = device.state == Device::State::Menu ? device.menuHandler : nullptr;
        bool choosing = menus && menus->choiceBar;
        // The page buttons step a marked value, as on the Diptyx.
        bool stepping = menus && menus->steppingValue();
        if (key == X3Io::BACK && stepping) {
            menus->cancelSteppingValue();
            return true;
        }
        if (key == X3Io::BACK) pin = device.backButton();
        else if (key == X3Io::CONFIRM) pin = MIDDLE_BUTTON;
        else if (choosing || stepping) pin = before ? PAGE_LEFT_BUTTON : PAGE_RIGHT_BUTTON;
        else pin = before ? ARROW_UP_BUTTON : ARROW_DOWN_BUTTON;
    }
    device.latchPress(pin, false, event.number, event.time);
    if (key != X3Io::BACK && key != X3Io::CONFIRM) X3Io::holdAs((X3Io::Key)key, pin);
    return true;
}

// The console asked for the shown frame (FBDUMP lines).
static std::atomic<bool> dumpOwed{false};
// The console asked for the fonts open (OutlineFont::report), which only the main task uses.
static std::atomic<bool> facesOwed{false};
// TEMPORARY: the console asked how many books and folders the card holds ("books").
static std::atomic<bool> booksOwed{false};
// The console asked for a 9P session ("9p"): the main task serves it on the console's port,
// and the console task, waiting on ninepDone, reads nothing of it.
static std::atomic<bool> ninepOwed{false};
static SemaphoreHandle_t ninepDone;
// While a session holds the port, nothing else may write to it.
static std::atomic<bool> consoleLent{false};

static int silentLog(const char *, va_list) { return 0; }

// Serve the session with the book's view closed (the server's 25 KB, with the reader's pages
// and caches let go), and the log silent, as anything written to the port would be read as
// 9P. Books the host adds or removes are found when the library is next built (it brings the
// catalog up to date); a book open on the device may be read but not replaced or deleted.
static void serveNinep()
{
    Device &device = Device::getInstance();
    Reader *reader = device.reader;
    bool reopen = device.state == Device::State::Reading && reader && reader->book && !reader->viewClosed();
    if (reopen) reader->closeView();
    Ninep::protect(device.state == Device::State::Reading ? device.activeBookPath : std::string());
    printf("9p: serving\n");
    fflush(stdout);
    vprintf_like_t was = esp_log_set_vprintf(silentLog);
    consoleLent = true;
    const char *ended;
    {
        // The session's buffers in the frame, as nothing is drawn while it lasts.
        FrameLoan loan;
        ended = Ninep::serveConsole();
    }
    consoleLent = false;
    esp_log_set_vprintf(was);
    size_t changes = Ninep::takeChanges().size();
    // Books the host wrote or removed are found when the library is next read.
    if (changes) LibraryCatalog::cardChanged();
    Ninep::takeFontsChanged();
    if (reopen) reader->openView();
    // The loan leaves the frame white: what is shown is drawn again in it, so that the next
    // update, which may change only part of the screen, sends the rest as it was.
    if (device.state == Device::State::Reading && reader && reader->book) reader->openPage();
    else if (device.state == Device::State::Menu && device.menuHandler) device.menuHandler->drawMenu();
    printf("9p: %s, %u changes\n", ended, (unsigned)changes);
    fflush(stdout);
    xSemaphoreGive(ninepDone);
}

static void countBooks()
{
    int books = 0, folders = 0, deepest = 0;
    int64_t from = esp_timer_get_time();
    std::vector<std::pair<std::string, int>> pending{{"/sdcard", 0}};
    while (!pending.empty()) {
        auto [dir, depth] = pending.back();
        pending.pop_back();
        DIR *d = opendir(dir.c_str());
        if (!d) continue;
        folders++;
        deepest = std::max(deepest, depth);
        while (struct dirent *e = readdir(d)) {
            std::string name = e->d_name;
            if (name.empty() || name[0] == '.' || name == "book_data" || name == "System Volume Information") continue;
            if (e->d_type == DT_DIR) pending.push_back({dir + "/" + name, depth + 1});
            else if (name.size() > 5 && strcasecmp(name.c_str() + name.size() - 5, ".epub") == 0) books++;
        }
        closedir(d);
    }
    printf("books: %d books in %d folders, %d deep, counted in %lld ms\n", books, folders, deepest,
           (long long)((esp_timer_get_time() - from) / 1000));
}

// The console's lines, read from the USB-Serial/JTAG port as they come.
static void consoleTask(void *) noexcept
{
    // Static, as a card path to remove can be long, and the task's stack is 4 KB.
    static char line[512];
    size_t length = 0;
    while (true) {
        uint8_t c;
        if (usb_serial_jtag_read_bytes(&c, 1, portMAX_DELAY) != 1) continue;
        if (c == '\r' || c == '\n') {
            line[length] = 0;
            if (length) {
                // The shown frame, as FBDUMP lines (debugDump.h), for a host to draw.
                // The main loop dumps it: the frame's other planes are drawn for it.
                if (strcmp(line, "fbdump") == 0) dumpOwed = true;
                else if (strcmp(line, "9p") == 0) {
                    ninepOwed = true;
                    Device::wake();
                    xSemaphoreTake(ninepDone, portMAX_DELAY);   // the port is the session's
                }
                else if (strcmp(line, "faces") == 0) facesOwed = true;   // TEMPORARY
                else if (strcmp(line, "books") == 0) booksOwed = true;   // TEMPORARY
                // TEMPORARY: one of the X3's keys pressed and let go, as its button would be.
                else if (strncmp(line, "x3key ", 6) == 0) {
                    static const char *names[X3Io::KEYS] = {"back", "confirm", "left", "right", "up", "down"};
                    int k = 0;
                    while (k < X3Io::KEYS && strcmp(line + 6, names[k]) != 0) k++;
                    if (k == X3Io::KEYS) printf("x3key: back, confirm, left, right, up, or down\n");
                    else {
                        Device::getInstance().queueKey(X3Io::KEY_PAGE, k, 0, true);
                        vTaskDelay(pdMS_TO_TICKS(80));
                        Device::getInstance().queueKey(X3Io::KEY_PAGE, k, 0, false);
                        printf("x3key %s: queued\n", names[k]);
                    }
                }
                // TEMPORARY: the catalog's runs removed, so the library is catalogued again
                // when next shown; "fresh", every book read rather than its record.
                else if (strncmp(line, "recatalog", 9) == 0) {
                    BookHandler::catalogReadsBooks = strstr(line, "fresh") != nullptr;
                    for (int n = 1;; n++)
                        if (unlink(("/sdcard/book_data/catalog/run-" + std::to_string(n)).c_str()) != 0) break;
                    printf("recatalog: runs removed%s\n", BookHandler::catalogReadsBooks ? "; books to be read" : "");
                }
                // TEMPORARY: the main task's state and the code addresses on its stack, from
                // its saved stack pointer up, for addr2line: where it waits.
                // TEMPORARY: a file read through, 4 KB at a time, reporting each megabyte, to
                // tell a card that fails at a place from a reader that does.
                else if (strncmp(line, "readfile ", 9) == 0) {
                    FILE *file = fopen(line + 9, "rb");
                    if (!file) printf("readfile: %s: %s\n", line + 9, strerror(errno));
                    else {
                        static uint8_t buffer[4096];
                        size_t total = 0, n;
                        int64_t from = esp_timer_get_time();
                        while ((n = fread(buffer, 1, sizeof buffer, file)) > 0) {
                            if ((total + n) / (1 << 20) != total / (1 << 20)) printf("readfile: %u MB\n", (unsigned)((total + n) >> 20));
                            total += n;
                        }
                        printf("readfile: %u bytes, %s, in %lld ms\n", (unsigned)total, ferror(file) ? strerror(errno) : "to the end",
                               (long long)((esp_timer_get_time() - from) / 1000));
                        fclose(file);
                    }
                }
                // TEMPORARY: a file, or an empty folder, removed from the card, which the X3
                // offers no host otherwise.
                else if (strncmp(line, "rm ", 3) == 0) {
                    const char *path = line + 3;
                    struct stat st;
                    int failed = stat(path, &st) != 0 ? -1 : S_ISDIR(st.st_mode) ? rmdir(path) : unlink(path);
                    printf("rm: %s: %s\n", path, failed ? strerror(errno) : "removed");
                }
                // The least of each task's stack left free since it began (its high-water mark):
                // what sizing BOARD_MAIN_STACK and BOARD_CONSOLE_STACK is measured by.
                else if (strcmp(line, "stack") == 0) {
                    printf("stack: main %u of %u bytes never used, console %u of %u\n",
                           mainTaskHandle ? (unsigned)uxTaskGetStackHighWaterMark(mainTaskHandle) : 0u,
                           (unsigned)BOARD_MAIN_STACK, (unsigned)uxTaskGetStackHighWaterMark(nullptr),
                           (unsigned)BOARD_CONSOLE_STACK);
                }
                else if (strcmp(line, "stall") == 0) reportStall();
                else if (strcmp(line, "where") == 0) reportWhere();
                else if (strcmp(line, "blocks") == 0) heapBlocks();
                // TEMPORARY: the open book's record deleted, and a restart, so it is counted
                // afresh (the X3's console has no "forget", which wants the book left).
                else if (strcmp(line, "unrecord") == 0) {
                    Device &device = Device::getInstance();
                    std::string path = device.activeBookPath;
                    std::string record = "/sdcard/book_data/" + path.substr(path.find_last_of('/') + 1) + ".json";
                    printf("unrecord: %s: %s\n", record.c_str(), unlink(record.c_str()) == 0 ? "deleted" : strerror(errno));
                    fflush(stdout);
                    vTaskDelay(pdMS_TO_TICKS(200));
                    esp_restart();
                }
                else if (strcmp(line, "where") == 0) {
                    TaskHandle_t main = xTaskGetHandle("main");
                    if (main) {
                        uint32_t *sp = *(uint32_t **)main;
                        printf("where: main state %d, sp %p\n", (int)eTaskGetState(main), sp);
                        for (int i = 0; i < 400; i++) {
                            uint32_t w = sp[i];
                            if ((w >= 0x42000000 && w < 0x42800000) || (w >= 0x40380000 && w < 0x403e0000))
                                printf("where: %d 0x%08lx\n", i, (unsigned long)w);
                        }
                    }
                }
                else if (!Console::line(line)) printf("console: unknown: %s\n", line);
                Device::wake();
            }
            length = 0;
        } else if (length < sizeof line - 1) line[length++] = (char)c;
    }
}

// The book to open: the one last read, else the first at the top of the card.
static std::string firstBook()
{
    std::string found;
    if (DIR *dir = opendir("/sdcard")) {
        while (struct dirent *entry = readdir(dir)) {
            std::string name = entry->d_name;
            if (name.size() > 5 && strcasecmp(name.c_str() + name.size() - 5, ".epub") == 0) {
                found = "/sdcard/" + name;
                break;
            }
        }
        closedir(dir);
    }
    return found;
}

// The book at path opened as a mode of its own (MenuHandler::changeToBook), as any opening is;
// failing, the menus.
static void openBook(const std::string &path)
{
    Device &device = Device::getInstance();
    memoryReport("before opening");
    heapCensus("before opening");
    if (path.empty() || !device.menuHandler->changeToBook(path.c_str())) {
        ESP_LOGE(TAG, "no book at %s", path.c_str());
        return;
    }
    memoryReport("opened");
    heapCensus("opened");
    ESP_LOGI(TAG, "opened: cache pool holds %u; main stack %u bytes never used", (unsigned)CachePool::held(), (unsigned)uxTaskGetStackHighWaterMark(nullptr));
}

// One pass of the main loop, as the simulator's: presses latched and dispatched, what they
// owe drawn, the console's requests done, drafts finished, the panel powered down after its
// hold, and the book counted in idle time.
// The power button held a second and a half: the reading position saved, a notice drawn, and
// deep sleep, from which the button starts the X3 afresh, at the book being read. (Standby
// after idle time waits for a sure sign of USB power: the gauge's current reads none on a full
// battery, plugged in or not.)
// Asleep by the power button, on purpose: waking then needs the button held, as a tap in a
// pocket woke the device (CrossInk's issue 717, CrossPoint's 3552). Kept in RTC memory.
RTC_NOINIT_ATTR static uint32_t sleptOnPurpose;
static const uint32_t SLEPT_MAGIC = 0x51ee9001;
// How long the button must be held, from the press that woke it.
static const int64_t WAKE_HOLD_US = 1000000;

// Early in the start, before anything is drawn: a wake from sleep on purpose whose press is
// let go within WAKE_HOLD_US goes back to sleep.
static void wakeOnlyByHold()
{
    if (sleptOnPurpose != SLEPT_MAGIC) return;
    if (!(esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_GPIO))) {
        sleptOnPurpose = 0;   // a reset or power: start
        return;
    }
    gpio_config_t button = {};
    button.pin_bit_mask = 1ULL << GPIO_NUM_3;
    button.mode = GPIO_MODE_INPUT;
    button.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&button);
    // The time since the chip started counts toward the hold.
    while (esp_timer_get_time() < WAKE_HOLD_US) {
        if (gpio_get_level(GPIO_NUM_3)) {
            esp_sleep_enable_gpio_wakeup_on_hp_periph_powerdown(1ULL << GPIO_NUM_3, ESP_GPIO_WAKEUP_GPIO_LOW);
            esp_deep_sleep_start();
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    sleptOnPurpose = 0;
}

static void powerButton()
{
    static int64_t heldSince = 0;
    if (!X3Io::powerDown()) {
        heldSince = 0;
        return;
    }
    int64_t now = esp_timer_get_time();
    if (!heldSince) heldSince = now;
    if (now - heldSince < 1500000) return;
    Device &device = Device::getInstance();
    ESP_LOGI(TAG, "power button: sleeping");
    if (device.state == Device::State::Reading && device.reader && device.reader->book) {
        device.reader->settle();
        device.bookHandler->savePosition(device.reader->book);
        device.bookHandler->saveOwed();
    }
    device.saveAppState();
    device.notificationHandler->drawPowerOffNotification();
    sleptOnPurpose = SLEPT_MAGIC;
    Device::shutdown();
}

static void pass()
{
    Device &device = Device::getInstance();
    powerButton();
    static bool noticeShown = false;
    static unsigned readiedPress = 0;
    static bool readyOwed = true;
    device.renderer->fontHandler.betweenPasses();
    device.deferDraws = true;
    uint32_t taken = device.pressesTaken;
    device.latchQueued();
    device.deferDraws = false;
    bool latched = device.pressesTaken != taken;
    device.setLatchTimeOut(INT32_MAX);
    device.deferDraws = true;
    device.dispatchPresses();
    device.deferDraws = false;
    readyOwed |= device.finishButtonActions();
    // A change between the menus and a book that a press asked for, once it has returned.
    device.menuHandler->changeOwed();
    if (device.lastPress != readiedPress) {
        readyOwed = true;
        noticeShown = false;
    }
    // Presses made while a press's actions ran wait 10 ms more; a pass that latched none lets
    // the next take one at once. Held off every pass, with a draw owed (which waits for no
    // press to be waiting) a pass came every 10 ms tick and found the wait not yet over, and
    // presses queued behind a double press sat for minutes, the draw waiting for them.
    device.resetLatchTimeOut(latched ? 10000 : 0);
    device.clearButtonLatches();
    Epd &epd = device.renderer->epd;
    if (device.drawOwed && !device.pressWaiting()) device.drawOwedNow();
    if (!device.drawOwed) device.bookHandler->saveOwed();
    // The reading position saved once the page has stood POSITION_IDLE_US after a turn, as the
    // Diptyx's loop saves it: saved only at the power button's sleep, a reset or a flat battery
    // reopened the book where it had last been opened. The loop passes at least once a second.
    if (device.state == Device::State::Reading && device.reader && device.reader->book) {
        static const Book *positionBook = nullptr;
        static int seenPage = -1, savedPage = -1;
        static int64_t turnedAt = 0;
        static const int64_t POSITION_IDLE_US = 3000000;
        Book *book = device.reader->book;
        int64_t now = esp_timer_get_time();
        if (book != positionBook) {
            positionBook = book;
            seenPage = savedPage = book->currentPage;
        }
        if (book->currentPage != seenPage) {
            seenPage = book->currentPage;
            turnedAt = now;
        }
        if (seenPage != savedPage && !device.buttonHeld() && now - turnedAt >= POSITION_IDLE_US) {
            device.bookHandler->savePosition(book);
            savedPage = seenPage;
        }
    }
    device.consoleAsked = false;
    readyOwed |= Console::serve(noticeShown);
    device.menuHandler->changeOwed();
    if (dumpOwed.exchange(false)) dumpDisplayedScreens();
    if (facesOwed.exchange(false)) OutlineFont::report();
    if (booksOwed.exchange(false)) countBooks();
    if (ninepOwed.exchange(false)) serveNinep();
    if (!device.drawOwed && esp_timer_get_time() >= epd.draftsFinishDue() && !device.pressWaiting()) epd.finishDrafts();
    if (readyOwed && !device.inputPending() && !device.pressWaiting() && !device.drawOwed && !epd.draftsPending()) {
        ESP_LOGI("EPD_MAIN", "ready %u", (unsigned)device.lastPress);
        ESP_LOGI(TAG, "memory: %u free, largest %u; display list %d of %d%s", (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT), DisplayList::used(), DisplayList::capacity(),
                 DisplayList::spoiled() ? ", spoiled" : "");   // TEMPORARY
        Memory::Region::report();   // TEMPORARY
        readiedPress = device.lastPress;
        readyOwed = false;
    }
    // A page shown with no menu over it: the interface fonts' faces, opened for a menu or the
    // status line, are closed until next drawn with (about 16 KB that a chapter's layout ran
    // out of after the in-book menu had opened them), and the menus' items let go, made
    // again when a menu is next shown (about 12 KB of what lasts).
    if (device.state == Device::State::Reading && device.reader && device.reader->state != Reader::State::BookMarkMenu &&
        !device.drawOwed && !device.pressWaiting()) {
        device.renderer->fontHandler.releaseUiFonts();
        device.renderer->fontHandler.releaseUnusedSizes();
        device.menuHandler->release();
    }
    if (esp_timer_get_time() - epd.DisplayPowerTimer > epd.holdUs() && epd.displaysPoweredOn && !device.inputPending() &&
        !device.pressWaiting())
        epd.SleepBoth();
    // Not yet: counting a book's pages in idle time breaks up the heap chapter by chapter
    // (2026-12-20, Mona Lisa Overdrive: after 13 chapters, 31 KB free in blocks of at most
    // 3.4 KB, and chapter 14's 6 KB text node did not fit; 18 KB the largest once counting
    // stopped, against 69 KB at opening), so its pages keep their estimated numbers for now.
    // if (device.state == Device::State::Reading && device.reader->book && !device.inputPending() && !device.drawOwed)
    //     device.reader->paginateInBackground();
}

static void mainTask(void *) noexcept
{
    Memory::guarded("main", [] {
        Memory::setMainTask();
        mainTaskHandle = xTaskGetCurrentTaskHandle();
        Memory::setWaker(Device::wake);
        static cJSON_Hooks hooks = {memoryJsonAllocate, memoryFree};   // the json pool's (allocation.h)
        cJSON_InitHooks(&hooks);
        Device::getInstance().keyDispatcher = dispatchButtonKey;   // the buttons, as keys (x3Io.h)
        Device &device = Device::getInstance();
        memoryReport("main task");
        Renderer *renderer = new Renderer();
        device.renderer = renderer;
        renderer->init();
        Reader *reader = new Reader();
        device.reader = reader;
        renderer->framebuffer = reader->leftPageFrameBuffer;
        memoryReport("renderer and frame");
        // The card after the panel, which brought up the bus they share.
        device.sd = new SDCard("/sdcard", GPIO_NUM_8, GPIO_NUM_10, GPIO_NUM_7);
        NotificationHandler *notices = new NotificationHandler(renderer);
        device.notificationHandler = notices;
        if (!device.sd->mountedSuccesfully) {
            notices->drawSDcardErrorNotification();
            // Tried again in half a minute, as well as at the power button: a card that failed
            // once (left mid-command by a reset) mounts when its power is cut and restored.
            esp_sleep_enable_timer_wakeup(30ULL * 1000 * 1000);
            sleptOnPurpose = 0;   // not the user's sleep: a tap wakes it
            Device::shutdown();
        }
        memoryReport("card");
        // What the main task allocates from here on comes from pages of its lifetimes, the
        // rest of the heap left to the other tasks and the C library (allocation.h).
        Memory::startPages(BOARD_PAGE_RESERVE);
        memoryReport("pages");
        Translation::scan();
        Translation::use(Device::savedLanguage());
        memoryReport("translations");
        StyleSheet::prepareDefaults();
        PointStore::prepare();   // the paths of FreeType's stash files, kept from here on
        memoryReport("default style sheet");
        renderer->fontHandler.indexFonts();
        memoryReport("fonts");
        MenuHandler *menus = new MenuHandler(renderer);
        device.menuHandler = menus;
        memoryReport("menus");
        BookHandler *books = new BookHandler();
        device.bookHandler = books;
        device.loadAppState();
        device.initADC();
        memoryReport("books, state, and gauge");
        device.loadSettings();
        memoryReport("settings");
        device.applyMenuFont();
        menus->updateMenuSize();
        memoryReport("menu font");
        device.saveSettings();
        device.loadFont();
        memoryReport("book font");
        device.configureButtons();
        memoryReport("buttons");
        ESP_LOGI(TAG, "main task's stack: %u bytes never used", (unsigned)uxTaskGetStackHighWaterMark(nullptr));
        heapCensus("after startup");
        // The first allocation that fails takes a census of what holds the memory.
        heap_caps_register_failed_alloc_callback([](size_t size, uint32_t caps, const char *function) {
            static int taken = 0;
            if (consoleLent || taken++ >= 12) return;
            printf("census: an allocation of %u bytes failed (caps 0x%x, %s)\n", (unsigned)size, (unsigned)caps,
                   function ? function : "?");
            heapCensus("at the failure");
        });
        std::string path = device.state == Device::State::Reading && !device.activeBookPath.empty() ? device.activeBookPath : firstBook();
        // A book read last that is gone from the card (a card changed, a book deleted) is not
        // opened: its record would be made from nothing, and the reader left without a book.
        struct stat st;
        if (!path.empty() && stat(path.c_str(), &st) != 0) {
            ESP_LOGW(TAG, "%s is gone from the card", path.c_str());
            path = firstBook();
        }
        ESP_LOGI(TAG, "opening %s", path.c_str());
        // Watched from here, so a startup that stops (opening the book) is caught as a pass is.
        xTaskCreate(stallMonitor, "stall", 2048, xTaskGetCurrentTaskHandle(), 10, nullptr);   // TEMPORARY
        // Without a book open, the menus (changeToBook, failing, has changed to them). Opening
        // that runs short goes to the shortage's recovery, as a pass's does, and the loop starts
        // all the same: it ended the main task, its guard saying only "main: out of memory", and
        // the X3 was left at "starting" (The Burden reopened after a layout change, its chapters
        // before the position counted again).
        if (path.empty()) device.menuHandler->changeToMenus();
        else try {
            openBook(path);
        } catch (const std::bad_alloc &) {
            recoverFromShortage("out of memory opening the book");
        } catch (const std::exception &e) {
            recoverFromShortage(e.what());
        }
        Console::mainLoopRunning = true;        // A pass that throws is abandoned, as on the Diptyx (main.cpp's loop), and the loop
        // goes on; a throw that ended the task left the X3 drawn but deaf.
        while (true) try {
            passes++;
            pass();
            device.waitForInput(device.inputPending() || device.drawOwed ? 0 : 1000000);
        } catch (const std::bad_alloc &) {
            recoverFromShortage("out of memory");
        } catch (const std::exception &e) {
            recoverFromShortage(e.what());
        }
    });
    vTaskDelete(nullptr);
}

extern "C" void app_main()
{
    wakeOnlyByHold();
    heapCensus("app_main");   // TEMPORARY
    esp_err_t err = nvs_flash_init();
    heapCensus("nvs");   // TEMPORARY
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "settings partition unreadable (%s)", esp_err_to_name(err));
    }
    // The console's output through the driver, which its reading needs.
    usb_serial_jtag_driver_config_t console = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    usb_serial_jtag_driver_install(&console);
    usb_serial_jtag_vfs_use_driver();
    ninepDone = xSemaphoreCreateBinary();
    xTaskCreate(consoleTask, "console", BOARD_CONSOLE_STACK, nullptr, 5, nullptr);
    xTaskCreate(mainTask, "main", BOARD_MAIN_STACK, nullptr, 5, nullptr);
}

// The X3 has no power latch: off is deep sleep, which the power button (GPIO3, low when
// pressed) ends with a start afresh.
void Device::shutdown()
{
    waitForDisplays();
    while (gpio_get_level(GPIO_NUM_3) == 0) vTaskDelay(1);   // let go first
    esp_sleep_enable_gpio_wakeup_on_hp_periph_powerdown(1ULL << GPIO_NUM_3, ESP_GPIO_WAKEUP_GPIO_LOW);
    esp_deep_sleep_start();
}
