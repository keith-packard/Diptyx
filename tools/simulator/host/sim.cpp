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
// Usage: diptyx-simulator [--card DIR] [--state DIR] [--assets DIR] [--headless] [-v]
//   --card    the folder standing in for the card (default ./card)
//   --state   where settings and /littlefs are kept (default ./state)
//   --assets  the firmware's data/ folder, with the manual
//   --headless no window: commands on standard input, one a line: press NAME (pageleft,
//              pageright, up, down, left, right, middle), shot FILE.png, quit
#include "paths.h"
#include "sim.h"

#include "bookFontCache.h"
#include "bookHandler.h"
#include "device.h"
#include "frame.h"
#include "menuHandler.h"
#include "miniz_custom.h"
#include "notificationHandler.h"
#include "reader.h"
#include "renderer.h"
#include "translation.h"

#include <atomic>
#include <climits>
#include <cstring>
#include <deque>
#include <iostream>
#include <mutex>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

int64_t last_interaction_time = 0;

namespace Sim {
bool verbose = false;
static char **arguments;
static std::vector<uint8_t> pages[2] = {std::vector<uint8_t>(480 * 648, 255), std::vector<uint8_t>(480 * 648, 255)};
static std::atomic<uint32_t> shownUpdates{0};
static std::mutex pagesLock;

void restart()
{
    fflush(nullptr);
    execv("/proc/self/exe", arguments);
    _exit(1);
}

// A page's frame as the screen dump reads it (host/diptyx/console.py): x from the right of
// the panel's byte rows, y down them, a bit in each plane: low and high, four grays.
void showPage(bool left, const unsigned char *frame)
{
    static const uint8_t GRAYS[2][2] = {{255, 170}, {85, 0}};
    std::vector<uint8_t> page(480 * 648);
    for (int y = 0; y < 648; y++)
        for (int x = 0; x < 480; x++) {
            int at = y / 8 + (479 - x) * (648 / 8), bit = 1 << (7 - y % 8);
            page[y * 480 + x] = GRAYS[(frame[at] & bit) != 0][(frame[at + PLANE_BYTES] & bit) != 0];
        }
    std::lock_guard<std::mutex> guard(pagesLock);
    pages[left] = std::move(page);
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

static void run(const std::string &command)
{
    Device &device = Device::getInstance();
    if (command.rfind("press ", 0) == 0) {
        for (const auto &button : BUTTONS)
            if (command.substr(6) == button.name) {
                device.queueButton(button.pin, true);
                return;
            }
        fprintf(stderr, "no such button: %s\n", command.c_str() + 6);
    } else if (command.rfind("shot ", 0) == 0) {
        if (!Sim::savePng(command.substr(5))) fprintf(stderr, "could not write %s\n", command.c_str() + 5);
        else printf("shot %s\n", command.c_str() + 5);
        fflush(stdout);
    } else if (command == "quit") {
        quitting = true;
    } else if (!command.empty()) {
        fprintf(stderr, "unknown command: %s\n", command.c_str());
    }
}

// The firmware's startup, from app_main, as far as the host has it.
static void start()
{
    Device &device = Device::getInstance();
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
// it owes drawn; and the book paginated while idle. The caller waits between passes.
static void pass()
{
    Device &device = Device::getInstance();
    device.deferDraws = true;
    device.latchQueued();
    device.deferDraws = false;
    device.setLatchTimeOut(INT32_MAX);
    device.deferDraws = true;
    if (device.dispatchPresses()) last_interaction_time = esp_timer_get_time();
    device.deferDraws = false;
    device.finishButtonActions();
    device.resetLatchTimeOut(10000);
    device.clearButtonLatches();
    if (device.drawOwed && !device.pressWaiting()) device.drawOwedNow();
    if (device.state == Device::State::Menu) {
        device.menuHandler->pollLibrarySearch();
        device.menuHandler->pollWifiScan();
        if (device.menuHandler->tickClock()) device.menuHandler->drawMenu();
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

int main(int argc, char **argv)
{
    Sim::arguments = argv;
    bool headless = false;
    double scale = 1.0;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--card" && i + 1 < argc) Paths::card = argv[++i];
        else if (a == "--state" && i + 1 < argc) Paths::state = argv[++i];
        else if (a == "--assets" && i + 1 < argc) Paths::assets = argv[++i];
        else if (a == "--scale" && i + 1 < argc) scale = atof(argv[++i]);
        else if (a == "--headless") headless = true;
        else if (a == "-v") Sim::verbose = true;
        else {
            fprintf(stderr, "usage: %s [--card DIR] [--state DIR] [--assets DIR] [--scale N] [--headless] [-v]\n", argv[0]);
            return 2;
        }
    }
    mkdir(Paths::state.c_str(), 0775);
    mkdir((Paths::state + "/books").c_str(), 0775);
#ifndef HAVE_SDL3
    headless = true;
#endif
    start();
    if (headless) {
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
    while (takeCommand(command)) run(command);
    pass();
}
bool simQuitting() { return quitting; }
#endif
