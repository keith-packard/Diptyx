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
// Usage: diptyx-simulator [--card DIR] [--state DIR] [--assets DIR] [--scale N]
//                         [--soft-keyboard] [--headless] [-v]
//   --card    the folder standing in for the card (default: ~/.local/share/diptyx on Linux,
//             %LOCALAPPDATA%\Diptyx on Windows; Paths::useDefaults)
//   --state   where settings and /littlefs are kept (default: ~/.config/diptyx on Linux,
//             %APPDATA%\Diptyx on Windows)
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
//              with the firmware's log, so diptyx.harness and the device tests drive the
//              simulator as they drive the device (pytest --simulator); not on Windows
#include "paths.h"
#include "allocation.h"
#include "console.h"
#ifdef HAVE_TLSF
#include "tlsfHeap.h"
#endif
#include "systemFonts.h"
#include "sim.h"

#include "bluetooth.h"
#include "bookFontCache.h"
#include "bookHandler.h"
#include "device.h"
#include "frame.h"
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

namespace Sim {
bool verbose = false;
bool console = false;
bool softKeyboard = false;
static char **arguments;
static std::vector<uint8_t> pages[2] = {std::vector<uint8_t>(480 * 648, 255), std::vector<uint8_t>(480 * 648, 255)};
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

// A page's frame as the screen dump reads it (host/diptyx/console.py): x from the right of
// the panel's byte rows, y down them, a bit in each plane: low and high, four grays. Drawn
// into the page kept, as a copy made for each update came from the emulated heap (--tlsf),
// which the device's panels take nothing from.
void showPage(bool left, const unsigned char *frame)
{
    static const uint8_t GRAYS[2][2] = {{255, 170}, {85, 0}};
    std::lock_guard<std::mutex> guard(pagesLock);
    std::vector<uint8_t> &page = pages[left];
    for (int y = 0; y < 648; y++)
        for (int x = 0; x < 480; x++) {
            int at = y / 8 + (479 - x) * (648 / 8), bit = 1 << (7 - y % 8);
            page[y * 480 + x] = GRAYS[(frame[at] & bit) != 0][(frame[at + PLANE_BYTES] & bit) != 0];
        }
    shownUpdates++;
}

const std::vector<uint8_t> &page(bool left) { return pages[left]; }
uint32_t updates() { return shownUpdates; }

bool savePng(const std::string &path)
{
    // Both pages, a gutter of 24 pixels between them, on gray, as diptyx capture draws them.
    const int border = 24, width = 2 * 480 + 3 * border, height = 648 + 2 * border;
    std::vector<uint8_t> image(width * height, 160);
    {
        std::lock_guard<std::mutex> guard(pagesLock);
        for (int side = 0; side < 2; side++)
            for (int y = 0; y < 648; y++)
                memcpy(&image[(border + y) * width + border + side * (480 + border)], &pages[side == 0][y * 480], 480);
    }
    size_t length = 0;
    void *png = tdefl_write_image_to_png_file_in_memory_ex(image.data(), width, height, 1, &length, 6, false);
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

// Commands from standard input (headless) or the window, taken by the main loop.
static std::mutex commandsLock;
static std::deque<std::string> commands;
static std::atomic<bool> quitting{false};
static bool headlessPresses = false; // scripted presses are spaced as a hand's

void simCommand(const std::string &command)
{
    std::lock_guard<std::mutex> guard(commandsLock);
    commands.push_back(command);
}

static bool takeCommand(std::string &command)
{
    std::lock_guard<std::mutex> guard(commandsLock);
    if (commands.empty()) return false;
    command = commands.front();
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
static bool yielded = false;
static void putBack(const std::string &command)
{
    std::lock_guard<std::mutex> guard(commandsLock);
    commands.push_front(command);
    yielded = true;
}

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
        if (headlessPresses && wait > 0) usleep(wait);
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
        fflush(stdout);
    } else if (command.rfind("heap dump ", 0) == 0) {
        tlsfHeapDump(command.c_str() + 10);
        printf("heap dumped %s\n", command.c_str() + 10);
        fflush(stdout);
#endif
    } else if (command.rfind("shot ", 0) == 0) {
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
    } else if (command.rfind("sleep ", 0) == 0) {
        // The main loop waits too, so the book's pages are not counted meanwhile.
        usleep(atoi(command.c_str() + 6) * 1000);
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
    // fails, as main_task makes it on the device; until it is named, none ever did.
    Memory::setMainTask();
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
    Translation::scan();
    Translation::use(Device::savedLanguage());
    StyleSheet::prepareDefaults();  // as app_main makes them, before the fonts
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
    // Down jump as a double press does (run, "jump").
    device.deviceSettings.doubleTapMs = 0;
    device.deviceSettings.doubleTapJoystickMs = 0;
    device.loadFont();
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
// caller waits between passes.
static void pass()
{
    Device &device = Device::getInstance();
    // Every press latched is owed a "ready", as is the main loop's start.
    static bool readyOwed = true;
    static unsigned readiedPress = 0;
    static bool noticeShown = false;   // a notice drawn on request, which the clock leaves up
    if (device.renderer) device.renderer->fontHandler.betweenPasses();
    device.deferDraws = true;
    device.latchQueued();
    device.deferDraws = false;
    device.setLatchTimeOut(INT32_MAX);
    device.deferDraws = true;
    if (device.dispatchPresses()) last_interaction_time = esp_timer_get_time();
    device.deferDraws = false;
    readyOwed |= device.finishButtonActions();
    if (device.lastPress != readiedPress) {
        readyOwed = true;
        noticeShown = false;   // the press draws the screen
    }
    device.resetLatchTimeOut(10000);
    device.clearButtonLatches();
    if (device.drawOwed && !device.pressWaiting()) device.drawOwedNow();
    device.consoleAsked = false;
    readyOwed |= Console::serve(noticeShown);
    if (readyOwed && !device.inputPending() && !device.pressWaiting() && !device.drawOwed) {
        ESP_LOGI("EPD_MAIN", "ready %u", (unsigned)device.lastPress);
        readiedPress = device.lastPress;
        readyOwed = false;
    }
    last_interaction_time = std::max(last_interaction_time, Console::lastLineAt());
    if (device.state == Device::State::Menu) {
        device.menuHandler->pollLibrarySearch();
        device.menuHandler->pollWifiScan();
        if (!noticeShown && device.menuHandler->tickClock()) device.menuHandler->drawMenu();
    }
    if (device.state == Device::State::Reading && device.reader->book && !device.inputPending() && !device.drawOwed)
        device.reader->paginateInBackground();
}

// Passes until the presses queued are acted on and what they owe is drawn.
static void settle()
{
    Device &device = Device::getInstance();
    for (int i = 0; i < 1000; i++) {
        usleep(11000);
        pass();
        if (!device.inputPending() && !device.pressWaiting() && !device.drawOwed) return;
    }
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

static void consoleLine(const char *line)
{
    if (Console::line(line)) return;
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

int main(int argc, char **argv)
{
#ifdef _WIN32
    attachConsole();
#endif
    Sim::arguments = argv;
    bool headless = false;
    std::string consolePath;
    bool systemFonts = true; // the computer's fonts too, as if on the card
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
        else if (a == "--tlsf" && i + 1 < argc) {
            char *end = nullptr;
            double size = strtod(argv[++i], &end);
            if (end && (*end == 'M' || *end == 'm')) size *= 1024 * 1024;
            else if (end && (*end == 'K' || *end == 'k')) size *= 1024;
            if (!tlsfHeapStart((size_t)size)) { fprintf(stderr, "no TLSF heap\n"); return 2; }
        }
#endif
        else if (a == "-v") Sim::verbose = true;
        else if (a == "--soft-keyboard") Sim::softKeyboard = true;
        else {
            fprintf(stderr, "usage: %s [--card DIR] [--state DIR] [--assets DIR] [--scale N] [--soft-keyboard] [--headless] [--console PATH] [--no-system-fonts] [-v]\n", argv[0]);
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
    start();
    Console::mainLoopRunning = true;
    if (Sim::console) {
        // Driven through the console alone: the main loop's passes, as the device's run.
        while (!quitting) {
            pass();
            usleep(10000);
        }
        return 0;
    }
    if (headless) {
        headlessPresses = true;
        std::thread([] {
            std::string line;
            while (std::getline(std::cin, line)) simCommand(line);
            simCommand("quit");
        }).detach();
        // A command at a time, each when the last one's work is done: a press is latched
        // and acted on, and what it drew is shown, before a picture is taken of it.
        while (!quitting) {
            std::string command;
            if (takeCommand(command)) {
                run(command);
                settle();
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
