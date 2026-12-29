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
// The simulator's start and main loop. It starts as the firmware's app_main does from the
// renderer on, without the USB question, safe boot, or deep sleep, then runs the main loop's
// part that takes presses: latched as the device latches them and acted on by the firmware's
// own dispatch (Device::dispatchPresses).
//
// Usage: duodecimo-simulator [--card DIR] [--state DIR] [--assets DIR] [--scale N]
//                            [--soft-keyboard] [--headless] [-v]
//   --card    the folder standing in for the card (default: ~/.local/share/duodecimo on
//             Linux, %LOCALAPPDATA%\Duodecimo on Windows; Paths::useDefaults)
//   --state   where settings and /littlefs are kept (default: ~/.config/duodecimo on Linux,
//             %APPDATA%\Duodecimo on Windows)
//   --assets  the folder /assets is, with the manual (default: the firmware's data/ folder)
//   --scale   the window's size, as a multiple of the panels' pixels
//   --soft-keyboard  notes and text boxes show the soft keyboard, as a device without a
//             keyboard does, rather than take the computer's
//   --headless no window: commands on standard input, one a line: press NAME (pageleft,
//              pageright, up, down, left, right, middle; each after the one before's
//              double-press window), jump forward, jump back (a chapter in a book, a
//              page of a list), back, open PATH (a book on the card), sleep MS,
//              shot FILE.png, type TEXT and key NAME (as the device's console's, into an
//              open note or text box), quit
//   --console PATH a pseudo-terminal linked at PATH stands for the device's console port:
//              the console's commands that drive the interface (console.cpp) and "status",
//              with the firmware's log, so duodecimo.harness and the device tests drive the
//              simulator as they drive the device (pytest --simulator), and "shot PATH" in
//              place of the device's screen dump, for tours; not on Windows
//   --model    the device's time, modeled (host/clock.h): presses MS NAME..., wait MS,
//              scenario NAME, console LINE, and clock as commands; --cpu-ratio R and
//              --card-costs SPEC adjust it (duodecimo-simulator.1)
#include "paths.h"
#include "allocation.h"
#include "console.h"
#ifdef HAVE_TLSF
#include "tlsfHeap.h"
#include <dlfcn.h>
#endif
#include "systemFonts.h"
#include "sim.h"
#include "miniCSS.h"
#include "pointStore.h"
#include "clock.h"
#include "cardModel.h"
#include "response.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "bluetooth.h"
#include "bookFontCache.h"
#include "bookHandler.h"
#include "device.h"
#include "frame.h"
#include "cJSON.h"
#include "menuHandler.h"
#include "miniz_custom.h"
#include "noteEditor.h"
#include "notificationHandler.h"
#include "reader.h"
#include "renderer.h"
#include "translation.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstring>
#include <deque>
#include <iostream>
#include <mutex>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <termios.h>
#endif
#include "esp_log.h"

int64_t last_interaction_time = 0;

#ifdef HAVE_TLSF
// The heap as it stood at the first allocation that failed, to the file $OOM_DUMP names, in
// the form "heap dump" writes.
extern "C" void memoryFailed(void)
{
    if (const char *path = getenv("OOM_DUMP")) {
        Sim::HostMemory host;
        tlsfHeapDump(path);
    }
    // Each pool's blocks as they stood, to the directory $OOM_POOLS names.
    if (const char *dir = getenv("OOM_POOLS")) {
        Sim::HostMemory host;
        Memory::Pool::dumpAll(dir);
    }
}
#endif

namespace Sim {
bool deviceHeap = false;
bool verbose = false;
bool console = false;
bool softKeyboard = false;
static char **arguments;
static std::vector<uint8_t> pages[2] = {std::vector<uint8_t>(PAGE_PIXELS, 255), std::vector<uint8_t>(PAGE_PIXELS, 255)};
static std::atomic<uint32_t> shownUpdates{0};
static std::mutex pagesLock;

void restart()
{
    fflush(nullptr);
#ifdef _WIN32
    _execv(arguments[0], arguments);
#else
    execv("/proc/self/exe", arguments);
#endif
    _exit(1);
}

// A page's frame as the screen dump reads it (host/duodecimo/console.py): x from the right of
// the panel's byte rows, y down them, a bit in each plane: low and high, four grays. Drawn
// into the page kept, as a copy made for each update came from the emulated heap (--tlsf),
// which the device's panels take nothing from.
void showPage(bool left, const unsigned char *frame)
{
    static const uint8_t GRAYS[2][2] = {{255, 170}, {85, 0}};
    std::lock_guard<std::mutex> guard(pagesLock);
    std::vector<uint8_t> &page = pages[left];
#if BOARD_ONE_PLANE
    // A frame of one plane holds one threshold of ink: each is drawn again from the display
    // list (displayList.h), and a pixel's level is how many it reaches. Pictures, kept as
    // drawn, are the same in all three.
    static unsigned char planes[3][PLANE_BYTES];
    Renderer *renderer = Device::getInstance().renderer;
    for (int t = 1; t <= 3; t++) {
        memcpy(planes[t - 1], frame, PLANE_BYTES);
        if (renderer && DisplayList::hasGrays()) DisplayList::replay(*renderer, planes[t - 1], t);
    }
    for (int y = 0; y < EPD_WIDTH; y++)
        for (int x = 0; x < EPD_HEIGHT; x++) {
            int at = y / 8 + (EPD_HEIGHT - 1 - x) * (EPD_WIDTH / 8), bit = 1 << (7 - y % 8);
            int level = !!(planes[0][at] & bit) + !!(planes[1][at] & bit) + !!(planes[2][at] & bit);
            page[y * EPD_HEIGHT + x] = (const uint8_t[]){255, 170, 85, 0}[level];
        }
    shownUpdates++;
    return;
#endif
    for (int y = 0; y < EPD_WIDTH; y++)
        for (int x = 0; x < EPD_HEIGHT; x++) {
            int at = y / 8 + (EPD_HEIGHT - 1 - x) * (EPD_WIDTH / 8), bit = 1 << (7 - y % 8);
            page[y * EPD_HEIGHT + x] = GRAYS[(frame[at] & bit) != 0][(frame[at + PLANE_BYTES] & bit) != 0];
        }
    shownUpdates++;
}

const std::vector<uint8_t> &page(bool left) { return pages[left]; }
uint32_t updates() { return shownUpdates; }

bool savePng(const std::string &path)
{
    // The pages, a gutter of 24 pixels between them, on gray, as duodecimo capture draws them.
    const int border = 24, pageW = EPD_HEIGHT, pageH = EPD_WIDTH;
    const int width = BOARD_PAGES * pageW + (BOARD_PAGES + 1) * border, height = pageH + 2 * border;
    // Outside the device's heap, which a strict one (--tlsf-strict) would refuse it from.
    HostMemory host;
    std::unique_ptr<uint8_t, void (*)(void *)> image((uint8_t *)malloc((size_t)width * height), free);
    if (!image) return false;
    memset(image.get(), 160, (size_t)width * height);
    {
        std::lock_guard<std::mutex> guard(pagesLock);
        for (int side = 0; side < BOARD_PAGES; side++)
            for (int y = 0; y < pageH; y++)
                memcpy(&image.get()[(border + y) * width + border + side * (pageW + border)], &pages[side == 0][y * pageW], pageW);
    }
    size_t length = 0;
    void *png = tdefl_write_image_to_png_file_in_memory_ex(image.get(), width, height, 1, &length, 6, false);
    if (!png) return false;
    FILE *f = fopen(path.c_str(), "wb");
    bool ok = f && fwrite(png, 1, length, f) == length;
    if (f) fclose(f);
    mz_free(png);
    return ok;
}
} // namespace Sim

static const struct { const char *name; gpio_num_t pin; } BUTTONS[] = {
    {"pageleft", PAGE_LEFT_BUTTON}, {"pageright", PAGE_RIGHT_BUTTON}, {"up", ARROW_UP_BUTTON},
    {"down", ARROW_DOWN_BUTTON},    {"left", ARROW_LEFT_BUTTON},      {"right", ARROW_RIGHT_BUTTON},
    {"middle", MIDDLE_BUTTON},
};

// Commands from standard input (headless) or the window, taken by the main loop: in the
// host's memory, as the device holds no such queue.
static std::mutex commandsLock;
static std::deque<Sim::HostString, Sim::HostAllocator<Sim::HostString>> commands;
static std::atomic<bool> quitting{false};
static bool headlessPresses = false; // scripted presses are spaced as a hand's

void simCommand(const std::string &command)
{
    std::lock_guard<std::mutex> guard(commandsLock);
    commands.push_back(Sim::HostString(command.begin(), command.end()));
}

static bool takeCommand(std::string &command)
{
    std::lock_guard<std::mutex> guard(commandsLock);
    if (commands.empty()) return false;
    // The computer's, outside the firmware's pools: the command is held while it runs,
    // across the change of mode it may make (Memory::enterMode), which it would outlive.
    Memory::OutsidePools outside;
    Sim::HostMemory host;
    command.assign(commands.front().begin(), commands.front().end());
    commands.pop_front();
    return true;
}

// Text typed or pasted is given to the main loop a little at a time, the rest put back first
// in line, so its events, two a key, do not overrun the input queue (64 events).
static const size_t TYPED_A_PASS = 16;
// Code points from one on, as UTF-8.
static std::string utf8From(const std::vector<int> &text, size_t from)
{
    std::string out;
    for (size_t i = from; i < text.size(); i++) {
        int c = text[i];
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) { out += (char)(0xC0 | c >> 6); out += (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { out += (char)(0xE0 | c >> 12); out += (char)(0x80 | (c >> 6 & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
        else { out += (char)(0xF0 | c >> 18); out += (char)(0x80 | (c >> 12 & 0x3F)); out += (char)(0x80 | (c >> 6 & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
    }
    return out;
}
// Presses at chosen times ("presses MS BUTTON..."), as a hand moving through a menu makes
// them, each queued at its time by a model thread of its own, whatever the main task is
// doing then, as the device's input task queues them.
namespace {
struct Scheduled {
    int64_t at;
    gpio_num_t pin;
};
std::mutex scheduleLock;
std::deque<Scheduled> scheduled;
SemaphoreHandle_t scheduleGiven;
std::atomic<int> pressesScheduled{0};

void injector(void *)
{
    for (;;) {
        xSemaphoreTake(scheduleGiven, portMAX_DELAY);
        for (;;) {
            Scheduled s;
            {
                std::lock_guard<std::mutex> g(scheduleLock);
                if (scheduled.empty()) break;
                s = scheduled.front();
                scheduled.pop_front();
            }
            int64_t wait = s.at - Clock::now();
            if (wait > 0) Clock::sleepFor(wait);
            Device::getInstance().queueButton(s.pin, true);
            Device::wake();
            pressesScheduled--;
        }
    }
}

void schedulePress(int64_t at, gpio_num_t pin)
{
    if (!scheduleGiven) {
        scheduleGiven = xSemaphoreCreateBinary();
        xTaskCreate(injector, "presses", 4096, nullptr, 1, nullptr);
    }
    {
        std::lock_guard<std::mutex> g(scheduleLock);
        scheduled.push_back({at, pin});
    }
    pressesScheduled++;
    xSemaphoreGive(scheduleGiven);
}
}

static void pass();
static void idleStep(int64_t limit);
static bool paginating = false;   // the last pass counted the book's pages in the background

static bool yielded = false;
static void putBack(const std::string &command)
{
    std::lock_guard<std::mutex> guard(commandsLock);
    commands.push_front(Sim::HostString(command.begin(), command.end()));
    yielded = true;
}

void glyphCheck(const std::string &arguments);   // host/glyphCheck.cpp

static void run(const std::string &command)
{
    Device &device = Device::getInstance();
    if (command.rfind("press ", 0) == 0) {
        // A scripted press comes after the double-press window (the page buttons' half
        // second) of the one before, as a hand's would: two at once are a double press,
        // which jumps a page.
        static int64_t lastPress = 0;
        int64_t window = std::max(device.deviceSettings.doubleTapMs, device.deviceSettings.doubleTapJoystickMs) * 1000LL + 50000;
        int64_t wait = lastPress + window - esp_timer_get_time();
        if (headlessPresses && wait > 0) {
            if (Clock::modeled) Clock::idleUntil(esp_timer_get_time() + wait);
            else usleep(wait);
        }
        // A hand's press comes after the loop has rested, not within the 10 ms after a pass
        // that holds presses back (Device::resetLatchTimeOut), as a script's would.
        if (Clock::modeled) Clock::idleUntil(esp_timer_get_time() + 11000);
        lastPress = esp_timer_get_time();
        for (const auto &button : BUTTONS)
            if (command.substr(6) == button.name) {
                device.queueButton(button.pin, true);
                return;
            }
        fprintf(stderr, "no such button: %s\n", command.c_str() + 6);
#ifdef HAVE_TLSF
    } else if (command.rfind("mark ", 0) == 0) {
        tlsfHeapMark(atoi(command.c_str() + 5));
        Paths::cardLookups = 0;
    } else if (command == "heap") {
        size_t free, largest;
        long failed;
        tlsfHeapInfo(free, largest, failed);
        TlsfHeapStats s = tlsfHeapStats();
        printf("heap: free %zu K, largest %zu K, failed %ld; since mark: peak in use %zu K, lowest largest %zu K, "
               "%ld allocations, %ld frees, %zu K allocated, %ld card lookups\n",
               free / 1024, largest / 1024, failed, s.peakInUse / 1024, s.lowLargest / 1024, s.taken, s.released,
               s.bytesTaken / 1024, Paths::cardLookups);
        // The largest block asked for since the mark, and its call stack, for addr2line.
        printf("heap: largest asked %zu bytes, from", s.largestAsked);
        for (int i = 0; i < s.largestDepth; i++) {
            Dl_info info;
            if (dladdr(s.largestFrames[i], &info) && info.dli_fname)
                printf(" %s+0x%lx", strrchr(info.dli_fname, '/') ? strrchr(info.dli_fname, '/') + 1 : info.dli_fname,
                       (unsigned long)((char *)s.largestFrames[i] - (char *)info.dli_fbase));
        }
        printf("\n");
        fflush(stdout);
        Memory::Region::report();
    } else if (command.rfind("glyphs ", 0) == 0) {
        // "glyphs FONT PIXELS [gray] [from FIRST] [to LAST]": every glyph of a font drawn and
        // hashed (host/glyphCheck.cpp).
        glyphCheck(command.substr(7));
    } else if (command == "faces") {   // TEMPORARY
        OutlineFont::report();
        fflush(stdout);
    } else if (command == "heap trace" || command.rfind("heap trace ", 0) == 0) {
        // Each allocation from now on, with its call stack, to the file named; none stops.
        tlsfHeapTrace(command.size() > 11 ? command.c_str() + 11 : nullptr);
        printf("heap trace %s\n", command.size() > 11 ? command.c_str() + 11 : "stopped");
        fflush(stdout);
    } else if (command.rfind("defaults write ", 0) == 0) {
        // The reader's defaults compiled as a sheet for the card, to PATH (under /sdcard), for
        // tools/default-sheet to make src/defaultSheet.h of.
        bool written = StyleSheet::compileDefaults(command.substr(15));
        printf("defaults %s\n", written ? "written" : "not written");
        fflush(stdout);
    } else if (command == "defaults check") {
        printf("defaults %s\n", StyleSheet::defaultsCurrent() ? "current" : "stale: make src/defaultSheet.h again (tools/default-sheet)");
        fflush(stdout);
    } else if (command == "pools report") {
        // The pages each pool holds, and (the budget survey) each kind's most, logged.
        Sim::HostMemory host;
        Memory::Pool::report();
        printf("pools reported\n");
        fflush(stdout);
    } else if (command.rfind("pools dump ", 0) == 0) {
        // Each pool's blocks, with their call stacks, to DIR/NAME.tsv: what is held now; and
        // the pages each holds, logged.
        Sim::HostMemory host;
        Memory::Pool::dumpAll(command.c_str() + 11);
        Memory::Pool::report();
        printf("pools dumped %s\n", command.c_str() + 11);
        fflush(stdout);
    } else if (command == "access start") {
        // From now on, which of the heap's pages are read and written; "access dump FILE"
        // writes them and stops, so the heap and pools can be dumped untracked.
        tlsfHeapAccessStart();
        printf("access started\n");
        fflush(stdout);
    } else if (command == "sites start" || command.rfind("sites dump ", 0) == 0) {
        // Allocations by call stack since the last: written to the file named, and counted afresh.
        tlsfHeapSites(command.size() > 11 ? command.c_str() + 11 : nullptr);
        printf("sites %s\n", command.size() > 11 ? command.c_str() + 11 : "started");
        fflush(stdout);
    } else if (command.rfind("cap ", 0) == 0 || command == "cap") {
        // "cap BYTES [refuse]": from now on, each request over BYTES reported with its call
        // stack (and refused with "refuse"); "cap 0" ends it; "cap" alone counts them.
        if (command.size() > 4) {
            char mode[16] = "";
            unsigned long bytes = 0;
            sscanf(command.c_str() + 4, "%lu %15s", &bytes, mode);
            tlsfHeapCap(bytes, strcmp(mode, "refuse") == 0);
            printf("cap %lu%s\n", bytes, strcmp(mode, "refuse") == 0 ? " refusing" : "");
        } else {
            printf("cap: %ld requests over it\n", tlsfHeapOverCap());
        }
        fflush(stdout);
    } else if (command == "access tick") {
        tlsfHeapAccessTick();
    } else if (command.rfind("access dump ", 0) == 0) {
        tlsfHeapAccessDump(command.c_str() + 12);
        printf("access dumped %s\n", command.c_str() + 12);
        fflush(stdout);
    } else if (command.rfind("heap dump ", 0) == 0) {
        Sim::HostMemory host;
        tlsfHeapDump(command.c_str() + 10);
        printf("heap dumped %s\n", command.c_str() + 10);
        fflush(stdout);
#endif
    } else if (command.rfind("shot ", 0) == 0) {
        Clock::Uncounted simulators;
        if (!Sim::savePng(command.substr(5))) fprintf(stderr, "could not write %s\n", command.c_str() + 5);
        else printf("shot %s\n", command.c_str() + 5);
        fflush(stdout);
    } else if (command == "jump forward" || command == "jump back") {
        // Page Down and Page Up: a chapter in a book, a page of a menu or list, as a double
        // press does on the device.
        bool forward = command == "jump forward";
        bool reading = device.state == Device::State::Reading && device.reader && device.reader->state == Reader::State::Reading;
        gpio_num_t pin = reading ? (forward ? PAGE_RIGHT_BUTTON : PAGE_LEFT_BUTTON) : (forward ? ARROW_DOWN_BUTTON : ARROW_UP_BUTTON);
        device.queueButton(pin, true, true);
    } else if (command.rfind("open ", 0) == 0) {
        // A book by its path on the card, as the device's console opens one: the one being
        // read saved, then opened as the library's Center opens it.
        std::string path = command.substr(5);
        if (path.rfind("/sdcard/", 0) != 0) path = "/sdcard" + std::string(path[0] == '/' ? "" : "/") + path;
        Book *found = nullptr;
        for (Book *book : device.bookHandler->bookList)
            if (book->path == path) found = book;
        if (!found) fprintf(stderr, "no such book: %s\n", path.c_str());
        else {
            if (device.state == Device::State::Reading && device.reader->book) {
                device.bookHandler->saveBook(device.reader->book);
                device.state = Device::State::Menu;
            }
            device.menuHandler->openBook(found);
        }
    } else if (command.rfind("type ", 0) == 0) {
        // Typed as a keyboard types, into an open note or text box, as the console's is.
        std::string text = command.substr(5);
        NoteEditor::instance().console(("type " + text.substr(0, TYPED_A_PASS)).c_str());
        if (text.size() > TYPED_A_PASS) putBack("type " + text.substr(TYPED_A_PASS));
    } else if (command.rfind("key ", 0) == 0) {
        NoteEditor::instance().console(command.c_str());
    } else if (command.rfind("paste ", 0) == 0) {
        // The computer's clipboard, typed in its characters, its line ends as Enter.
        std::vector<int> text = utf8ToCodePoints(command.substr(6));
        size_t n = 0;
        for (; n < text.size() && n < TYPED_A_PASS; n++) {
            if (text[n] == '\r') continue;
            if (text[n] == '\n') {
                Bluetooth::deliver({7, 0x28, 0, true});
                Bluetooth::deliver({7, 0x28, 0, false});
            } else device.queueText(text[n]);
        }
        if (n < text.size()) putBack("paste " + utf8From(text, n));
    } else if (command == "back") {
        // Escape, as a keyboard's: from a book to its menu, otherwise up a level.
        device.queueButton(device.backButton(), true);
    } else if (command.rfind("presses ", 0) == 0) {
        // "presses MS BUTTON...": the buttons pressed MS apart, the first now, each queued at
        // its time whatever the firmware is doing (with --model, in the device's time).
        std::vector<std::string> words;
        size_t at = 8;
        while (at < command.size()) {
            size_t end = command.find(' ', at);
            if (end == std::string::npos) end = command.size();
            if (end > at) words.push_back(command.substr(at, end - at));
            at = end + 1;
        }
        if (words.size() < 2) fprintf(stderr, "presses MS BUTTON...\n");
        else {
            int64_t interval = atoll(words[0].c_str()) * 1000, when = esp_timer_get_time();
            for (size_t i = 1; i < words.size(); i++, when += interval)
                for (const auto &button : BUTTONS)
                    if (words[i] == button.name) schedulePress(when, button.pin);
        }
    } else if (command == "clock") {
        printf("%s\n", Clock::stats().c_str());
        fflush(stdout);
    } else if (command.rfind("console ", 0) == 0) {
        // "console LINE": a line the device's console takes (cache budget, select, set, ...).
        if (!Console::line(command.c_str() + 8)) fprintf(stderr, "console: not taken: %s\n", command.c_str() + 8);
    } else if (command.rfind("scenario ", 0) == 0 && command.size() > 9) {
        // "scenario NAME": a scenario starts, in the log (for the accounts) and the card's trace.
        ESP_LOGI("sim", "=== scenario %s", command.c_str() + 9);
        CardModel::mark(command.substr(9));
    } else if (command == "close view") {
        // "close view": the open book's view closed, as the X3 closes it running short, so
        // the next spread is laid out from state opened afresh (its faces, its page data).
        if (device.reader) device.reader->closeView();
        printf("view closed\n");
        fflush(stdout);
    } else if (command == "release") {
        // The caches give way, as a failed allocation would have them, until none frees more:
        // then "pools dump" shows what they cannot give back.
        int passes = 0;
        while (passes < 64 && Memory::release()) passes++;
        printf("released in %d passes\n", passes);
        fflush(stdout);
    } else if (command.rfind("fail every ", 0) == 0) {
        // "fail every N [SIZE]": every Nth allocation on the main task from now fails, or
        // every Nth of SIZE bytes (allocation.h); 0 stops it.
        char *end;
        long every = strtol(command.c_str() + 11, &end, 10);
        size_t size = strtoul(end, nullptr, 10);
        Memory::failEvery(every, size);
        printf("fail every %ld, size %zu\n", every, size);
        fflush(stdout);
    } else if (command.rfind("wait ", 0) == 0) {
        // "wait MS": as long passes with nothing pressed, the main loop running (with --model,
        // in the device's time: the book's pages counted meanwhile, the panels powered down).
        int64_t until = esp_timer_get_time() + atoll(command.c_str() + 5) * 1000;
        while (esp_timer_get_time() < until && !quitting) {
            pass();
            if (Clock::modeled) idleStep(until);
            else usleep(10000);
        }
    } else if (command.rfind("sleep ", 0) == 0) {
        // The main loop waits too, so the book's pages are not counted meanwhile.
        if (Clock::modeled) Clock::idleUntil(esp_timer_get_time() + atoll(command.c_str() + 6) * 1000);
        else usleep(atoi(command.c_str() + 6) * 1000);
    } else if (command == "idle") {
        // The open book's pages counted to the end, as the main loop counts them while
        // nothing is pressed.
        while (device.state == Device::State::Reading && device.reader->book && device.reader->paginateInBackground())
            ;
    } else if (command == "quit") {
        quitting = true;
    } else if (!command.empty()) {
        fprintf(stderr, "unknown command: %s\n", command.c_str());
    }
}

// The firmware's startup, from app_main, as far as the host has it.
namespace Sim {
static std::string copiedText;
bool typing()
{
    Device &device = Device::getInstance();
    return device.state == Device::State::Notes ||
           (device.state == Device::State::Menu && device.menuHandler && device.menuHandler->typingText());
}
std::string takeCopied()
{
    std::string text;
    text.swap(copiedText);
    return text;
}
} // namespace Sim

static void start()
{
    // This thread is the firmware's main task, whose caches give way when an allocation
    // fails, as main_task makes it on the device; until it is named, none ever did. Its
    // computing is the device's time, with --model.
    Memory::setMainTask();
#if !BOARD_PSRAM
    // The console's task and this one, made by app_main from the heap before anything else
    // (x3Main.cpp).
    Sim::takeTaskMemory(BOARD_CONSOLE_STACK);
    Sim::takeTaskMemory(BOARD_MAIN_STACK);
    // What ESP-IDF's drivers the simulator has not (USB's serial driver, NVS, FatFS, the SD
    // card's host) hold from then on, as the X3's census after startup counts them beyond
    // the firmware's: three larger blocks and about 115 small ones (14 KB less the 3.8 KB of
    // the firmware's own the simulator makes too), most made after the pages are taken
    // (below), as the device then keeps 17 pages and 57 KB. Kept, as theirs are.
    static const size_t DRIVER_BLOCKS[] = {1472, 2688, 1024};
    static const int DRIVER_SMALL = 92, DRIVER_SMALL_BEFORE = 20, DRIVER_SMALL_AFTER = 95;
    // Each stored through a volatile, so the compiler cannot drop them as unused.
    static void *volatile driver;
    if (Sim::deviceHeap) {
        for (size_t size : DRIVER_BLOCKS) driver = malloc(size);
        for (int i = 0; i < DRIVER_SMALL_BEFORE; i++) driver = malloc(DRIVER_SMALL);
    }
#endif
    // cJSON's blocks through Memory, as both boards' main tasks set them.
    static cJSON_Hooks hooks = {memoryJsonAllocate, memoryFree};
    cJSON_InitHooks(&hooks);
    Clock::setMainThread();
    Response::cardKinds = CardModel::totals;
    Device &device = Device::getInstance();
    // Keys and typed characters go where the firmware's main loop sends them, and what a note
    // copies is kept for the computer's clipboard.
    device.keyDispatcher = dispatchKey;
    NoteEditor::copied = [](const std::string &text) { Sim::copiedText = text; };
    Renderer *renderer = new Renderer();
    device.renderer = renderer;
    renderer->init();
    Reader *reader = new Reader();
    device.reader = reader;
    renderer->framebuffer = reader->leftPageFrameBuffer;
    NotificationHandler *notices = new NotificationHandler(renderer);
    device.notificationHandler = notices;
    device.sd = new SDCard();
    // Pages, as the X3's main task takes them after the card (allocation.h); none with PSRAM.
    // $DUODECIMO_NO_POOLS leaves them out, so every block is the heap's own, with
    // AddressSanitizer's red zones around it: a pool's blocks lie side by side in its pages,
    // where a write past one's end goes unseen until something trips on it.
    if (!getenv("DUODECIMO_NO_POOLS")) Memory::startPages(BOARD_PAGE_RESERVE);
#if !BOARD_PSRAM
    if (Sim::deviceHeap)
        for (int i = 0; i < DRIVER_SMALL_AFTER; i++) driver = malloc(DRIVER_SMALL);
#endif
    Translation::scan();
    Translation::use(Device::savedLanguage());
    StyleSheet::prepareDefaults();  // as app_main makes them, before the fonts
    PointStore::prepare();
    srgbTable();
    renderer->fontHandler.indexFonts();
    BookFontCache::emptyIfAsked();
    MenuHandler *menus = new MenuHandler(renderer);
    device.menuHandler = menus;
    BookHandler *books = new BookHandler();
    device.bookHandler = books;
    device.loadAppState();
    device.initADC();
    device.loadSettings();
    device.applyMenuFont();
    menus->updateMenuSize();
    device.saveSettings();
    // Double presses are off: a keyboard's presses come close together, and Page Up and Page
    // Down jump as a double press does (run, "jump"). With --model they are as the device
    // has them, so presses made close together ("presses") are taken as the device takes them.
    if (!Clock::modeled) {
        device.deviceSettings.doubleTapMs = 0;
        device.deviceSettings.doubleTapJoystickMs = 0;
    }
    device.loadFont();
    if (!BOARD_PSRAM) {
        // As the X3 starts (x3Main.cpp): the library is not listed, its menu read from the
        // catalog when entered; the book read last is opened from its record. The menus are
        // made when the menus' mode is entered, in its pool, as the device makes them: their
        // settings' values set here, before either mode, made them in what lasts.
        struct stat st;
        std::string path = device.state == Device::State::Reading ? device.activeBookPath : std::string();
        // Each a mode of its own (MenuHandler::changeToBook), which fails to the menus.
        if (!path.empty() && stat(path.c_str(), &st) == 0) menus->changeToBook(path.c_str());
        else menus->changeToMenus();
        return;
    }
    books->listBooks();
    menus->updateSettingsValues();
    menus->layoutLibraryMenu();
    menus->updateFontSelect();
    menus->updateFontSize();
    Book *book = device.state == Device::State::Reading ? books->findBookByPath(device.activeBookPath) : nullptr;
    if (book && book->totalPageCount > 0) {
        if (!book->matchesRenderSettings(book->getCurrentRenderSettings()) || book->chapterPageCounts.empty()) {
            notices->drawBookOpeningNotification(book->title);
            books->reindexBook(book);
        }
        if (reader->init(book, renderer)) {
            reader->openPage();
            notices->endIndexing();
            device.recentBookPath = book->path;
            menus->SetBookElementActive(book);
            return;
        }
    }
    device.state = Device::State::Menu;
    menus->drawMenu();
}

// One pass of the main loop's handling of presses, in its order: the next press latched and
// acted on; the action finished, and presses held back the 10 ms the loop then waits; what
// it owes drawn; the console's requests served (console.cpp), and "ready" said once all of
// it is done, as the device's main loop says it; and the book paginated while idle. The
// caller waits between passes. A pass that throws, for want of memory (--tlsf-strict), is
// abandoned as the device's is, and the device's recovery shows its notice.
static void passOnce();
static void pass()
{
    try {
        passOnce();
    } catch (const std::bad_alloc &) {
        Device::recoverFromShortage("out of memory");
    } catch (const std::exception &e) {
        Device::recoverFromShortage(e.what());
    }
}

static void passOnce()
{
    Device &device = Device::getInstance();
    // Every press latched is owed a "ready", as is the main loop's start.
    static bool readyOwed = true;
    static unsigned readiedPress = 0;
    static bool noticeShown = false;   // a notice drawn on request, which the clock leaves up
    if (device.renderer) device.renderer->fontHandler.betweenPasses();
    device.deferDraws = true;
    uint32_t taken = device.pressesTaken;
    device.latchQueued();
    device.deferDraws = false;
    bool latched = device.pressesTaken != taken;
    // As the device's loop: a press with the panels powered down starts them up at once.
    if (device.renderer && !device.renderer->epd.displaysPoweredOn &&
        (device.state == Device::State::Reading || device.state == Device::State::Menu)) {
        bool latched = false;
        for (int i = 0; i < NUM_BUTTONS; i++) latched |= device.buttonLatchedStates[button_pins[i]] != 0;
        if (latched) device.renderer->epd.powerUpAhead();
    }
    device.setLatchTimeOut(INT32_MAX);
    device.deferDraws = true;
    if (device.dispatchPresses()) last_interaction_time = esp_timer_get_time();
    device.deferDraws = false;
    readyOwed |= device.finishButtonActions();
    // As the X3's loop: a change between the menus and a book a press asked for.
    device.menuHandler->changeOwed();
    if (device.lastPress != readiedPress) {
        readyOwed = true;
        noticeShown = false;   // the press draws the screen
    }
    // As the X3's loop: presses made while a press's actions ran wait 10 ms more; a pass
    // that latched none lets the next take one at once.
    device.resetLatchTimeOut(latched ? 10000 : 0);
    device.clearButtonLatches();
    // As the device's main loop: what the presses owe is drawn once none waits and the
    // panels show the last update; then the refresh in flight is let finish, and the grays a
    // press skipped, or the drafts a second after the last, are finished.
    Epd &epd = device.renderer->epd;
    if (device.drawOwed && !device.pressWaiting() && epd.updating() && device.state == Device::State::Reading)
        device.reader->prepareOwed();
    if (device.drawOwed && !device.pressWaiting() && !epd.updating()) device.drawOwedNow();
    if (!device.drawOwed) device.bookHandler->saveOwed();
    device.consoleAsked = false;
    readyOwed |= Console::serve(noticeShown);
    device.menuHandler->changeOwed();
    if (!epd.updating() && !device.drawOwed && NoteEditor::instance().finishDue() == INT64_MAX) {
        epd.finishRefresh();
        if (epd.graysPending() && !device.pressWaiting()) epd.finishGrays();
        else if (device.state != Device::State::Notes && esp_timer_get_time() >= epd.draftsFinishDue() &&
                 !device.pressWaiting())
            epd.finishDrafts();
    }
    if (readyOwed && !device.inputPending() && !device.pressWaiting() && !device.drawOwed && !epd.updating() &&
        !epd.graysPending() && (device.state == Device::State::Notes || !epd.draftsPending())) {
        ESP_LOGI("EPD_MAIN", "ready %u", (unsigned)device.lastPress);
        Response::ready(device.lastPress);
        readiedPress = device.lastPress;
        readyOwed = false;
    }
    // The panels powered down once an update's hold has passed without another.
    if (esp_timer_get_time() - epd.DisplayPowerTimer > epd.holdUs() && epd.displaysPoweredOn && !epd.updating() &&
        !device.inputPending() && !device.pressWaiting()) {
        ESP_LOGI("EPD_MAIN", "Powering down still active displays...");
        epd.SleepBoth();
    }
    last_interaction_time = std::max(last_interaction_time, Console::lastLineAt());
    if (device.state == Device::State::Menu) {
        device.menuHandler->pollLibrarySearch();
        device.menuHandler->pollWifiScan();
        if (!noticeShown && device.menuHandler->tickClock()) device.menuHandler->drawMenu();
    }
    // As the X3's main loop does (x3Main.cpp): with a page shown and no menu over it, the
    // interface fonts' faces and the sizes nothing shown uses are closed until drawn with, and
    // the menus' items let go until a menu is next shown.
    if (!BOARD_PSRAM && device.state == Device::State::Reading && device.reader &&
        device.reader->state != Reader::State::BookMarkMenu && !device.drawOwed && !device.pressWaiting()) {
        device.renderer->fontHandler.releaseUiFonts();
        device.renderer->fontHandler.releaseUnusedSizes();
        device.menuHandler->release();
    }
    paginating = false;
    // Counting a book's pages in idle time is not yet on without PSRAM, as on the X3, whose
    // loop leaves it out (x3Main.cpp); a chapter is counted as it is opened.
    if (BOARD_PSRAM && device.state == Device::State::Reading && device.reader->book && !device.inputPending() &&
        !device.drawOwed)
        paginating = device.reader->paginateInBackground();
}

// With --model, the main loop's wait between passes, in the device's time: briefly (20 ms)
// while a press is being taken or the book is counted; else until the next thing due (an
// update's end, the drafts' finish, the panels' power down, a press scheduled), at most a
// second, and never past limit.
static void idleStep(int64_t limit)
{
    Device &device = Device::getInstance();
    Epd &epd = device.renderer->epd;
    int64_t now = esp_timer_get_time(), due = now + 1000000;
    auto dueBy = [&due](int64_t at) { if (at < due) due = at; };
    if (device.inputPending() || device.drawOwed || paginating) dueBy(now + 20000);
    if (epd.displaysPoweredOn) dueBy(epd.DisplayPowerTimer + epd.holdUs() + 100000);
    if (device.state != Device::State::Notes) dueBy(epd.draftsFinishDue());
    dueBy(limit);
    // As the device's loop waits: until then, or input first (a press the injector queues).
    Device::waitForInput(std::max<int64_t>(due - now, 1000));
    Response::idle(now);
}

// Passes until the presses queued are acted on and what they owe is drawn; with --model,
// until "ready" as the device says it: the panels done with every update, gray pass, and
// draft, and the presses scheduled all made.
static void settle()
{
    Device &device = Device::getInstance();
    if (Clock::modeled) {
        Epd &epd = device.renderer->epd;
        int64_t until = esp_timer_get_time() + 600000000LL;
        while (esp_timer_get_time() < until && !quitting) {
            pass();
            if (!pressesScheduled && !device.inputPending() && !device.pressWaiting() && !device.drawOwed &&
                !epd.updating() && !epd.graysPending() && (device.state == Device::State::Notes || !epd.draftsPending()))
                return;
            idleStep(until);
        }
        return;
    }
    for (int i = 0; i < 1000; i++) {
        usleep(11000);
        pass();
        if (!device.inputPending() && !device.pressWaiting() && !device.drawOwed) break;
    }
    // Shown whole, as the panels show it once the drafts and grays are finished, before a
    // picture is taken.
    Epd &epd = device.renderer->epd;
    epd.finishRefresh();
    if (epd.graysPending()) epd.finishGrays();
    if (epd.draftsPending()) epd.finishDrafts();
    epd.finishRefresh();
}

#ifdef HAVE_SDL3
int windowLoop(double scale);
#endif

#ifndef _WIN32
// "status", as the device answers it (main.cpp's printStatusBody), with the fields a host
// reads that the simulator has: the main loop always runs, the last start was asked for, and
// no boot followed a crash. Memory is the emulated heap's (--tlsf), standing for PSRAM;
// internal RAM, stacks, and startup's memory steps are the device's own, so none is given,
// but each line is, as a host waits for the last.
static void printStatus()
{
    static const char *const states[] = {"reading", "menu", "transfer", "manual", "notes"};
    Device &device = Device::getInstance();
    printf("status: phase=%s state=%s usb=none web=off calibre=off clock=%s reset=sw crashes=0 boot=0 startup=running:0 "
           "version=%s\n", Console::mainLoopRunning ? "running" : "starting", states[(int)device.state],
           time(nullptr) > 1700000000 ? "known" : "unknown", SIM_VERSION);
    size_t free = 0, largest = 0;
#ifdef HAVE_TLSF
    long failed;
    tlsfHeapInfo(free, largest, failed);
#endif
    printf("memory: internal 0 free, largest 0, DMA largest 0, lowest 0; PSRAM %zu free, largest %zu\n", free, largest);
    printf("stacks: least free\n");
    printf("startup memory:\n");
}

// The console (--console PATH): a pseudo-terminal whose other end is linked at PATH, opened by
// a host as it opens the device's port. Each line it sends is taken as the device's console
// takes it (Console::line, else the simulator's own few); what the firmware prints and logs
// goes back.
static int consoleFd = -1;
static bool openConsole(const std::string &path)
{
    int master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0) return false;
    const char *name = ptsname(master);
    // The far end held open here too, so the console outlives a host closing it and opening
    // it again; raw, as a serial port is, so lines pass as they are sent.
    int far = name ? open(name, O_RDWR | O_NOCTTY | O_CLOEXEC) : -1;
    if (far < 0) return false;
    struct termios raw;
    tcgetattr(far, &raw);
    cfmakeraw(&raw);
    tcsetattr(far, TCSANOW, &raw);
    unlink(path.c_str());
    if (symlink(name, path.c_str()) != 0) {
        fprintf(stderr, "could not link %s to %s: %s\n", path.c_str(), name, strerror(errno));
        return false;
    }
    fflush(stdout);
    dup2(master, STDOUT_FILENO);
    setvbuf(stdout, nullptr, _IOLBF, 0);
    consoleFd = master;
    return true;
}

// With --model, what the console asked the main loop to let pass: a "wait MS", and whether
// "presses" owes a "presses: done".
static std::atomic<int64_t> consoleWaitMs{0};
static std::atomic<bool> consolePressesOwed{false};

static void consoleLine(const char *line)
{
    if (Console::line(line)) return;
    if (Clock::modeled && strncmp(line, "presses ", 8) == 0) {
        // As the headless "presses", in the device's time; "presses: done" once settled.
        consolePressesOwed = true;
        simCommand(line);
        return;
    }
    if (Clock::modeled && strncmp(line, "wait ", 5) == 0) {
        consoleWaitMs = atoll(line + 5);
        return;
    }
    if (strncmp(line, "shot ", 5) == 0) {
        // The screens as shown, as the headless "shot" writes them ("shot PATH" once written),
        // in place of the device's screen dump, which a line coding change asks for and a
        // pseudo-terminal cannot carry: so a host's tours (ux-tour --simulator) capture here.
        simCommand(line);
        return;
    }
    if (strcmp(line, "status") == 0) printStatus();
    else if (strcmp(line, "heap map") == 0) {
        // The emulated heap's free space and largest block, as the device's map ends with
        // PSRAM's; its runs, the device's layout, are not given.
        size_t free = 0, largest = 0;
#ifdef HAVE_TLSF
        long failed;
        tlsfHeapInfo(free, largest, failed);
#endif
        printf("heap map: end, %zu free, largest %zu\n", free, largest);
    }
    // The device's own commands (its radios, card, panels, and heap) are not the simulator's,
    // and like any line it does not know, are taken in silence, as the device takes them.
}

static void readConsole()
{
    Sim::hostThread();
    std::string line;
    char data[256];
    while (!quitting) {
        ssize_t n = read(consoleFd, data, sizeof data);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            usleep(100000);   // no host has the port open
            continue;
        }
        for (ssize_t i = 0; i < n; i++) {
            if (data[i] != '\n' && data[i] != '\r') {
                if (line.size() < 288) line += data[i];
                continue;
            }
            consoleLine(line.c_str());
            line.clear();
        }
    }
}
#endif

#ifdef _WIN32
// A window program has no console. Started from a command prompt, it writes to the prompt's
// and reads commands from it (--headless); a stream already redirected, to a file or a pipe,
// stays as it is.
static void attachConsole()
{
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    auto unset = [](DWORD which) {
        HANDLE h = GetStdHandle(which);
        return h == nullptr || h == INVALID_HANDLE_VALUE || GetFileType(h) == FILE_TYPE_UNKNOWN;
    };
    if (unset(STD_OUTPUT_HANDLE)) freopen("CONOUT$", "w", stdout);
    if (unset(STD_ERROR_HANDLE)) freopen("CONOUT$", "w", stderr);
    if (unset(STD_INPUT_HANDLE)) freopen("CONIN$", "r", stdin);
}
#endif

int xmlCheck(int argc, char **argv, int first);   // host/xmlCheck.cpp

int main(int argc, char **argv)
{
#ifdef _WIN32
    attachConsole();
#endif
    Sim::arguments = argv;
    // --xml-check FILE...: the XML layer's visits of each document, and nothing else.
    if (argc > 1 && !strcmp(argv[1], "--xml-check")) return xmlCheck(argc, argv, 2);
    bool headless = false;
    std::string consolePath;
    bool systemFonts = true; // the computer's fonts too, as if on the card
    bool strictHeap = false; // --tlsf-strict: the emulated heap's refusals fail, as the device's
    double scale = 1.0;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--card" && i + 1 < argc) Paths::card = argv[++i];
        else if (a == "--state" && i + 1 < argc) Paths::state = argv[++i];
        else if (a == "--assets" && i + 1 < argc) Paths::assets = argv[++i];
        else if (a == "--scale" && i + 1 < argc) scale = atof(argv[++i]);
        else if (a == "--headless") headless = true;
#ifndef _WIN32
        else if (a == "--console" && i + 1 < argc) consolePath = argv[++i];
#endif
        else if (a == "--no-system-fonts") systemFonts = false;
#ifdef HAVE_TLSF
        else if (a == "--tlsf" && i + 1 < argc && strcmp(argv[i + 1], "x3") == 0) {
            // The X3's heap as app_main finds it (its census there, firmware of 2026-12-24):
            // what DRAM, the retention RAM, the ROM's startup stack, and RTC memory each have
            // free, tried in that order, as ESP-IDF's priorities for the C3 try them; and
            // strict, as the device's refusals are.
            // Less what the firmware has since set aside as memory of its own, which on the
            // device comes out of DRAM before the heap is made: the point store's points and
            // contours (25 bytes and 2) and the glyph ring with its places and the glyphs
            // given out (pointStore.cpp, glyphRing.cpp).
#if BOARD_PSRAM
            static const size_t FONT_MEMORY = 0;   // not the X3: it has none of these
#else
            // And FreeType's hint slot, 6 KB (its ttobjs.h, TT_HINT_SLOT_SIZE); and 120
            // bytes more, as the X3's firmware measures: its .data and .bss grew 21,992 bytes
            // from the branch point (375db32a) to these with two slots (5b83d42e), by the
            // linker's map.
            static const size_t FONT_MEMORY = BOARD_GLYPH_POINTS * 25 + BOARD_GLYPH_CONTOURS * 2 + 8 * 16 + BOARD_GLYPH_RING +
                                              256 * 2 + 4 * 40 + 1 * 6272 + 120;
#endif
            // And 2,896 bytes less in DRAM than that census had: the X3 itself, on 5b83d42e
            // (2026-12-29), had 14 pages and kept 54,684 bytes, where these figures gave it
            // 15 and 49,388.
            static const size_t X3_REGIONS[] = {163876 - 2896 - FONT_MEMORY, 115616, 10152, 6804};
            i++;
            if (!tlsfHeapStartRegions(X3_REGIONS, 4)) { fprintf(stderr, "no TLSF heap\n"); return 2; }
            strictHeap = true;
            Sim::deviceHeap = true;
        }
        else if (a == "--tlsf" && i + 1 < argc) {
            char *end = nullptr;
            double size = strtod(argv[++i], &end);
            if (end && (*end == 'M' || *end == 'm')) size *= 1024 * 1024;
            else if (end && (*end == 'K' || *end == 'k')) size *= 1024;
            if (!tlsfHeapStart((size_t)size)) { fprintf(stderr, "no TLSF heap\n"); return 2; }
        }
        else if (a == "--tlsf-strict") strictHeap = true;
        // --heap-peak-dump FILE: the emulated heap dumped at each new peak of use, so the file
        // left shows what was held at the highest.
        else if (a == "--heap-peak-dump" && i + 1 < argc) tlsfHeapPeakDump(argv[++i]);
#endif
        else if (a == "--model") Clock::modeled = true;
        else if (a == "--cpu-ratio" && i + 1 < argc) Clock::cpuRatio = atof(argv[++i]);
        else if (a == "--card-costs" && i + 1 < argc) CardModel::configure(argv[++i]);
        else if (a == "-v") Sim::verbose = true;
        else if (a == "--soft-keyboard") Sim::softKeyboard = true;
        else {
            fprintf(stderr, "usage: %s [--card DIR] [--state DIR] [--assets DIR] [--scale N] [--soft-keyboard] [--headless] [--console PATH] [--no-system-fonts] [--model [--cpu-ratio R]] [-v]\n", argv[0]);
            return 2;
        }
    }
#ifndef _WIN32
    // Opened first, so a host connecting at once sees startup, as on the device.
    if (!consolePath.empty()) {
        if (!openConsole(consolePath)) {
            fprintf(stderr, "no console at %s\n", consolePath.c_str());
            return 2;
        }
        Sim::console = true;
        std::thread(readConsole).detach();
    }
#endif
    Paths::useDefaults();
    if (systemFonts) SystemFonts::scan();
    if (Sim::verbose)
        fprintf(stderr, "card: %s\nsettings: %s\nassets: %s\ncollections: %s\n", Paths::card.c_str(), Paths::state.c_str(),
                Paths::assets.c_str(), Paths::collections.empty() ? "none" : Paths::collections.c_str());
#ifndef HAVE_SDL3
    headless = true;
#endif
#ifdef HAVE_TLSF
    // From the firmware's start on: what the host's libraries took setting up stays theirs.
    if (strictHeap) tlsfHeapStrict(true);
#endif
    start();
    Console::mainLoopRunning = true;
    if (Sim::console) {
        // Driven through the console alone: the main loop's passes, as the device's run. With
        // --model, the device's time passes while there is something to do (a press being
        // taken, an update, the drafts' finish, the book counted, a "wait"), and stands still
        // while the simulator only waits for the console's next line.
        while (!quitting) {
            // The simulator's own commands the console passed on ("presses").
            for (std::string command; takeCommand(command);) run(command);
            pass();
#ifndef _WIN32
            if (!Clock::modeled) {
                usleep(10000);
                continue;
            }
            Device &device = Device::getInstance();
            Epd &epd = device.renderer->epd;
            if (int64_t ms = consoleWaitMs.exchange(0)) {
                int64_t until = esp_timer_get_time() + ms * 1000;
                while (esp_timer_get_time() < until && !quitting) {
                    pass();
                    idleStep(until);
                }
                printf("wait: done\n");
                continue;
            }
            bool busy = pressesScheduled || device.inputPending() || device.pressWaiting() || device.drawOwed ||
                        epd.updating() || epd.graysPending() || paginating ||
                        (device.state != Device::State::Notes && epd.draftsPending());
            static bool rested = false;
            if (busy) {
                idleStep(esp_timer_get_time() + 1000000);
                rested = false;
                continue;
            }
            if (consolePressesOwed.exchange(false)) printf("presses: done\n");
            // Resting, as the device does between a hand's presses, past the 10 ms after a
            // pass that holds presses back (Device::resetLatchTimeOut).
            if (!rested) {
                Clock::idleUntil(esp_timer_get_time() + 11000);
                rested = true;
            }
            usleep(1000);
#else
            usleep(10000);
#endif
        }
        return 0;
    }
    if (headless) {
        headlessPresses = true;
        {
            // The command reader's thread, made outside the firmware's pools (its state
            // lasts as long as the simulator).
            Memory::OutsidePools outside;
            Sim::HostMemory host;
            std::thread([] {
                Sim::hostThread();
                std::string line;
                while (std::getline(std::cin, line)) simCommand(line);
                simCommand("quit");
            }).detach();
        }
        // A command at a time, each when the last one's work is done: a press is latched
        // and acted on, and what it drew is shown, before a picture is taken of it. With
        // --model, the device's time passes only as the commands make it pass (settle, wait).
        while (!quitting) {
            std::string command;
            if (takeCommand(command)) {
                run(command);
                settle();
            }
            if (Clock::modeled) {
                if (!takeCommand(command)) usleep(1000);
                else putBack(command);
                continue;
            }
            pass();
            usleep(10000);
        }
        return 0;
    }
#ifdef HAVE_SDL3
    return windowLoop(scale);
#endif
}

#ifdef HAVE_SDL3
// For the window (host/window.cpp): a pass of the loop, and its commands.
void simPass()
{
    std::string command;
    yielded = false;
    while (!yielded && takeCommand(command)) run(command);
    pass();
}
bool simQuitting() { return quitting; }
#endif
