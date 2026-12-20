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
#include "device.h"
#include "menuHandler.h"
#include "miniCSS.h"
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
#include "freertos/task.h"
#include "nvs_flash.h"
#include <dirent.h>
#include <string.h>

#include "imageHandler.h"

static const char *TAG = "x3";

static void memoryReport(const char *when)
{
    ESP_LOGI(TAG, "memory %s: %u free, largest %u, least ever %u", when, (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT), (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT));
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

// The console's lines, read from the USB-Serial/JTAG port as they come.
static void consoleTask(void *) noexcept
{
    char line[256];
    size_t length = 0;
    while (true) {
        uint8_t c;
        if (usb_serial_jtag_read_bytes(&c, 1, portMAX_DELAY) != 1) continue;
        if (c == '\r' || c == '\n') {
            line[length] = 0;
            if (length) {
                // The shown frame, as FBDUMP lines (debugDump.h), for a host to draw.
                if (strcmp(line, "fbdump") == 0) dumpDisplayedScreens();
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

static void openBook(const std::string &path)
{
    Device &device = Device::getInstance();
    if (path.empty()) return;
    // Its record, when it has one, as a start does on the Diptyx: indexing it afresh would
    // load it twice, the first load's leavings breaking up the heap the second needs.
    Book *book = device.bookHandler->openBeforeListing(path);
    if (book) device.bookHandler->openedEarly = book;
    else book = device.bookHandler->findBookByPath(path);
    ESP_LOGI(TAG, "record: %s", device.bookHandler->openedEarly ? "read" : "none");
    if (FILE *f = fopen(("/sdcard/book_data/" + path.substr(path.find_last_of('/') + 1) + ".json").c_str(), "r")) {
        char head[400] = {};
        fread(head, 1, sizeof head - 1, f);
        fclose(f);
        printf("record head: %s\n", head);
    }
    if (!book) {
        device.bookHandler->addBook(path);
        book = device.bookHandler->findBookByPath(path);
    }
    if (!book) {
        ESP_LOGE(TAG, "no book at %s", path.c_str());
        return;
    }
    memoryReport("before opening");
    heapCensus("before opening");
    device.menuHandler->openBook(book);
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
    device.notificationHandler->drawNotification(_("Off; the power button starts it"));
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
    device.latchQueued();
    device.deferDraws = false;
    device.setLatchTimeOut(INT32_MAX);
    device.deferDraws = true;
    device.dispatchPresses();
    device.deferDraws = false;
    readyOwed |= device.finishButtonActions();
    if (device.lastPress != readiedPress) {
        readyOwed = true;
        noticeShown = false;
    }
    device.resetLatchTimeOut(10000);
    device.clearButtonLatches();
    Epd &epd = device.renderer->epd;
    if (device.drawOwed && !device.pressWaiting()) device.drawOwedNow();
    if (!device.drawOwed) device.bookHandler->saveOwed();
    device.consoleAsked = false;
    readyOwed |= Console::serve(noticeShown);
    if (!device.drawOwed && esp_timer_get_time() >= epd.draftsFinishDue() && !device.pressWaiting()) epd.finishDrafts();
    if (readyOwed && !device.inputPending() && !device.pressWaiting() && !device.drawOwed && !epd.draftsPending()) {
        ESP_LOGI("EPD_MAIN", "ready %u", (unsigned)device.lastPress);
        readiedPress = device.lastPress;
        readyOwed = false;
    }
    if (esp_timer_get_time() - epd.DisplayPowerTimer > epd.holdUs() && epd.displaysPoweredOn && !device.inputPending() &&
        !device.pressWaiting())
        epd.SleepBoth();
    // Not yet: counting a book's pages in idle time took the memory its pages are drawn with,
    // so its pages keep their estimated numbers for now (to try again: it was last tried as
    // the device's card was lost to a reset, 2026-12-20).
    // if (device.state == Device::State::Reading && device.reader->book && !device.inputPending() && !device.drawOwed)
    //     device.reader->paginateInBackground();
}

static void mainTask(void *) noexcept
{
    Memory::guarded("main", [] {
        Memory::setMainTask();
        Memory::setWaker(Device::wake);
        static cJSON_Hooks hooks = {memoryAllocate, free};
        cJSON_InitHooks(&hooks);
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
            Device::shutdown();
        }
        memoryReport("card");
        Translation::scan();
        Translation::use(Device::savedLanguage());
        memoryReport("translations");
        StyleSheet::prepareDefaults();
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
            if (taken++ >= 12) return;
            printf("census: an allocation of %u bytes failed (caps 0x%x, %s)\n", (unsigned)size, (unsigned)caps,
                   function ? function : "?");
            heapCensus("at the failure");
        });
        std::string path = device.state == Device::State::Reading && !device.activeBookPath.empty() ? device.activeBookPath : firstBook();
        ESP_LOGI(TAG, "opening %s", path.c_str());
        openBook(path);
        Console::mainLoopRunning = true;
        while (true) {
            pass();
            device.waitForInput(device.inputPending() || device.drawOwed ? 0 : 1000000);
        }
    });
    vTaskDelete(nullptr);
}

extern "C" void app_main()
{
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
    xTaskCreate(consoleTask, "console", 4096, nullptr, 5, nullptr);
    // Layout recurses with the book's elements: the Diptyx's main task has 54 KB; here, as
    // much as the C3 can spare, its use logged as the book opens (24 KB overflowed laying out
    // a page of text).
    xTaskCreate(mainTask, "main", 30 * 1024, nullptr, 5, nullptr);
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
