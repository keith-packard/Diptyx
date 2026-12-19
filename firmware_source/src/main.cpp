#include "cacheStats.h"
#include "stdioFix.h"
#include "profile.h"
#include "allocation.h"
#include <map>
#include <sys/stat.h>
#include <stdio.h>
#include <string.h>
#include "frame.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_system.h"
#include "epd5in83b_V2.h"
#include "contentParser.h"
#include "SDCard.h"
#include <dirent.h>
#include "esp_task_wdt.h"
#include "reader.h"
#include "renderer.h"
#include "esp_sleep.h"
#include "soc/rtc.h"
#include "esp_private/esp_clk.h"
#include "driver/gpio.h"
#include "nvs_flash.h"
#include "esp_timer.h"
#include "usbMassStorage.h"
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"
#include "tinyusb_console.h"
#include "tinyusb_default_config.h"
#include "driver/rtc_io.h"
#include "menuHandler.h"
#include "device.h"
#include "translation.h"
#include "soc/rtc_cntl_reg.h"
#include "esp_rom_sys.h"
#include "esp_private/periph_ctrl.h"
#include "hal/usb_serial_jtag_ll.h"
#include "sdDiagnostics.h"
#include "debugDump.h"
#include "bookFontCache.h"
#include "wifi.h"
#include "http.h"
#include "webServer.h"
#include "ninep.h"
#include "mtp.h"
#include "cardFs.h"
#include "cardDisk.h"
#include "ff.h"

// USB power is charging, and the device goes on as it was: a computer uses the card while it
// runs, over MTP or 9P (the device asked, before those, whether to charge or to give the card
// to the computer as a drive; drive mode is the menu's "Transfer files" now).
static bool usbMarkChanged = false;   // USB power came: the status line's plug is to be drawn
// Whether the console's "show" drew a notice over the screen, which the status line's
// redraws must leave alone until the screen is drawn again.
static bool noticeShown = false;
// Whether the main loop's last pass took its latched presses: a pass that ended before acting
// on them leaves them to the next.
static bool latchesTaken = true;
// After a crash, the only thing that interrupts a write on a sealed device, the card is
// checked (cardCheck.h) once the device has been left alone for CARD_CHECK_IDLE_US.
static bool cardCheckOwed = false;
static const int64_t CARD_CHECK_IDLE_US = 10000000;
#include "tusb.h"
#include "calibre.h"
#include "bluetooth.h"
#include "noteEditor.h"
#include "esp_app_desc.h"
#include "cJSON.h"
#include "esp_heap_trace.h"
#include "esp_heap_caps.h"
#include "esp_pm.h"
#include "soc/gpio_reg.h"
#ifdef CONFIG_HEAP_TASK_TRACKING
#include "esp_heap_task_info.h"
#endif
#include "esp_memory_utils.h"

static const int64_t WEB_IDLE_US = 15 * 60 * 1000000LL; // the web server stops after this long without a request
static const int64_t FONT_QUIET_US = 3 * 1000000LL; // fonts sent over Wi-Fi are indexed after this long without a request
int64_t last_interaction_time = 0;
// When the console last received a line: a computer driving the device keeps it from standby,
// as a press does.
static volatile int64_t consoleLineAt = 0;
#define POSITION_IDLE_US 3000000 // the reading position is saved after this long without a page turn

// A 4800 bps line coding change enters file transfer mode, which ends when the host ejects
// the card. A 600 bps line coding change enters standby with a timer wakeup, to exercise the
// wake path over USB. The magic value tells the next boot that the timer wakeup is not the
// standby shutdown timer.
#define DEBUG_STANDBY_MAGIC 0x5d5eb007
static RTC_NOINIT_ATTR uint32_t debugStandbyMagic;
static volatile bool debugStandbyRequested = false;
// "standby": standby as the idle timeout enters it, light first, for tests
static volatile bool consoleStandbyRequested = false;
// "gray redraw": the main loop redraws what the panels show with a full gray update.
static volatile bool grayRedrawRequested = false;
// "graytest": the main loop draws the gray calibration page, with a full update or, with
// "graytest turn", as a turn from white. "reopen": it draws the book's spread, the menu, or the
// note again, as after a setting changes or to put a test page away.
static volatile bool grayTestRequested = false, grayTestTurn = false, reopenRequested = false;
// The test cells' percentages of white, light gray's ten then dark gray's ("graytest P...").
static int grayTestPercents[20] = {20, 25, 30, 35, 40, 45, 50, 55, 60, 65, 2, 4, 6, 8, 10, 12, 15, 18, 22, 26};
extern int grayReflectance[2];

// A calibration page for each gray: a patch of it, and cells of black-and-white dither at
// known fractions of white beside it, each half dither and half the gray, labeled with
// the fraction. The fraction of the cell that matches is the gray's reflectance as fine
// dither shows it, which is what pictures are dithered with.
static void drawGrayTest(Renderer *renderer, unsigned char *page, int level, const char *name, const int *percents)
{
    static const uint8_t BAYER[8][8] = {
        {0, 32, 8, 40, 2, 34, 10, 42}, {48, 16, 56, 24, 50, 18, 58, 26},
        {12, 44, 4, 36, 14, 46, 6, 38}, {60, 28, 52, 20, 62, 30, 54, 22},
        {3, 35, 11, 43, 1, 33, 9, 41}, {51, 19, 59, 27, 49, 17, 57, 25},
        {15, 47, 7, 39, 13, 45, 5, 37}, {63, 31, 55, 23, 61, 29, 53, 21}};
    renderer->framebuffer = page;
    renderer->clearScreenBuffer();
    int pixels = renderer->uiPixels();
    std::string title = std::string(name) + ": which cell's halves match?";
    renderer->drawUiText((EPD_HEIGHT - renderer->uiTextWidth(title, true, pixels)) / 2, EPD_WIDTH - 40, title, pixels, true);
    // The gray alone (y runs up from the page's foot).
    for (int y = EPD_WIDTH - 220; y < EPD_WIDTH - 60; y++)
        for (int x = 160; x < 320; x++) renderer->drawLevel(x, y, level);
    const int CELL = 80, GAP = 12, LEFT = (EPD_HEIGHT - (5 * CELL + 4 * GAP)) / 2;
    for (int i = 0; i < 10; i++) {
        int x0 = LEFT + (i % 5) * (CELL + GAP);
        int top = (i < 5 ? 400 : 250);
        int threshold = (percents[i] * 64 + 50) / 100;
        for (int y = top - CELL; y < top; y++)
            for (int x = x0; x < x0 + CELL; x++) {
                if (x < x0 + CELL / 2) renderer->drawLevel(x, y, BAYER[y % 8][x % 8] < threshold ? 0 : 3);
                else renderer->drawLevel(x, y, level);
            }
        std::string label = std::to_string(percents[i]) + "%";
        renderer->drawUiText(x0 + (CELL - renderer->uiTextWidth(label, false, pixels)) / 2, top - CELL - 24, label, pixels, false);
    }
}
// A page of stripes and checks for the panels' drive: one-pixel stripes running down the page
// and across it, and a checkerboard, each between two levels, a and b, in six bands of the
// page, with a solid band of each level between them for reference.
static void drawStripeTest(Renderer *renderer, unsigned char *page, int a, int b)
{
    renderer->framebuffer = page;
    renderer->clearScreenBuffer();
    const int BAND = EPD_WIDTH / 6;
    for (int y = 0; y < EPD_WIDTH; y++)
        for (int x = 0; x < EPD_HEIGHT; x++) {
            int band = y / BAND;   // from the page's foot
            bool first;
            switch (band) {
            case 0: first = x & 1; break;              // stripes running up the page
            case 1: first = true; break;               // solid a
            case 2: first = y & 1; break;              // stripes across the page
            case 3: first = false; break;              // solid b
            case 4: first = (x ^ y) & 1; break;        // checkerboard
            default: first = (x / 2 ^ y / 2) & 1; break; // checkerboard of 2-pixel squares
            }
            renderer->drawLevel(x, y, first ? a : b);
        }
}
static volatile bool stripeTestRequested = false;
// The console changed the panel tuning, for the main loop to save.
static volatile bool panelSaveRequested = false;

// "refresh library": as Device settings' "Check card and library" without the check, a restart that reads every book again
static volatile bool consoleRefreshRequested = false;
// A 38400 bps line coding change dumps the displayed screens from the main loop.
static volatile bool debugDumpRequested = false;
// A notice the host asked to see ("show NAME"), which the main loop draws.
static char showRequest[24];
// The console's "set NAME=VALUE", for the main loop
static char setRequest[96];
static volatile bool setRequested = false;
// "select NAME": the shown menu's selection moved to the item of that name, which may be a
// long title in a script of three bytes a letter (164 bytes for a Kannada encyclopedia's,
// which 96 cut short mid-letter, so it was not found)
static char selectRequest[256];
static volatile bool selectRequested = false;
static volatile bool showRequested = false;
// A chapter the host asked to open in the book being read ("chapter N", by its place in
// the book's spine), or -1.
static volatile int chapterRequested = -1;
// A book the host asked to open by its path ("open PATH"), and a listing of the library's
// books it asked for ("library"); the main loop serves both, as it owns the books.
static char openRequest[256];
static volatile bool openRequested = false;
static volatile bool libraryRequested = false;
// A book whose pages, position, and saved fonts the host asked to forget ("cache forget
// PATH"), so its next opening is its first.
static char forgetRequest[256];
static volatile bool forgetRequested = false;
// A Wi-Fi scan the host asked for ("wifi scan"), which the main loop runs and logs.
static volatile bool wifiScanRequested = false;
// Example networks in the menus ("wifi examples on" or "off"), or -1.
static volatile int exampleNetworksRequested = -1;
static char fetchRequest[256]; // "fetch URL" on the console: get it over Wi-Fi and log how it went
// Whether the main loop has started, for "status": before it, the device is starting up, or
// asking at boot whether to charge or connect.
static volatile bool mainLoopRunning = false;
// What a host about to rewrite or read the flash is doing ("notice install", "backup", or
// "restore"), drawn before the 1200 bps touch reboots into the ROM bootloader. E-paper keeps
// it on the screen while the flash is worked on, until the firmware starts again.
static const struct { const char *name; const char *text; } rebootNotices[] = {
    {"install", N_("Installing firmware from a computer. Keep the Diptyx connected; it restarts when done.")},
    {"backup", N_("Saving the settings to a computer. The Diptyx restarts when done.")},
    {"restore", N_("Restoring settings from a computer. The Diptyx restarts when done.")},
};
static volatile int rebootNotice = -1;            // the notice asked for, or -1
static volatile bool rebootNoticeRequested = false; // the reboot task waits for it to be drawn
static volatile bool rebootNoticeShown = false;
static void serveRebootNotice();
// What is on the screen, asked for with "screen": the main loop prints it, as it owns the
// menus; before the main loop runs, the console task answers itself.
static volatile bool screenRequested = false;
static void printScreen();
// A startup that hangs without a panic would hold the latch for good, as the task watchdog
// only warns: if startup goes this long without progress (a step done, or a progress bar
// moved), it aborts, for a core dump and a reset the count above takes. Waiting on the
// reader (storage access) does not count.
#define STARTUP_STALL_US 120000000
static esp_timer_handle_t startupDeadline;
static const char *startupStep = "app_main";
static volatile uint32_t startupCount;   // progress made, for "status", so a host can tell slow from stuck
static void startupStuckBody(void * a0);
// Called from C, so nothing may be thrown back into it.
static void startupStuck(void * a0) noexcept
{
    Memory::guarded("startupStuck", [&] { startupStuckBody(a0); });
}

static void startupStuckBody(void * a0)
{
    ESP_LOGE("EPD_MAIN", "Startup made no progress for %d s after %s", STARTUP_STALL_US / 1000000, startupStep);
    abort();
}
void Device::startupProgress(const char *step)
{
    if (mainLoopRunning) return;
    if (step) startupStep = step;
    startupCount = startupCount + 1;
    if (startupDeadline) esp_timer_restart(startupDeadline, STARTUP_STALL_US);
}
static void pauseStartupDeadline()
{
    if (startupDeadline) esp_timer_stop(startupDeadline);
}
// The power button's hold, shown on the blue LED beside it: the LED flashes twice a second
// until the hold reaches 3 s, then goes dark (with a double buzz, if the buzzer is on), so
// the reader lets go knowing what will happen: before, standby (or, at boot, starting on);
// after, power off. A timer drives the LED, so it keeps time while the screen is drawn.
static const int64_t POWER_OFF_HOLD_US = 3000000;
static int64_t holdPressedAt;
static esp_timer_handle_t holdTimer;
static void holdTickBody(void * a0);
// Called from C, so nothing may be thrown back into it.
static void holdTick(void * a0) noexcept
{
    Memory::guarded("holdTick", [&] { holdTickBody(a0); });
}

static void holdTickBody(void * a0)
{
    if (!gpio_get_level(GPIO_NUM_42)) return;   // let go: the LED stays as it was
    int64_t held = esp_timer_get_time() - holdPressedAt;
    gpio_set_level(GPIO_NUM_48, held >= POWER_OFF_HOLD_US ? 0 : (held / 250000) % 2);   // dark first, then lit
}
static void startHold(int64_t pressedAt)
{
    holdPressedAt = pressedAt;
    if (!holdTimer) {
        esp_timer_create_args_t args = {};
        args.callback = holdTick;
        args.name = "powerHold";
        esp_timer_create(&args, &holdTimer);
    }
    holdTick(nullptr);
    if (holdTimer) esp_timer_start_periodic(holdTimer, 50000);
}
// Wait for the button to be let go: whether it was held long enough to power off. The
// power-off screen is drawn as the hold reaches that, before the button is let go, as the
// standby screen is drawn as it goes down. The LED is lit again for anything else.
static bool finishHold()
{
    bool reached = false;
    while (gpio_get_level(GPIO_NUM_42)) {
        if (!reached && esp_timer_get_time() - holdPressedAt >= POWER_OFF_HOLD_US) {
            reached = true;
            Device::dubbleBuzz();
            Device::getInstance().notificationHandler->drawPowerOffNotification();
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (holdTimer) esp_timer_stop(holdTimer);
    bool off = esp_timer_get_time() - holdPressedAt >= POWER_OFF_HOLD_US;
    gpio_set_level(GPIO_NUM_48, off ? 0 : 1);
    return off;
}
static bool heldForPowerOff()
{
    startHold(esp_timer_get_time());
    return finishHold();
}
// Internal RAM at each step of startup, which Wi-Fi needs about 50 KB of: the census of where it goes,
// and the milliseconds since boot each step was reached, for where startup's time goes.
// Each is kept too, as the first come before a host can read the console; "status" lists them.
static struct { const char *where; unsigned free, largest, ms; } memorySteps[16];
static int memoryStepCount;
static void memoryCheckpoint(const char *where)
{
    unsigned free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL), largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    if (memoryStepCount < (int)(sizeof memorySteps / sizeof memorySteps[0])) memorySteps[memoryStepCount++] = {where, free, largest, (unsigned)(esp_timer_get_time() / 1000)};
    startupStep = where;
    Device::startupProgress();
    if (Device::getInstance().notificationHandler) Device::getInstance().notificationHandler->splashWhenSlow();
    ESP_LOGI("memory", "%s: internal %u free, largest %u", where, free, largest);
}
// How the chip has slept since the main loop began, which the console's "status" reports:
// the light sleeps ESP-IDF's power management took and the time asleep (counted as each
// ends), and the main loop's passes that kept it awake because of USB, a key repeat, Wi-Fi,
// or work in the background.
static struct {
    volatile uint32_t taken, byTimer, byGpio, byOther, rejected;
    volatile int64_t asleepUs;
    volatile uint32_t gpioIn, gpioIn1;   // the pins' levels at the last wake by a pin
    volatile uint32_t gpioStatus, gpioStatus1; // and their interrupt status then
    volatile uint32_t otherCauses;              // the causes of the other wakes
    uint32_t keptByUsb, keptByRepeat, keptByWifi, keptByPaginating, keptByInput;
} sleepRecord;
// The chip light-sleeps by itself (ESP-IDF's power management, with FreeRTOS's tickless idle)
// whenever every task waits and no lock forbids it: the main loop holds this one except while
// it waits for input with nothing keeping it awake. The display task and the input task hold
// their own while they work. A Bluetooth connection keeps through light sleep (its controller
// in modem sleep on the main crystal), so a keyboard can stay connected on battery.
static esp_pm_lock_handle_t loopAwake;

static IRAM_ATTR esp_err_t countLightSleep(int64_t sleptUs, void *)
{
    // Called after every try, including those that never slept (a wake source already
    // pending, or the Bluetooth controller refusing): only a sleep that lasted counts.
    if (sleptUs <= 0) { sleepRecord.rejected = sleepRecord.rejected + 1; return ESP_OK; }
    sleepRecord.taken = sleepRecord.taken + 1;
    sleepRecord.asleepUs = sleepRecord.asleepUs + sleptUs;
    esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
    if (cause == ESP_SLEEP_WAKEUP_TIMER) sleepRecord.byTimer = sleepRecord.byTimer + 1;
    else if (cause == ESP_SLEEP_WAKEUP_GPIO) {
        sleepRecord.byGpio = sleepRecord.byGpio + 1;
        sleepRecord.gpioIn = REG_READ(GPIO_IN_REG);
        sleepRecord.gpioIn1 = REG_READ(GPIO_IN1_REG);
        sleepRecord.gpioStatus = REG_READ(GPIO_STATUS_REG);
        sleepRecord.gpioStatus1 = REG_READ(GPIO_STATUS1_REG);
    }
    else {
        sleepRecord.byOther = sleepRecord.byOther + 1;
        // Which: each wake's causes, as esp_sleep_get_wakeup_causes gives them (bits by
        // esp_sleep_wakeup_cause_t), gathered.
        sleepRecord.otherCauses = sleepRecord.otherCauses | esp_sleep_get_wakeup_causes();
    }
    return ESP_OK;
}
// The number of boots in a row that followed a panic or watchdog reset. app_main holds the
// power latch through resets, so a crash early in startup would otherwise loop until the
// battery runs down.
static RTC_NOINIT_ATTR uint32_t crashBoots;
#define CRASH_BOOTS_MAX 3
// Entering or leaving file transfer mode hands USB between the console and the card. A
// step there that takes longer than TRANSFER_DEADLINE_US aborts, for a core dump and a
// reboot. The next boot logs the step, which is kept through the reset with a magic prefix.
#define TRANSFER_STEP_MAGIC 0x7a000000
#define TRANSFER_DEADLINE_US 15000000
static RTC_NOINIT_ATTR uint32_t transferStep;
static esp_timer_handle_t transferDeadline;
static void transferStuckBody(void * a0);
// Called from C, so nothing may be thrown back into it.
static void transferStuck(void * a0) noexcept
{
    Memory::guarded("transferStuck", [&] { transferStuckBody(a0); });
}

static void transferStuckBody(void * a0)
{
    ESP_LOGE("EPD_MAIN", "File transfer mode stuck at step %u", (unsigned)(transferStep & 0xff));
    abort();
}
static void setTransferStep(uint32_t step)
{
    transferStep = TRANSFER_STEP_MAGIC | step;
}

static const char *TAG = "EPD_MAIN";
static SDCard *sd = nullptr;
BookHandler *bookHandler = nullptr;
MenuHandler *menuHandler = nullptr;
Reader *reader = nullptr;
NotificationHandler *notificationHandler = nullptr;
Renderer *renderer = nullptr;


void configure_buttons_deep_sleep()
{
    // Configure all buttons as RTC GPIO inputs with pull-ups
    for (int i = 0; i < NUM_BUTTONS; i++) {
        gpio_num_t pin = button_pins[i];

        // Configure as RTC GPIO input
        rtc_gpio_init(pin);
        rtc_gpio_set_direction(pin, RTC_GPIO_MODE_INPUT_ONLY);

        // Enable pull-up (assuming button pulls to GND when pressed)
        rtc_gpio_pullup_en(pin);
        rtc_gpio_pulldown_dis(pin);
    }

    // Build a mask of all button pins
    uint64_t pin_mask = 0;
    for (int i = 0; i < NUM_BUTTONS; i++) {
        pin_mask |= (1ULL << button_pins[i]);
    }

    rtc_gpio_pullup_dis(USB_POWER_TRIGGER);
    rtc_gpio_pulldown_dis(USB_POWER_TRIGGER);
    rtc_gpio_init(USB_POWER_TRIGGER);
    rtc_gpio_set_direction(USB_POWER_TRIGGER, RTC_GPIO_MODE_INPUT_ONLY);
    pin_mask |= (1ULL << USB_POWER_TRIGGER);


    // Configure EXT1 wakeup: wake on ANY button press (goes low)
    esp_sleep_enable_ext1_wakeup(pin_mask, ESP_EXT1_WAKEUP_ANY_LOW);
}



// Standby's first stage: light sleep, every memory kept, so a press brings the page or menu
// back at once rather than starting the firmware again; after LIGHT_STANDBY_US asleep it
// goes on into deep sleep. On USB power, where light sleep would stop USB, it waits awake
// for a button, and goes to light sleep if USB is unplugged meanwhile. Returns true to
// resume, false for deep sleep. The power button's press runs its hold: held until the LED
// goes dark, the device powers off.
static const int64_t LIGHT_STANDBY_US = 60LL * 60 * 1000000;
static bool lightStandby(Renderer *renderer)
{
    auto pressed = [] {
        if (gpio_get_level(GPIO_NUM_42)) return true;
        for (int i = 0; i < NUM_BUTTONS; i++)
            if (!gpio_get_level(button_pins[i])) return true;
        return false;
    };
    // A press sent on the console ("press NAME") wakes it too, for tests.
    auto consolePress = [] {
        bool any = false;
        for (int i = 0; i < NUM_BUTTONS; i++)
            any = Device::getInstance().takeQueuedPress(button_pins[i]) || any;
        return any;
    };
    auto woken = [&] {
        if (gpio_get_level(GPIO_NUM_42)) {
            startHold(esp_timer_get_time());
            if (finishHold()) {
                renderer->deepSleep();
                Device::shutdown();
            }
        }
        int64_t since = esp_timer_get_time();
        while (pressed() && esp_timer_get_time() - since < 2000000) vTaskDelay(pdMS_TO_TICKS(10));
        return true;
    };
    while (pressed()) vTaskDelay(pdMS_TO_TICKS(10));   // what entered standby
    if (gpio_get_level(GPIO_NUM_16)) {
        ESP_LOGI(TAG, "Standby on USB power: waiting for a button or a console line");
        // Any line on the console wakes it too, as a press does, so a computer reaching the
        // device finds it answering without a press first; the line's request is taken by
        // the main loop once it has resumed.
        int64_t entered = esp_timer_get_time();
        while (gpio_get_level(GPIO_NUM_16)) {
            if (pressed() || consolePress()) return woken();
            if (consoleLineAt > entered) {
                // A "press" line queues its press just after the line is read: given a moment,
                // it is taken here, waking the device as a press would, rather than also acting.
                vTaskDelay(pdMS_TO_TICKS(20));
                if (consolePress()) return woken();
                ESP_LOGI(TAG, "Standby: woken by the console");
                return true;
            }
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        // Unplugged: the wake line rises a moment later.
        int64_t unplugged = esp_timer_get_time();
        while (!gpio_get_level(USB_POWER_TRIGGER) && esp_timer_get_time() - unplugged < 2000000)
            vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGI(TAG, "Standby: light sleep for up to %lld minutes", (long long)(LIGHT_STANDBY_US / 60000000));
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    for (int i = 0; i < NUM_BUTTONS; i++) gpio_wakeup_enable(button_pins[i], GPIO_INTR_LOW_LEVEL);
    gpio_wakeup_enable(USB_POWER_TRIGGER, GPIO_INTR_LOW_LEVEL);   // the power button, or USB plugged in
    esp_sleep_enable_gpio_wakeup();
    int64_t deadline = esp_timer_get_time() + LIGHT_STANDBY_US;
    while (true) {
        int64_t left = deadline - esp_timer_get_time();
        if (left <= 0) return false;
        esp_sleep_enable_timer_wakeup(left);
        esp_light_sleep_start();
        if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER) return false;
        if (pressed() || gpio_get_level(GPIO_NUM_16)) return woken();
        // woken with nothing down, by a bounce: asleep again for the rest of the time
    }
}

// How long startup loads before it shows the splash: a start that is quicker goes straight to
// its book or menu.
#define SPLASH_GRACE_US 2000000
// The library, listed after the open book's page was shown at startup (see main_task), a step
// in each of the main loop's pauses, so a page turn waits for one step at most: the records
// read from the index (a second), the card scanned (two), and the index written (one and a
// half), which nothing waits for.
static bool libraryPending = false, recordsRead = false, indexOwed = false;
static void listLibraryStep()
{
    int64_t started = esp_timer_get_time();
    if(indexOwed)
    {
        indexOwed = false;
        bookHandler->writeIndex();
        ESP_LOGI(TAG, "Library index written under the open book in %lld ms", (long long)((esp_timer_get_time() - started) / 1000));
        return;
    }
    if(!libraryPending) return;
    if(!recordsRead)
    {
        ESP_LOGI(TAG, "busy: listing the library");
        recordsRead = true;
        bookHandler->loadBooks();
        ESP_LOGI(TAG, "Library records read under the open book in %lld ms", (long long)((esp_timer_get_time() - started) / 1000));
        return;
    }
    libraryPending = false;
    indexOwed = true;
    bookHandler->quietListing = true;
    bookHandler->listBooks(true, false);
    bookHandler->quietListing = false;
    bookHandler->openedEarly = nullptr;
    menuHandler->updateSettingsValues();
    menuHandler->layoutLibraryMenu();
    menuHandler->updateFontSelect();
    menuHandler->updateFontSize();
    Device &device = Device::getInstance();
    if(reader->book)
    {
        device.recentBookPath = reader->book->path;
        menuHandler->SetBookElementActive(reader->book);
    }
    ESP_LOGI(TAG, "Library listed under the open book in %lld ms", (long long)((esp_timer_get_time() - started) / 1000));
    ESP_LOGI(TAG, "done: listing the library");
}
// The library listed now, for something that needs it.
static void listLibraryNow()
{
    while(libraryPending) listLibraryStep();
}

// A pass of the main loop threw, most likely for want of memory, and its work was abandoned
// as it unwound. Free what is kept only to save time, leave the book if one was open (its
// pages, part laid out, are not to be trusted), and say so; the next press goes on from the
// menu. Failures one after another with nothing between them end in an abort, for a core
// dump and a restart into the menu, rather than a loop.
static void recoverFromShortage(const char *what)
{
    static int inARow = 0;
    static int64_t last = 0;
    Memory::report("main loop", what);
    int64_t now = esp_timer_get_time();
    inARow = now - last < 10000000 ? inARow + 1 : 1;
    last = now;
    if (inARow > 3) {
        ESP_LOGE(TAG, "memory: failures one after another; restarting");
        abort();
    }
    try {
        Device &device = Device::getInstance();
        Memory::release();
        // The book is closed at once, read or being opened, as freeing it is what makes room;
        // the notice says so and waits for Close.
        bool bookClosed = reader->book != nullptr;
        if (bookClosed) reader->close();   // saved, and its pages and caches freed
        device.state = Device::State::Menu;
        device.clearButtonLatches();
        device.clearQueuedButtons();
        notificationHandler->drawMemoryNotice(bookClosed);
        device.memoryNoticeShown = true;
        ESP_LOGI(TAG, "memory: recovered, in the %s", device.state == Device::State::Menu ? "menu" : "same mode");
        ESP_LOGI(TAG, "ready");
    } catch (...) {
        ESP_LOGE(TAG, "memory: recovering failed too; restarting");
        abort();
    }
}

void main_task(void *param) {
    Memory::setMainTask();
    // Other tasks short of memory ask this one to give way, waking its loop.
    Memory::setWaker(Device::wake);
    // cJSON's trees (Calibre, the web server, settings, catalogs) are allocated as the rest
    // are, the caches giving way should they not fit.
    static cJSON_Hooks hooks = {memoryAllocate, free};
    cJSON_InitHooks(&hooks);
    memoryCheckpoint("main task");
    esp_sleep_wakeup_cause_t wakeupReason = esp_sleep_get_wakeup_cause();
    bool debugStandbyWake = wakeupReason==ESP_SLEEP_WAKEUP_TIMER && debugStandbyMagic==DEBUG_STANDBY_MAGIC;
    debugStandbyMagic = 0;
    gpio_set_direction(GPIO_NUM_16, GPIO_MODE_INPUT); //configure the usb detect pin power button pin
    gpio_pulldown_en(GPIO_NUM_16); 
    gpio_hold_en(GPIO_NUM_16);
    gpio_set_direction(GPIO_NUM_42, GPIO_MODE_INPUT);
    gpio_pulldown_en(GPIO_NUM_42);
    gpio_hold_en(GPIO_NUM_42);

    gpio_pullup_dis(USB_POWER_TRIGGER);
    gpio_pulldown_dis(USB_POWER_TRIGGER);
    gpio_set_direction(USB_POWER_TRIGGER, GPIO_MODE_INPUT);
    gpio_wakeup_enable(USB_POWER_TRIGGER,GPIO_INTR_LOW_LEVEL); //configure the usb/power detect pin

    Device& device = Device::getInstance(); //get the global device object
    device.configureButtons(); //configure the buttons and enable deep sleep wakeup
    esp_sleep_enable_gpio_wakeup();

    renderer = new Renderer(); //start the renderer
    memoryCheckpoint("renderer");
    device.renderer = renderer;
    renderer->init();

    reader = new Reader();
    memoryCheckpoint("reader");
    device.reader = reader;
    renderer->framebuffer = reader->leftPageFrameBuffer; //set it to something, just to be sure
    // Both pages cleared at once, by a full refresh, so a start shows itself as soon as it can
    // however long the card and the fonts then take (indexing a card of new fonts showed
    // nothing for a minute), and whatever ghost the last pages left goes with them.
    renderer->clearScreenBuffer(reader->leftPageFrameBuffer);
    renderer->clearScreenBuffer(reader->rightPageFrameBuffer);
    renderer->epd.fullUpdateNext();
    renderer->epd.DisplayPictureBoth(reader->leftPageFrameBuffer, reader->rightPageFrameBuffer);

    sd = new SDCard("/sdcard", GPIO_NUM_41, GPIO_NUM_40, GPIO_NUM_39); //mount the sd card
    sdDiagRecordMount(wakeupReason, sd->attempts, sd->firstError, sd->lastError);

    notificationHandler = new NotificationHandler(renderer);
    device.notificationHandler = notificationHandler;
    device.sd = sd;

    if(!sd->mountedSuccesfully) //check if the sd card is actually loaded before we proceed
    {
        notificationHandler->drawSDcardErrorNotification(); //show possible error and shutdown
        Device::dubbleBuzz();
        Device::shutdown();
    }


    int64_t now = esp_timer_get_time();
    while(gpio_get_level(GPIO_NUM_42) && !gpio_get_level(PAGE_LEFT_BUTTON)) { //check if we need to safeboot
        vTaskDelay(10);
            if(esp_timer_get_time() - now> 3000000) //safeboot if pressed for more than 3 seconds
            {
                notificationHandler->drawNotification("Entering safeboot");
                device.safeBoot = true;
            }
        }

    now = esp_timer_get_time();
    while(gpio_get_level(GPIO_NUM_42) && gpio_get_level(GPIO_NUM_16) && !gpio_get_level(USB_POWER_TRIGGER))  { //check if we need to boot into storage access
            vTaskDelay(10);
            
            if(esp_timer_get_time() - now> 1000000) //boot into storage access if the button is pressed for 1s
            {
                notificationHandler->drawStorageAccessNotication();
                pauseStartupDeadline(); // until the cable is unplugged, which restarts
                Device::buzz();
                //stop usb cdc and unmount sd card
                tinyusb_console_deinit(TINYUSB_CDC_ACM_0);
                tinyusb_cdcacm_deinit(TINYUSB_CDC_ACM_0);
                tinyusb_driver_uninstall();
                delete(sd);
                vTaskDelay(10);

                ESP_LOGI(TAG, "USB Mass Storage mode");
                if (usb_msc_sdmmc_start(GPIO_NUM_41, GPIO_NUM_40, GPIO_NUM_39, 1) == ESP_OK) {

                    // Wait until USB cable disconnected (GPIO low)
                    while(gpio_get_level(GPIO_NUM_16)) {
                        vTaskDelay(10);
                    }

                    ESP_LOGI(TAG, "USB disconnected, stopping MSC...");
                    usb_msc_stop();  // stop MSC
                    esp_restart();
                    
                } else {
                    ESP_LOGE(TAG, "USB MSC failed to start");
                }


            }

        }




    // Held at power-on (without USB) until the LED goes dark, the button powers off again.
    if(gpio_get_level(GPIO_NUM_42) && !gpio_get_level(GPIO_NUM_16) && heldForPowerOff())
        Device::shutdown();



    // Booting with USB connected asks first whether to charge or to connect to the
    // computer, before the library loads, so books can be added without waiting for it.
    bool timerShutdown = wakeupReason==ESP_SLEEP_WAKEUP_TIMER && !debugStandbyWake;
    bool usbAtBoot = !timerShutdown && gpio_get_level(GPIO_NUM_16) && !gpio_get_level(USB_POWER_TRIGGER);
    // The interface's language, before anything shows its text: the splash, and the menus,
    // some of whose text is made as they are built.
    Translation::scan();
    Translation::use(Device::savedLanguage());
    notificationHandler->splashDueAt = esp_timer_get_time() + SPLASH_GRACE_US; // while the fonts and library load
    // Tables kept as long as the firmware runs, made now, so they lie at the bottom of the
    // heap rather than among the first book's memory, holding it apart once that is freed.
    StyleSheet::prepareDefaults();
    srgbTable();
    renderer->fontHandler.indexFonts(); //load the fonts
    memoryCheckpoint("fonts indexed");
    BookFontCache::emptyIfAsked();   // here, rather than in the opening a test then times

    menuHandler =  new MenuHandler(renderer); //populate the handlers
    memoryCheckpoint("menus");
    device.menuHandler = menuHandler;
    bookHandler = new BookHandler();
    device.bookHandler = bookHandler;

    device.loadAppState(); //load the state of the bookhandler
    // The card is served over USB from here on, but the main loop names the open book only
    // once it runs; until then, the book the device will reopen is kept from being written.
    Ninep::protect(device.activeBookPath);
    unlink(Ninep::REPLACED_COPY);   // an open book replaced before a crash or a pulled cable
    device.initADC();
    device.loadSettings();
    device.applyMenuFont();
    menuHandler->updateMenuSize();
    device.saveSettings();

    if(usbAtBoot)
    {
        device.usb_state=Device::usbState::Charging;
        gpio_wakeup_disable(USB_POWER_TRIGGER);
        gpio_wakeup_enable(USB_POWER_TRIGGER,GPIO_INTR_HIGH_LEVEL);
        esp_sleep_enable_gpio_wakeup();
    }

    esp_reset_reason_t resetReason = esp_reset_reason();
    bool afterCrash = resetReason==ESP_RST_PANIC || resetReason==ESP_RST_INT_WDT || resetReason==ESP_RST_TASK_WDT || resetReason==ESP_RST_WDT;
    cardCheckOwed = afterCrash;
    {
        if(device.safeBoot) renderer->fontHandler.loadFont(-1, 0); //in safeboot we use unifont only
        else device.loadFont();
        // Starting in the book being read, its page is shown first, from its own record, and
        // the library is listed after, in the main loop's first pause, or at once if
        // something needs it sooner (listLibraryNow). Not when the index must be made
        // anew, which takes a minute and shows its progress on the splash, after a crash
        // (below), in safe boot, before a timer's power off, or when the book must be
        // paginated again.
        if(device.state==Device::State::Reading && !device.safeBoot && !afterCrash && !timerShutdown && bookHandler->indexReady())
        {
            memoryCheckpoint("book font");
            Book *book = bookHandler->openBeforeListing(device.activeBookPath);
            memoryCheckpoint("book record");
            if(book && book->totalPageCount > 0 && !book->chapterPageCounts.empty() &&
               book->matchesRenderSettings(book->getCurrentRenderSettings()) && reader->init(book,renderer))
            {
                notificationHandler->splashShown = false;
                notificationHandler->splashDueAt = 0;   // the page comes next
                memoryCheckpoint("book read");
                reader->openPage();
                notificationHandler->endIndexing();
                libraryPending = true;
                memoryCheckpoint("book shown");
            }
            else
            {
                bookHandler->openedEarly = nullptr;
                reader->book = nullptr;
                delete book;
            }
        }
    }
    if(!libraryPending)
    {
        bookHandler->listBooks();
        memoryCheckpoint("library");
        notificationHandler->splashShown = false; // loading is done
        notificationHandler->splashDueAt = 0;
        menuHandler->updateSettingsValues();
        menuHandler->layoutLibraryMenu(); //load the book menu structure, and load the current settings values
        menuHandler->updateFontSelect(); //and update the font options in the menu
        menuHandler->updateFontSize(); //and update the font size options
    
        if(device.safeBoot) device.state=Device::State::Menu; 

    
        if(device.state==Device::State::Reading) //Here we check if there is actually a valid book loading
        {
            Book *book = bookHandler->findBookByPath(device.activeBookPath);
            if(!book) device.state=Device::State::Menu; 
            else if(book->totalPageCount==0) device.state=Device::State::Menu; 
            // After a crash, the book being read may be what crashed, and opening it again
            // would crash on every boot; start in the menu, where it can be opened by hand.
            if(afterCrash)
            {
                ESP_LOGW(TAG, "Starting in the menu after a crash (reset reason %d)", (int)resetReason);
                device.state=Device::State::Menu;
            }
        }


        if(device.state==Device::State::Menu)//boot into the bookmenu
        {
            menuHandler->drawMenu();
        
        }
        else if(device.state==Device::State::Reading) //or boot into reading
        {
            Book *book = bookHandler->findBookByPath(device.activeBookPath);
            // As when a book is opened from the menu: page counts made under other settings or
            // another layout version (a firmware update raises it), or missing, are made again,
            // or the book would open with pages that no longer match its text.
            if(!book->matchesRenderSettings(book->getCurrentRenderSettings()) || book->chapterPageCounts.empty())
            {
                notificationHandler->drawBookOpeningNotification(book->title);
                bookHandler->reindexBook(book);
            }
            if(reader->init(book,renderer))
            {
                reader->openPage();
                notificationHandler->endIndexing();
                device.recentBookPath = book->path;
                menuHandler->SetBookElementActive(book);
            }
            else
            {
                device.state=Device::State::Menu; // the book cannot be read any more
                menuHandler->drawMenu();
            }
        }
    }

    if(wakeupReason==ESP_SLEEP_WAKEUP_TIMER && !debugStandbyWake) //if we have woken up from deep sleep because of a timer, this will trigger and shutdown the device
    {
        Device::dubbleBuzz();
        device.notificationHandler->drawPowerOffNotification();
        renderer->deepSleep();
        Device::shutdown();
    }
    
    last_interaction_time = esp_timer_get_time();
    // Standby's timer, unless its timeout is Never (0).
    if(device.deviceSettings.standbyTimeout > 0)
        esp_sleep_enable_timer_wakeup(device.deviceSettings.standbyTimeout*60000000 + 100000); //start the sleep timer




    crashBoots = 0; // started up
    if((transferStep & 0xffffff00) == TRANSFER_STEP_MAGIC) {
        ESP_LOGE(TAG, "File transfer mode was stopped at step %u", (unsigned)(transferStep & 0xff));
        transferStep = 0;
    }
    esp_timer_create_args_t deadlineArgs = {};
    deadlineArgs.callback = transferStuck;
    deadlineArgs.name = "transferDeadline";
    esp_timer_create(&deadlineArgs, &transferDeadline);
    // Keyboards and remotes connect from the start when Bluetooth is on.
    memoryCheckpoint("before Bluetooth");
    if(device.deviceSettings.bluetooth) Bluetooth::start();
    memoryCheckpoint("main loop");
    mainLoopRunning = true;
    // From here the chip light-sleeps between passes: before, startup does nothing but work.
    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "main loop", &loopAwake);
    esp_pm_lock_acquire(loopAwake);
    {
        esp_pm_sleep_cbs_register_config_t callbacks = {};
        callbacks.exit_cb = countLightSleep;
        esp_pm_light_sleep_register_cbs(&callbacks);
        esp_pm_config_t pm = {};
        pm.max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
        pm.min_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;   // no frequency changes, only sleep
        pm.light_sleep_enable = true;
        esp_err_t configured = esp_pm_configure(&pm);
        if (configured != ESP_OK) ESP_LOGE("power", "No automatic light sleep: %s", esp_err_to_name(configured));
    }
    // A turn's gray pass is skipped when the screen has changed again while it was drawn
    // (drawing is owed): input that changes nothing leaves it to finish.
    EpdIf::skipHook = []() { return Device::getInstance().drawOwed; };
    Bluetooth::setWakeHook(Device::wake);
    pauseStartupDeadline();
    while(1) try //this is the main interaction loop; a pass that throws is abandoned (recoverFromShortage)
    {
        // Record when the last actions finished, for key repeat. Once an action has finished
        // and its display update is done, "ready" tells a host pressing buttons to go on.
        // Every press latched is owed one, even one no handler takes (Left in a menu with
        // nothing to its left): its latch is cleared below, its iteration over.
        static bool readyOwed = true; // also owed once the main loop starts
        static unsigned readiedPress = 0;
        // A pass that ended before the buttons were acted on (the panels powering down, USB
        // power arriving) leaves its latched press to the next pass, which acts on it: cleared
        // here, it was lost, as a press that came just as the panels powered down after an
        // idle spell was.
        if(latchesTaken)
        {
            readyOwed |= device.finishButtonActions();
            readyOwed |= device.lastPress != readiedPress;
            if(device.lastPress != readiedPress) noticeShown = false;   // the press draws the screen
            Device::getInstance().resetLatchTimeOut(10000);
            Device::getInstance().clearButtonLatches();
        }
        // Draw what the presses and keys acted on left owed, once none waits and the panels
        // show the last update: presses that came while they updated have all been taken,
        // and the screen shows where they ended. The display task wakes the loop as it
        // finishes an update.
        if(device.drawOwed && !device.pressWaiting() && !renderer->epd.updating()) device.drawOwedNow();
        // With no button down, let the refresh in flight finish and the panels power down.
        bool anyButtonDown = false;
        for(int i=0;i<NUM_BUTTONS;i++) anyButtonDown |= device.buttonStates[button_pins[i]];
        // When the next thing the loop does by the clock is due: the loop waits until then,
        // awake or in light sleep, unless input comes first.
        int64_t due = INT64_MAX;
        auto dueBy = [&due](int64_t at) { if(at < due) due = at; };
        if(renderer->epd.displaysPoweredOn) dueBy(renderer->epd.DisplayPowerTimer + renderer->epd.holdUs() + 100000);
        // The menus list the libraries and networks found as their searches answer.
        if(device.state==Device::State::Menu)
        {
            menuHandler->pollLibrarySearch();
            menuHandler->pollWifiScan();
            menuHandler->pollBluetooth();
        }
        // The web transfer item names the device as it is announced.
        if(Wifi::mdnsPoll() && device.state==Device::State::Menu)
        {
            menuHandler->updateWebTransferItem();
            menuHandler->drawMenu();
        }
        // The menus' clock is redrawn as the minute changes, waking for it, but not over a
        // notice still shown, whose right page the menu's would replace; the press that
        // ends the notice draws the menu, clock and all.
        if(device.state==Device::State::Menu && !noticeShown && !notificationHandler->onPanels() && menuHandler->tickClock())
            dueBy(esp_timer_get_time() + (60 - time(nullptr) % 60) * 1000000LL + 100000);
        // Once the panels show the last update (and no button is held), "ready". The loop does
        // not wait for an update in flight: updates are recorded as they are asked for, so
        // the pages may be drawn again at once, and a press that comes meanwhile is taken
        // now (the next chapter's page laid out while the last page is still being shown);
        // the display task wakes the loop as it finishes.
        if(!anyButtonDown && !renderer->epd.updating() && !device.drawOwed && NoteEditor::instance().finishDue() == INT64_MAX) {
            renderer->epd.finishRefresh();
            // Grays a press skipped, with nothing drawn since that would bring them, and the
            // menus' drafts a second after the last (a note finishes its own).
            if(renderer->epd.graysPending() && !device.pressWaiting()) renderer->epd.finishGrays();
            else if(device.state != Device::State::Notes && esp_timer_get_time() >= renderer->epd.draftsFinishDue() &&
                    !device.pressWaiting())
                renderer->epd.finishDrafts();
        }
        if(!anyButtonDown && !renderer->epd.updating() && !device.drawOwed && NoteEditor::instance().finishDue() == INT64_MAX &&
           !renderer->epd.graysPending() && (device.state == Device::State::Notes || !renderer->epd.draftsPending())) {
            if(readyOwed) {
                ESP_LOGI(TAG, "ready %u", (unsigned)device.lastPress);
                readiedPress = device.lastPress;
                readyOwed = false;
            }
        }
        // Save the reading position once the reader has been idle a few seconds after a
        // page turn, waking from light sleep for it.
        if(device.state==Device::State::Reading && reader->book)
        {
            static const Book *positionBook = nullptr;
            static int seenPage = -1, savedPage = -1;
            static int64_t turnedAt = 0;
            int64_t t = esp_timer_get_time();
            if(reader->book != positionBook) {
                positionBook = reader->book;
                seenPage = savedPage = reader->book->currentPage;
            }
            if(reader->book->currentPage != seenPage) {
                seenPage = reader->book->currentPage;
                turnedAt = t;
            }
            if(seenPage != savedPage)
            {
                if(!anyButtonDown && t - turnedAt >= POSITION_IDLE_US) {
                    bookHandler->savePosition(reader->book);
                    savedPage = seenPage;
                }
                else dueBy(turnedAt + POSITION_IDLE_US);
            }
        }
        // The open book is paginated a chapter at a time while the reader is idle; a press
        // stops it, and the chapter is laid out again at the next pause.
        bool paginating = false;
        if(device.state==Device::State::Reading && reader->book && !anyButtonDown && !device.inputPending() && !device.drawOwed)
            paginating = reader->paginateInBackground();
        // The card check a crash left owed, in a pause: it keeps every task off the card for
        // about five seconds.
        // Quiet means no press and no request from a computer using the card, so the check
        // never stalls a copy.
        static unsigned checkPressSeen = 0;
        static int64_t checkQuietSince = 0;
        if(device.pressesTaken != checkPressSeen)
        {
            checkPressSeen = device.pressesTaken;
            checkQuietSince = esp_timer_get_time();
        }
        if(Ninep::attached()) checkQuietSince = std::max(checkQuietSince, Ninep::lastRequest());
        if(Mtp::attached()) checkQuietSince = std::max(checkQuietSince, Mtp::lastRequest());
        if(cardCheckOwed && !paginating && !libraryPending && !indexOwed && !anyButtonDown && !device.inputPending() &&
           !device.drawOwed && (device.state==Device::State::Menu || device.state==Device::State::Reading))
        {
            if(esp_timer_get_time() - checkQuietSince >= CARD_CHECK_IDLE_US)
            {
                cardCheckOwed = false;
                CardCheck::Report report;
                std::string why;
                bool ok = CardFs::check(true, report, why);
                ESP_LOGI(TAG, "card check after a crash: %s", MenuHandler::cardCheckSummary(ok, report, why).c_str());
                menuHandler->showCardCheck(ok, report, why, true);
                if(!ok || report.damaged()) noticeShown |= device.state==Device::State::Menu;
            }
            else dueBy(checkQuietSince + CARD_CHECK_IDLE_US);
        }
        // Light sleep would stop USB, and drop the Wi-Fi connection while the radio is up.
        // Bluetooth's connection keeps through it.
        bool usbPowered = gpio_get_level(GPIO_NUM_16), repeating = device.repeatUnfinished();
        bool wifiUp = Wifi::running() || Wifi::connected(), bluetoothUp = Bluetooth::running();
        if(bluetoothUp) Bluetooth::maintain();
        // Nor while the input task reads a change, a press waits, or a button is held: all
        // stop in light sleep, and a held button's pin wakes the chip only as it is let go,
        // so a held button would not repeat.
        // The display task keeps the chip awake while it draws, with its own lock.
        bool inputBusy = Device::inputSettlingNow() || device.inputPending() || anyButtonDown || device.drawOwed;
        // The rest of what is due: standby after the chosen idle minutes, a note's save after
        // a pause in typing, and Bluetooth's stop after its idle minutes.
        if(device.deviceSettings.standbyTimeout > 0)   // 0 is Never
            dueBy(last_interaction_time + device.deviceSettings.standbyTimeout*60000000LL + 100000);
        dueBy(NoteEditor::instance().saveDue());
        dueBy(NoteEditor::instance().finishDue());
        if(device.state != Device::State::Notes) dueBy(renderer->epd.draftsFinishDue());
        // Bluetooth wakes the loop for its changes; its own deadlines are its link's slowing
        // after a pause in typing and, with nothing connected, looking again for the keyboard.
        if(bluetoothUp) dueBy(Bluetooth::nextDue());
        if(bluetoothUp && device.deviceSettings.bluetoothIdle > 0)
            dueBy(Bluetooth::lastKey() + device.deviceSettings.bluetoothIdle * 60000000LL + 100000);
        int64_t untilDue = due == INT64_MAX ? INT64_MAX : std::max<int64_t>(due - esp_timer_get_time(), 1000);
        bool listing = libraryPending || indexOwed;   // the library is being listed, a step a pause
        bool mayRest = !usbPowered && !repeating && !wifiUp && !paginating && !listing && !inputBusy;
        if(usbPowered) sleepRecord.keptByUsb++;
        else if(repeating) sleepRecord.keptByRepeat++;
        else if(wifiUp) sleepRecord.keptByWifi++;
        else if(paginating || listing) sleepRecord.keptByPaginating++;
        else if(inputBusy) sleepRecord.keptByInput++;

        // Wait for input or the next thing due. Input (a button's change, a key, the console, USB
        // power coming or going, the power button, a computer attaching over 9P, a change in
        // Bluetooth's connections) wakes the loop at once. Briefly while a button is held or
        // repeating, a press or a change is being taken, a key held in a note repeats, or a book
        // is being paginated; at most a second while Wi-Fi, the web server, Calibre, or a 9P
        // session runs, whose changes the loop looks for; otherwise until the next thing due,
        // Bluetooth's deadlines among them, or, with nothing due, until input: on battery the
        // chip then sleeps until a press (decided 2026-12-18; it woke once a minute before, in
        // case a source of events was missed, and a press still wakes it).
        bool quick = anyButtonDown || repeating || paginating || listing || Device::inputSettlingNow() ||
                     device.inputPending() || NoteEditor::instance().keyHeld();
        bool active = wifiUp || WebServer::running() || Calibre::running() || (Ninep::attached() || Mtp::attached());
        int64_t wait = quick ? 20000 : active ? 1000000 : -1;
        int64_t untilNext = untilDue == INT64_MAX ? -1 : std::max<int64_t>(due - esp_timer_get_time(), 0);
        if(wait < 0 || (untilNext >= 0 && untilNext < wait)) wait = untilNext;
        // The chip may light-sleep while the loop waits, woken by a button, USB power, the
        // power button, a Bluetooth event, or the wait's end.
        if(mayRest) esp_pm_lock_release(loopAwake);
        Device::waitForInput(wait);
        if(mayRest) esp_pm_lock_acquire(loopAwake);
        // Between passes nothing holds a face the last one was given, so it may be closed.
        if(device.renderer) device.renderer->fontHandler.betweenPasses();
        Memory::serveRequests();
        // The input task reads the buttons as they change; the next press it queued is
        // latched here, if it has not been already.
        device.deferDraws = true;   // keys typed into a note change it; it is drawn above
        latchesTaken = false;
        device.latchQueued();
        device.deferDraws = false;
        // Presses made while the actions below run are held back until the latches they
        // act on are cleared, then latched for the next pass.
        device.setLatchTimeOut(INT32_MAX);
        // The library, if the book was shown before it was listed: in the first pause, or
        // now, for anything but a page turn in the book.
        if(libraryPending || indexOwed)
        {
            bool needed = device.state!=Device::State::Reading || libraryRequested || openRequested || selectRequested ||
                          setRequested || showRequested;
            for(gpio_num_t pin : {ARROW_LEFT_BUTTON, MIDDLE_BUTTON, ARROW_UP_BUTTON, ARROW_DOWN_BUTTON, ARROW_RIGHT_BUTTON})
                needed |= device.buttonLatchedStates[pin] != 0;
            if(needed && libraryPending) listLibraryNow();
            else if(!anyButtonDown && !device.inputPending() && !renderer->epd.updating()) listLibraryStep();
        }

        // The console's requests are served below, so work given way to them may go on.
        device.consoleAsked = false;
        if(debugDumpRequested)
        {
            debugDumpRequested = false;
            dumpDisplayedScreens();
        }
        serveRebootNotice();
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
            readyOwed = true;
        }
        if(selectRequested)
        {
            selectRequested = false;
            int index = device.state==Device::State::Menu ? menuHandler->selectByName(selectRequest) : -1;
            if(index >= 0) ESP_LOGI(TAG, "select %s: %d", selectRequest, index);
            else ESP_LOGI(TAG, "select %s: no such item", selectRequest);
            readyOwed = true;
        }
        if(showRequested)
        {
            showRequested = false;
            bool shown = showNotice(showRequest);
            noticeShown |= shown;
            ESP_LOGI(TAG, "show %s: %s", showRequest, shown ? "shown" : "no such notice");
            readyOwed = true;
        }
        if(exampleNetworksRequested >= 0)
        {
            bool on = exampleNetworksRequested;
            exampleNetworksRequested = -1;
            menuHandler->showExampleNetworks(on);
            if(device.state==Device::State::Menu) menuHandler->drawMenu();
            ESP_LOGI(TAG, "wifi examples %s", on ? "on" : "off");
            readyOwed = true;
        }
        if(libraryRequested)
        {
            // One line a book, then an end line: a host finds a book's path here and opens it
            // with "open PATH", without walking the menus to it.
            libraryRequested = false;
            for(Book *book : device.bookHandler->bookList)
            {
                cJSON *line = cJSON_CreateObject();
                cJSON_AddStringToObject(line, "path", book->path.c_str());
                cJSON_AddStringToObject(line, "title", book->title.c_str());
                cJSON_AddStringToObject(line, "author", book->author.c_str());
                char *text = cJSON_PrintUnformatted(line);
                printf("library: %s\n", text ? text : "{}");
                cJSON_free(text);
                cJSON_Delete(line);
            }
            printf("library: end %u\n", (unsigned)device.bookHandler->bookList.size());
        }
        if(openRequested)
        {
            // Open a book as the library's Center does, leaving the one being read as Center
            // leaves it, with its position saved.
            openRequested = false;
            noticeShown = false;
            std::string path = openRequest;
            if(path.rfind("/sdcard/", 0) != 0) path = "/sdcard" + std::string(path[0] == '/' ? "" : "/") + path;
            Book *found = nullptr;
            for(Book *book : device.bookHandler->bookList)
                if(book->path == path) found = book;
            const char *outcome = "opened";
            if(!found) outcome = "no such book";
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
                // The book replaces the notice that memory ran out, if it is shown, and so
                // its wait for Close, which would otherwise take every press in the book.
                device.memoryNoticeShown = false;
                try {
                    menuHandler->openBook(found);
                } catch (...) {
                    // The host waits for an outcome; the main loop's guard recovers.
                    ESP_LOGI(TAG, "open %s: failed", path.c_str());
                    throw;
                }
            }
            ESP_LOGI(TAG, "open %s: %s", path.c_str(), outcome);
            readyOwed = true;
        }
        if(forgetRequested)
        {
            // As if never opened: no page counts or starts, at its first page, and the books'
            // fonts gone from the card when the firmware next starts (the host restarts it,
            // so nothing kept in memory serves the opening either).
            forgetRequested = false;
            std::string path = forgetRequest;
            if(path.rfind("/sdcard/", 0) != 0) path = "/sdcard" + std::string(path[0] == '/' ? "" : "/") + path;
            Book *found = nullptr;
            for(Book *book : device.bookHandler->bookList)
                if(book->path == path) found = book;
            const char *outcome = "forgotten";
            if(!found) outcome = "no such book";
            else if(device.state == Device::State::Reading && reader->book == found) outcome = "leave the book first";
            else
            {
                if(reader->book == found) reader->close();
                device.bookHandler->complete(found);
                found->chapterPageCounts.clear();
                found->chapterEstimated.clear();
                found->pageStarts.clear();
                found->tocPages.clear();
                found->imageSizes.clear();
                found->locatedPage = -1;
                found->totalPageCount = 0;
                found->currentPage = 0;
                found->currentPageElementIndex = 0;
                found->currentPageChapterIndex = 0;
                device.bookHandler->saveBook(found);
                BookFontCache::forgetAtStart();
            }
            ESP_LOGI(TAG, "cache forget %s: %s", path.c_str(), outcome);
            readyOwed = true;
        }
        if(chapterRequested >= 0)
        {
            int chapter = chapterRequested;
            chapterRequested = -1;
            noticeShown = false;
            bool reading = device.state==Device::State::Reading && reader->book;
            int chapters = reading ? (int)reader->book->chapterPageCounts.size() : 0;
            if(!reading) ESP_LOGI(TAG, "chapter %d: no book is open", chapter);
            else if(chapter < 0 || chapter >= chapters) ESP_LOGI(TAG, "chapter %d: no such chapter; the book has %d, from 0", chapter, chapters);
            else {
                reader->openChapter(chapter);
                ESP_LOGI(TAG, "chapter %d: opened", chapter);
            }
            readyOwed = true;
        }
        // The web server runs beside everything else. The book last read is kept from it;
        // the books it changed are taken into the library, unless the menu is showing the
        // library, whose items would be replaced under it; and it stops after a while
        // without a request. Its requests keep the device from standby. On USB power, where
        // the radio costs nothing, it and calibre's connection keep the device from standby
        // while they run, however idle, and the web server is not stopped for idling.
        bool usbPower = gpio_get_level(GPIO_NUM_16);
        static std::vector<WebServer::Change> libraryChanges;
        if(WebServer::running())
        {
            WebServer::protect(device.activeBookPath);
            for(auto &change : WebServer::takeChanges()) libraryChanges.push_back(change);
            last_interaction_time = std::max(last_interaction_time, usbPower ? esp_timer_get_time() : WebServer::lastRequest());
            if(!usbPower && esp_timer_get_time() - WebServer::lastRequest() > WEB_IDLE_US)
            {
                ESP_LOGI(TAG, "Stopping the idle web server");
                menuHandler->stopWebTransfer();
                if(device.state==Device::State::Menu) menuHandler->drawMenu();
            }
        }
        // The 9P server runs whenever USB is up; the books and fonts it changes are taken
        // like the web server's, and its requests keep the device awake.
        Ninep::protect(device.activeBookPath);
        for(auto &change : Ninep::takeChanges()) libraryChanges.push_back({change.path, change.removed});
        if(Ninep::attached()) last_interaction_time = std::max(last_interaction_time, Ninep::lastRequest());
        last_interaction_time = std::max(last_interaction_time, (int64_t)consoleLineAt);
        if(Mtp::attached()) last_interaction_time = std::max(last_interaction_time, Mtp::lastRequest());
        // What the web server is doing shows under its menu item.
        std::string webActivity;
        if(WebServer::takeActivity(webActivity))
        {
            menuHandler->webActivity = webActivity;
            menuHandler->updateWebTransferItem();
            if(device.state==Device::State::Menu) menuHandler->drawMenu();
        }
        // Fonts sent or deleted over Wi-Fi are indexed once uploads have paused for a few
        // seconds (over USB, once nothing has been written for as long, a copy in progress
        // included: a mounted card is never without requests, as the computer and programs
        // such as calibre look at it), while the menu shows and none of its font pickers is open, so nothing
        // laid out or drawn changes its fonts underneath.
        static bool fontsOwed = false;
        bool fontsArrived = WebServer::takeFontsChanged();
        fontsArrived |= Ninep::takeFontsChanged();
        if(fontsArrived && !fontsOwed) ESP_LOGI(TAG, "busy: indexing the fonts");
        if(fontsArrived) fontsOwed = true;
        if(fontsOwed && device.state==Device::State::Menu && !menuHandler->showingFontPickers() &&
           (!WebServer::running() || esp_timer_get_time() - WebServer::lastRequest() > FONT_QUIET_US) &&
           esp_timer_get_time() - Ninep::lastWrite() > FONT_QUIET_US)
        {
            fontsOwed = false;
            ESP_LOGI(TAG, "Indexing the fonts again");
            bool menuFontChanged = device.rescanFonts();
            menuHandler->refillFontPickers();
            if(menuFontChanged) menuHandler->drawMenu();
            ESP_LOGI(TAG, "done: indexing the fonts");
        }
        // calibre's connection runs beside everything else too: the books it sends or deletes
        // are taken into the library alike, the menu shows how it goes, and its requests,
        // but not its keepalives, keep the device from standby.
        Calibre::protect(device.activeBookPath);
        for(auto &change : Calibre::takeChanges()) libraryChanges.push_back({change.path, change.removed});
        if(Calibre::running())
            last_interaction_time = std::max(last_interaction_time, usbPower ? esp_timer_get_time() : Calibre::lastActivity());
        if(Calibre::statusChanged())
        {
            if(!Calibre::running()) menuHandler->calibreEnded();
            menuHandler->updateCalibreItem();
            if(device.state==Device::State::Menu) menuHandler->drawMenu();
        }
        if(!libraryChanges.empty()) listLibraryNow();
        if(!libraryChanges.empty())
        {
            // Where the reader is in the library, if it is open: found again in the library
            // made anew, so the list changes in place without moving the reader.
            MenuHandler::LibraryPlace place = menuHandler->libraryPlace();
            // Each book is taken as it is now: its last change counts, and one added that is
            // gone again, replaced and then deleted, say, is removed rather than read.
            std::map<std::string, bool> removed;
            for(auto &change : libraryChanges) removed[change.path] = change.removed;
            // The open book, written over by a host and now in place: it is opened again from
            // its new file, at the same place, once the library has it.
            std::string replaced = Ninep::replaced();
            bool reopen = false;
            for(auto &[path, gone] : removed)
            {
                struct stat st;
                if(gone || stat(path.c_str(), &st) != 0) bookHandler->removeBook(path);
                else
                {
                    bookHandler->addBook(path);
                    if(path == replaced) reopen = true;
                }
            }
            libraryChanges.clear();
            bookHandler->organize();
            menuHandler->layoutLibraryMenu();
            if(menuHandler->restoreLibraryPlace(place) && device.state==Device::State::Menu) menuHandler->drawMenu();
            if(reopen)
            {
                Book *book = bookHandler->findBookByPath(replaced);
                bool reading = device.state==Device::State::Reading && reader->book && reader->book->path == replaced;
                ESP_LOGI(TAG, "The open book was replaced: %s%s", replaced.c_str(), reading ? ", opening it again" : "");
                if(reading && book)
                {
                    device.saveAppState();
                    menuHandler->openBook(book);   // the old file is let go here
                }
                Ninep::replacedDone();
            }
            if(WebServer::running()) WebServer::publishLibrary(menuHandler->libraryJson());
            if(Calibre::running()) menuHandler->publishCardToCalibre();
            readyOwed = true;
        }
        if(fetchRequest[0])
        {
            std::string url = fetchRequest;
            fetchRequest[0] = 0;
            bool connected = Wifi::connected();
            if(Wifi::join() != Wifi::Result::Connected) ESP_LOGI(TAG, "fetch: not connected");
            else
            {
                size_t internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL), lowest = internal;
                int64_t start = esp_timer_get_time();
                std::string head;
                Http::Response response = Http::get(url, [&](const char *data, size_t length) {
                    if(head.size() < 200) head.append(data, std::min(length, 200 - head.size()));
                    lowest = std::min(lowest, heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
                    return true;
                });
                ESP_LOGI(TAG, "fetch: %d %s, %lld bytes in %lld ms, internal RAM %u free before, %u at least during",
                         response.status, response.type.c_str(), (long long)response.received,
                         (long long)(esp_timer_get_time() - start) / 1000, (unsigned)internal, (unsigned)lowest);
                ESP_LOGI(TAG, "fetch: %s", head.c_str());
            }
            if(!connected) Wifi::stop();
            readyOwed = true;
        }
        if(wifiScanRequested)
        {
            wifiScanRequested = false;
            bool connected = Wifi::connected();
            auto networks = Wifi::scan();
            for(const auto &network : networks)
                ESP_LOGI(TAG, "wifi: %4d dBm  channel %2d  %s%s", network.rssi, network.channel,
                         network.ssid.empty() ? "(hidden)" : network.ssid.c_str(), network.open ? "  (open)" : "");
            ESP_LOGI(TAG, "wifi scan: %u networks", (unsigned)networks.size());
            if(!connected) Wifi::stop();
            readyOwed = true;
        }

        // The panels are powered down once an update's hold has passed without another.
        if (esp_timer_get_time() - renderer->epd.DisplayPowerTimer > renderer->epd.holdUs() && renderer->epd.displaysPoweredOn &&
            !renderer->epd.updating() && !anyButtonDown)
        {
            ESP_LOGI(TAG, "Powering down still active displays...");
            renderer->epd.SleepBoth(); //turn both displays off
            continue; //and go back to sleep
        }

        int64_t now = esp_timer_get_time();
        // A tap of the power button enters standby, as a phone's or e-reader's does; held
        // 3 s, it powers off.
        static bool tapStandby = false, standbyDrawn = false;
        if(gpio_get_level(GPIO_NUM_42))
        {
            // The standby screen at once, as the button goes down; let go while the LED
            // flashes and the device goes to sleep, hold on until it goes dark and the
            // power-off screen replaces it, and the device turns off.
            startHold(now);
            if(device.reader->book && device.state==Device::State::Reading)
            {
                device.bookHandler->saveBook(device.reader->book);
            }
            if(device.state==Device::State::Notes) NoteEditor::instance().save();
            device.displayOffScreen(N_("Standby"));
            if(finishHold())
            {
                renderer->deepSleep();
                Device::shutdown();
            }
            tapStandby = standbyDrawn = true;
        }
        



       
        if(gpio_get_level(GPIO_NUM_16) && !gpio_get_level(USB_POWER_TRIGGER) && device.usb_state==Device::usbState::Unconnected) //check if we wake because of a usb cable being plugged in
        {
            // USB power that came while the chip was in light sleep, its USB controller's
            // clock stopped, goes unseen by the controller, which stays off the bus: dropping
            // and restoring the soft disconnect has it look at VBUS again, now awake. (Plugged
            // in while awake, it connected by itself.)
            if(!tud_connected()) {
                tud_disconnect();
                vTaskDelay(pdMS_TO_TICKS(20));
                tud_connect();
            }
            device.usb_state=Device::usbState::Charging;
            gpio_wakeup_disable(USB_POWER_TRIGGER);
            gpio_wakeup_enable(USB_POWER_TRIGGER,GPIO_INTR_HIGH_LEVEL);
            esp_sleep_enable_gpio_wakeup();
            usbMarkChanged = true;   // the status line's plug, below
            continue;
        }

        if(!gpio_get_level(GPIO_NUM_16) && device.usb_state!=Device::usbState::Unconnected) //check if the usb cable is now disconnected
        {
            device.usb_state=Device::usbState::Unconnected;
            gpio_wakeup_disable(USB_POWER_TRIGGER);
            gpio_wakeup_enable(USB_POWER_TRIGGER,GPIO_INTR_LOW_LEVEL);
            esp_sleep_enable_gpio_wakeup();
            if(device.state==Device::State::Reading)
            {
                renderer->drawBattery(reader->rightPageFrameBuffer,Device::getInstance().getBatteryPercentage());
                renderer->epd.DisplayPictureBoth(reader->leftPageFrameBuffer,reader->rightPageFrameBuffer);
            }
            else if(device.state==Device::State::Notes)
            {
                NoteEditor::instance().redraw();
            }
            else
            {
                menuHandler->drawMenu();
            }
        }

        // Bluetooth stops after the reader's chosen minutes without a key from a keyboard or
        // remote, connected or not, if they choose a time: it no longer keeps the chip from
        // light sleep (the link slows after a pause in typing), so by default it never stops.
        int idleMinutes = device.deviceSettings.bluetoothIdle;
        if(idleMinutes > 0 && Bluetooth::running() && esp_timer_get_time() - Bluetooth::lastKey() > (int64_t)idleMinutes * 60000000)
        {
            ESP_LOGI(TAG, "Bluetooth: stopping after %d minutes without a key", idleMinutes);
            Bluetooth::stop();
            // The Bluetooth menu, if shown, says so now: its poll came earlier in this pass,
            // and the loop may wait a minute before the next.
            if(device.state==Device::State::Menu) menuHandler->pollBluetooth();
        }
        // The status line's marks are redrawn as they change, except over a notice, which the
        // reader's or menu's right page would replace: the next drawing of the screen shows them.
        auto refreshStatusLine = [&]() {
            if(noticeShown || notificationHandler->onPanels()) return;
            if(device.state==Device::State::Reading) reader->refreshStatus();
            else if(device.state==Device::State::Menu) menuHandler->refreshStatus();
            else if(device.state==Device::State::Notes) NoteEditor::instance().redraw();
        };
        // The status line's Bluetooth mark shows while Bluetooth runs.
        static bool markBluetooth = false;
        if(Bluetooth::running() != markBluetooth)
        {
            markBluetooth = Bluetooth::running();
            refreshStatusLine();
        }
        // The status line's USB mark shows whether a computer is using the card; it is drawn
        // while charging, and as USB power comes (usbMarkChanged).
        static bool markInUse = false;
        bool inUse = Ninep::inUse() || Mtp::inUse();
        if(usbMarkChanged || (device.usb_state==Device::usbState::Charging && inUse != markInUse))
        {
            usbMarkChanged = false;
            markInUse = inUse;
            refreshStatusLine();
        }
        // A computer mounting the card gives its time and time zone.
        {
            time_t seconds;
            std::string zone;
            if(Ninep::takeClock(seconds, zone))
            {
                Wifi::setClockFromComputer(seconds, zone);
                refreshStatusLine();
            }
        }

        if(consoleRefreshRequested)
        {
            ESP_LOGI(TAG, "refresh library: restarting");
            device.saveAppState();
            device.bookHandler->refreshAtRestart();
            tud_disconnect();   // so the host sees the device go
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_restart();
        }

        if (stripeTestRequested) {
            stripeTestRequested = false;
            noticeShown = true;   // a test page, as a notice
            drawStripeTest(renderer, reader->leftPageFrameBuffer, 0, 3);
            drawStripeTest(renderer, reader->rightPageFrameBuffer, 1, 2);
            renderer->epd.forceRefresh();
            renderer->epd.DisplayPictureBoth(reader->leftPageFrameBuffer, reader->rightPageFrameBuffer);
            printf("stripetest: shown\n");
        }
        if (grayTestRequested) {
            grayTestRequested = false;
            noticeShown = true;   // a test page, as a notice
            drawGrayTest(renderer, reader->leftPageFrameBuffer, 1, "Light gray", grayTestPercents);
            drawGrayTest(renderer, reader->rightPageFrameBuffer, 2, "Dark gray", grayTestPercents + 10);
            if (grayTestTurn) {
                // White first, with a full update, then the test as a turn: the grays as a
                // turn draws them, from white.
                static unsigned char *white = nullptr;
                if (!white) white = (unsigned char *)heap_caps_calloc(1, FRAME_BYTES, MALLOC_CAP_SPIRAM);
                if (white) {
                    renderer->epd.forceRefresh();
                    renderer->epd.DisplayPictureBoth(white, white);
                }
                renderer->epd.DisplayPicture(true, reader->leftPageFrameBuffer);
                renderer->epd.DisplayPicture(false, reader->rightPageFrameBuffer);
            } else {
                renderer->epd.forceRefresh();
                renderer->epd.DisplayPictureBoth(reader->leftPageFrameBuffer, reader->rightPageFrameBuffer);
            }
            printf("graytest: shown\n");
        }
        if (reopenRequested) {
            reopenRequested = false;
            noticeShown = false;
            if (device.state == Device::State::Reading && reader->book) reader->openPage();
            else if (device.state == Device::State::Menu) menuHandler->drawMenu();
            else if (device.state == Device::State::Notes) NoteEditor::instance().redraw();
            printf("reopen: done\n");
        }
        if (panelSaveRequested) {
            panelSaveRequested = false;
            device.saveSettings();
        }
        if (grayRedrawRequested) {
            grayRedrawRequested = false;
            // Copies of what is shown, as the reader may draw into the buffers it sent.
            static unsigned char *redraw[2] = {nullptr, nullptr};
            Epd &epd = renderer->epd;
            for (int side = 0; side < 2; side++)
                if (!redraw[side]) redraw[side] = (unsigned char *)heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_SPIRAM);
            if (redraw[0] && redraw[1] && epd.grayFrame(true) && epd.grayFrame(false)) {
                memcpy(redraw[1], epd.grayFrame(true), FRAME_BYTES);
                memcpy(redraw[0], epd.grayFrame(false), FRAME_BYTES);
                const unsigned char *left = epd.lastLeftBuffer, *right = epd.lastRightBuffer;
                epd.forceRefresh();
                epd.DisplayPictureBoth(redraw[1], redraw[0]);
                epd.lastLeftBuffer = left;
                epd.lastRightBuffer = right;
            }
            printf("gray redraw: done\n");
        }

        //check if we wake because we need to enter deep sleep
        now = esp_timer_get_time();
        // The idle time counts from the last press (a button's, the console's, or a remote's),
        // a key typed, or a computer's last request, not from the last pass of the loop, which
        // anything may wake.
        static uint32_t pressCounted = 0;
        if(device.pressesTaken != pressCounted)
        {
            pressCounted = device.pressesTaken;
            last_interaction_time = now;
        }
        if (debugStandbyRequested || tapStandby || consoleStandbyRequested ||
            (device.deviceSettings.standbyTimeout > 0 && now - last_interaction_time > device.deviceSettings.standbyTimeout*60000000LL)) {
            ESP_LOGI(TAG, "Entering standby: %s", tapStandby ? "the power button" : consoleStandbyRequested ? "the console" : "inactivity");
            consoleStandbyRequested = false;
            if(!standbyDrawn)   // the power button drew it already
            {
                if(device.reader->book && device.state==Device::State::Reading)
                {
                    device.bookHandler->saveBook(device.reader->book);
                }
                if(device.state==Device::State::Notes) NoteEditor::instance().save();
                device.displayOffScreen(N_("Standby"));
            }
            // The power button also pulls the wake line low, and it rises later than the
            // button reads released; asleep while it is low, the device would wake at once.
            if(tapStandby && !gpio_get_level(GPIO_NUM_16))
            {
                int64_t released = esp_timer_get_time();
                while(!gpio_get_level(USB_POWER_TRIGGER) && esp_timer_get_time() - released < 2000000)
                    vTaskDelay(pdMS_TO_TICKS(10));
            }
            menuHandler->stopWebTransfer();
            menuHandler->stopCalibre();
            Wifi::stop();
            // Light sleep with Bluetooth running hung the chip (ISSUES.md), so it stops for
            // standby, and starts again on resuming if it ran.
            bool bluetoothRan = Bluetooth::running();
            if(bluetoothRan) Bluetooth::stop();
            renderer->deepSleep();
            // On USB power the wake line is held low, so deep sleep would wake at once, and the
            // power button's own line cannot wake the chip (GPIO42 is no RTC pin); light
            // standby waits there awake instead.
            if(!debugStandbyRequested && lightStandby(renderer))
            {
                ESP_LOGI(TAG, "Standby: resumed");
                device.rearmButtons();   // standby set the buttons' wakeups
                tapStandby = standbyDrawn = false;
                device.clearButtonLatches();
                if(device.state==Device::State::Reading && reader->book) reader->openPage();
                else if(device.state==Device::State::Menu) menuHandler->drawMenu();
                else if(device.state==Device::State::Notes) NoteEditor::instance().redraw();
                else esp_restart();   // the built-in manual's reader keeps no way to redraw
                if(bluetoothRan) Bluetooth::start();
                // As after any press: the main loop's wakeups, and the idle time from now.
                if(!gpio_get_level(GPIO_NUM_16)) gpio_wakeup_enable(USB_POWER_TRIGGER, GPIO_INTR_LOW_LEVEL);
                esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
                if(device.deviceSettings.standbyTimeout > 0)
                    esp_sleep_enable_timer_wakeup(device.deviceSettings.standbyTimeout*60000000 + 100000);
                last_interaction_time = esp_timer_get_time();
                readyOwed = true;   // the console's "ready" once the redraw is shown
                continue;
            }
            esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL); //and now we enter deep sleep
            configure_buttons_deep_sleep();
            if(device.deviceSettings.standbyShutdown!=0)
            {
                esp_sleep_enable_timer_wakeup((uint64_t)device.deviceSettings.standbyShutdown *    24ULL * 60ULL * 60ULL * 1000000ULL);
                //esp_sleep_enable_timer_wakeup(120 * 1000000ULL);
            }
            if(debugStandbyRequested)
            {
                debugStandbyMagic = DEBUG_STANDBY_MAGIC;
                esp_sleep_enable_timer_wakeup(3 * 1000000ULL);
            }
            esp_deep_sleep_start();
        }

        // The actions below change what is shown and owe its drawing, which waits until no
        // press waits (the top of the loop); the guard ends it however the pass ends.
        struct DeferDraws {
            DeferDraws() { Device::getInstance().deferDraws = true; }
            ~DeferDraws() { Device::getInstance().deferDraws = false; }
        };
        {
        DeferDraws deferring;
        //Now, we check if the buttons are pressed, and act depending on the current state:
        latchesTaken = true;   // from here on, every latched press is acted on (or taken unanswered)
        bool memoryNotice = device.memoryNoticeShown; // which takes the whole pass, as before
        if(device.dispatchPresses()) last_interaction_time = esp_timer_get_time();
        if(memoryNotice) continue;
        }
    //check if we have entered file transfer mode
    if(device.state == Device::State::USB_FileTransfer) {
        if(device.reader->book)
        {
            device.bookHandler->saveBook(device.reader->book);
        }
        // When file transfer is entered from the menu before a cable is connected, ask for
        // one, leaving the console and the card as they are until it arrives. Page Right, or
        // ten minutes without one, returns to the menu as it was, without restarting.
        bool cabled = gpio_get_level(GPIO_NUM_16);
        if(!cabled) {
            device.notificationHandler->drawFileTransferNotification(false);
            int64_t waitingSince = esp_timer_get_time();
            while(!(cabled = gpio_get_level(GPIO_NUM_16))) {
                if(device.takeQueuedPress(PAGE_RIGHT_BUTTON) || esp_timer_get_time() - waitingSince > 10LL * 60 * 1000000) break;
                vTaskDelay(10);
            }
            if(!cabled) {
                while(device.buttonStates[PAGE_RIGHT_BUTTON]) vTaskDelay(10); // until Exit is let go
                device.clearButtonLatches();
                device.state = Device::State::Menu;
                device.usb_state = Device::usbState::Unconnected;
                last_interaction_time = esp_timer_get_time();
                renderer->epd.forceRefresh();
                menuHandler->drawMenu();
                continue;
            }
        }
        device.bookHandler->invalidateIndex(); // the computer may change the book data
        BookFontCache::closeFiles();
        menuHandler->stopWebTransfer(); // the computer takes the card
        menuHandler->stopCalibre();
        device.notificationHandler->drawFileTransferNotification(true);
        renderer->epd.waitForRefresh();

        //stop usb cdc and unmount sd card
        esp_timer_start_once(transferDeadline, TRANSFER_DEADLINE_US);
        setTransferStep(1);
        tinyusb_console_deinit(TINYUSB_CDC_ACM_0);
        setTransferStep(2);
        tinyusb_cdcacm_deinit(TINYUSB_CDC_ACM_0);
        setTransferStep(3);
        tinyusb_driver_uninstall();
        setTransferStep(4);
        delete(sd);
        vTaskDelay(10);

        ESP_LOGI(TAG, "USB Mass Storage mode");
        setTransferStep(5);
        if (usb_msc_sdmmc_start(GPIO_NUM_41, GPIO_NUM_40, GPIO_NUM_39, 1) == ESP_OK) {
            esp_timer_stop(transferDeadline);
            setTransferStep(6);

            // Wait until the host ejects the card, or the cable is unplugged.
            while(gpio_get_level(GPIO_NUM_16) && usb_msc_in_use_by_host()) {
                vTaskDelay(10);
            }

            ESP_LOGI(TAG, "USB disconnected, stopping MSC...");
            esp_timer_start_once(transferDeadline, TRANSFER_DEADLINE_US);
            setTransferStep(7);
            usb_msc_stop();  // stop MSC

            
        } else {
            ESP_LOGE(TAG, "USB MSC failed to start");
        }

    //     vTaskDelay(10);
    //     //remount the sd card
    //     sd = new SDCard("/sdcard", GPIO_NUM_41, GPIO_NUM_40, GPIO_NUM_39);

    //     //restart usb cdc:
    //     tinyusb_config_t tusb_cfg = TINYUSB_DEFAULT_CONFIG();
    //     static const char* s_string_desc[] = {
    //     (const char[]){0x09, 0x04}, // 0: English (0x0409)
    //     "Diptyx",                // 1: Manufacturer
    //     "Diptyx E-reader",         // 2: Product
    //     "123456",                   // 3: Serial
    //     "SD Card",                  
    //     };
    // tusb_cfg.descriptor.string              = s_string_desc;
    // tusb_cfg.descriptor.string_count        = sizeof(s_string_desc) / sizeof(s_string_desc[0]);
    //     ESP_ERROR_CHECK(tinyusb_driver_install(&tusb_cfg));
    //     tinyusb_config_cdcacm_t acm_cfg = {
    //         .cdc_port = TINYUSB_CDC_ACM_0,
    //     };
    //     ESP_ERROR_CHECK(tinyusb_cdcacm_init(&acm_cfg));
    //     ESP_ERROR_CHECK(tinyusb_console_init(TINYUSB_CDC_ACM_0));

        esp_timer_stop(transferDeadline);
        transferStep = 0;
        esp_restart(); //restart the device to init everything properly
    }


    }
    // A press whose action threw is taken, so it is not tried again and again.
    catch (const std::bad_alloc &) { latchesTaken = true; recoverFromShortage("out of memory"); }
    catch (const std::exception &e) { latchesTaken = true; recoverFromShortage(e.what()); }

    vTaskDelete(NULL);  
}

// Draw the notice the reboot task asked for, from the task that drives the panels.
static void serveRebootNotice()
{
    if(!rebootNoticeRequested) return;
    rebootNoticeRequested = false;
    Device &device = Device::getInstance();
    // The last image until the device starts again, perhaps minutes later, as firmware is
    // installed: it takes the full update owed by the interface's partial ones, as the
    // splash notices do, rather than leave the menus' ghosts under it all that while.
    Epd &epd = device.renderer->epd;
    bool owed = epd.idleRefreshPending;
    if(owed) epd.idleFullRefresh = true;
    device.notificationHandler->drawNotification(rebootNotices[rebootNotice].text);
    epd.idleFullRefresh = false;
    if(owed) epd.idleRefreshPending = false;
    device.renderer->epd.waitForRefresh();
    ESP_LOGI(TAG, "reboot notice: %s", rebootNotices[rebootNotice].name);
    rebootNoticeShown = true;
}

// Reboot into the ROM bootloader when the host sets 1200 baud (the Arduino "1200 bps
// touch"), so new firmware can be flashed without holding the joystick while plugging in.
// A notice the host named is drawn first, if the main loop or the boot question draws it
// within a few seconds; the reboot does not wait longer, so a busy or wedged firmware is
// still reached.
// Enters the ROM bootloader, with the blue LED held lit so the reader can tell it waits for
// a computer (the ROM leaves held pins alone; app_main releases the hold). usbStarted says
// whether TinyUSB has the bus, which must be left first. The ROM bootloader keeps the board
// powered even unplugged: in download mode it routes the USB controller's external PHY
// signals to their default pins, and GPIO38, the power latch, becomes USB_EXTPHY_VMO,
// whatever the firmware set or held there; only the button's 10 s cutoff ends it.
[[noreturn]] static void enterRomBootloader(bool usbStarted)
{
    gpio_hold_dis(GPIO_NUM_48);
    gpio_set_level(GPIO_NUM_48, 1);
    gpio_set_direction(GPIO_NUM_48, GPIO_MODE_OUTPUT);
    gpio_hold_en(GPIO_NUM_48);
    // Leave the bus first, so the host sees the firmware's device go: handed straight to the
    // USB-Serial/JTAG controller, the pull-up never drops, and the host keeps talking to a
    // device that is gone without ever finding the ROM bootloader's.
    if (usbStarted) {
        tud_disconnect();
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    // Hand the USB PHY back to the USB-Serial/JTAG controller, which the ROM bootloader uses.
    CLEAR_PERI_REG_MASK(RTC_CNTL_USB_CONF_REG, RTC_CNTL_SW_HW_USB_PHY_SEL | RTC_CNTL_SW_USB_PHY_SEL | RTC_CNTL_USB_PAD_ENABLE);
    // Startup disabled the USB-Serial/JTAG pad and clock, since no console uses it, and only
    // a power-on reset restores them. Enabling the clock and resetting the controller's
    // registers re-enables the pad so the ROM can enumerate.
    PERIPH_RCC_ATOMIC() {
        usb_serial_jtag_ll_enable_bus_clock(true);
        usb_serial_jtag_ll_reset_register();
    }
    REG_WRITE(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);
    // esp_restart() resets only the CPUs, leaving the OTG controller as TinyUSB configured
    // it. A system reset clears the controller but keeps the RTC registers set above.
    esp_rom_software_reset_system();
    while (true) {}
}

static void rebootToBootloaderBody(void *param);
// A task, so nothing may be thrown back into FreeRTOS, nor may it return.
static void rebootToBootloader(void *param) noexcept
{
    Memory::guarded("rebootToBootloader", [&] { rebootToBootloaderBody(param); });
    vTaskDelete(nullptr);   // a task may not return, even when its work threw
}

static void rebootToBootloaderBody(void *param)
{
    vTaskDelay(pdMS_TO_TICKS(100)); // let TinyUSB finish the host's control transfer
    if(rebootNotice >= 0)
    {
        rebootNoticeShown = false;
        rebootNoticeRequested = true;
        for(int i = 0; i < 40 && !rebootNoticeShown; i++) vTaskDelay(pdMS_TO_TICKS(100));
    }
    enterRomBootloader(true);
}

static void printSdDiagnosticsBody(void *param);
// A task, so nothing may be thrown back into FreeRTOS, nor may it return.
static void printSdDiagnostics(void *param) noexcept
{
    Memory::guarded("printSdDiagnostics", [&] { printSdDiagnosticsBody(param); });
    vTaskDelete(nullptr);   // a task may not return, even when its work threw
}

static void printSdDiagnosticsBody(void *param)
{
    sdDiagPrint();
    vTaskDelete(NULL);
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
        }
        char *text = cJSON_PrintUnformatted(root);
        json = text ? text : "{}";
        cJSON_free(text);
        cJSON_Delete(root);
    }
    else if(device.state == Device::State::Notes) json = NoteEditor::instance().screenJson();
    else json = device.state == Device::State::USB_FileTransfer ? "{\"mode\":\"transfer\"}" : "{\"mode\":\"manual\"}";
    printf("screen: %s\n", json.c_str());
}

static void printEarlyScreenBody(void *param);
// A task, so nothing may be thrown back into FreeRTOS, nor may it return.
static void printEarlyScreen(void *param) noexcept
{
    Memory::guarded("printEarlyScreen", [&] { printEarlyScreenBody(param); });
    vTaskDelete(nullptr);   // a task may not return, even when its work threw
}

static void printEarlyScreenBody(void *param)
{
    printf("screen: {\"mode\":\"starting\"}\n");
    vTaskDelete(NULL);
}

// When app_main started, in microseconds of the RTC counter, which counts from power-on
// ("status" reports it as boot=): how long startup takes to reach the app.
static uint64_t appMainAt;

// Answer "status" with one line a host can read: whether the main loop runs, the state, the
// USB state, the web server and
// calibre's connection, and the firmware's version. It is answered outside the main loop, so
// a host learns why the main loop does not answer other commands.
static void printStatusBody(void *param);
// A task, so nothing may be thrown back into FreeRTOS, nor may it return.
static void printStatus(void *param) noexcept
{
    Memory::guarded("printStatus", [&] { printStatusBody(param); });
    vTaskDelete(nullptr);   // a task may not return, even when its work threw
}

static void printStatusBody(void *param)
{
    Device &device = Device::getInstance();
    static const char *const states[] = {"reading", "menu", "transfer", "manual", "notes"};
    static const char *const usb[] = {"none", "charging", "transfer"};
    // Why the device last started (a test after the fact catches a crash it did not see) and
    // how many boots in a row followed a crash (the crash guard's count).
    static const char *const resets[] = {"unknown", "poweron", "ext", "sw", "panic", "int_wdt", "task_wdt",
                                         "wdt", "deepsleep", "brownout", "sdio", "usb", "jtag", "efuse",
                                         "pwr_glitch", "cpu_lockup"};
    int reason = (int)esp_reset_reason();
    // The step's spaces as hyphens, so the field is one word.
    char step[32];
    snprintf(step, sizeof step, "%s", startupStep);
    for (char *c = step; *c; c++) if (*c == ' ') *c = '-';
    printf("status: phase=%s state=%s usb=%s web=%s calibre=%s clock=%s reset=%s crashes=%u boot=%u startup=%s:%u version=%s\n",
           mainLoopRunning ? "running" : "starting", states[(int)device.state], usb[(int)device.usb_state],
           WebServer::running() ? "on" : "off", Calibre::running() ? "on" : "off",
           Wifi::clockKnown() ? "known" : "unknown",
           reason >= 0 && reason < (int)(sizeof resets / sizeof resets[0]) ? resets[reason] : "other",
           (unsigned)crashBoots, (unsigned)(appMainAt / 1000), step, (unsigned)startupCount, esp_app_get_description()->version);
    int64_t up = esp_timer_get_time();
    // The battery as last read (the status line reads it as it is drawn): last of all, and
    // last on battery power, for drain away from USB.
    if (device.lastVoltsAt)
        printf("battery: %.3f V %lld s ago; on battery %.3f V %lld s ago\n", device.lastVolts, (long long)((up - device.lastVoltsAt) / 1000000),
               device.lastBatteryVolts, device.lastBatteryVoltsAt ? (long long)((up - device.lastBatteryVoltsAt) / 1000000) : -1LL);
    printf("sleep: other wakes' causes %08x\n", (unsigned)sleepRecord.otherCauses);
    printf("sleep: up %lld s, asleep %lld ms (%d%%), %u light sleeps (woken by timer %u, gpio %u, other %u, "
           "%u tries that did not sleep; pins at the last gpio wake %08x %08x), "
           "passes kept awake by usb %u, repeat %u, wifi %u, paginating %u, input %u\n",
           (long long)(up / 1000000), (long long)(sleepRecord.asleepUs / 1000),
           up > 0 ? (int)(100 * sleepRecord.asleepUs / up) : 0, (unsigned)sleepRecord.taken,
           (unsigned)sleepRecord.byTimer, (unsigned)sleepRecord.byGpio, (unsigned)sleepRecord.byOther,
           (unsigned)sleepRecord.rejected, (unsigned)sleepRecord.gpioIn, (unsigned)sleepRecord.gpioIn1,
           (unsigned)sleepRecord.keptByUsb, (unsigned)sleepRecord.keptByRepeat, (unsigned)sleepRecord.keptByWifi,
           (unsigned)sleepRecord.keptByPaginating, (unsigned)sleepRecord.keptByInput);
    Ninep::printStats();
    Bluetooth::printHistory();
    // The power-management locks now held, and by whom, to see what keeps the chip awake.
    esp_pm_dump_locks(stdout);
    // Every esp_timer and when it is next due (with CONFIG_ESP_TIMER_PROFILING, how often each
    // has run, and with CONFIG_PM_PROFILING above, the time in each mode and lock).
    esp_timer_dump(stdout);
    // The pins armed to wake the chip from light sleep, with the level each waits for (4 low,
    // 5 high), and the interrupt status at the last wake by a pin.
    printf("wake pins:");
    for (int pin = 0; pin < GPIO_PIN_COUNT; pin++) {
        if (!GPIO_IS_VALID_GPIO(pin)) continue;
        uint32_t reg = REG_READ(GPIO_PIN0_REG + 4 * pin);
        if (reg & GPIO_PIN0_WAKEUP_ENABLE_M)
            printf(" %d:%u%s", pin, (unsigned)((reg & GPIO_PIN0_INT_TYPE_M) >> GPIO_PIN0_INT_TYPE_S), gpio_get_level((gpio_num_t)pin) ? "^" : "_");
    }
    printf("; status at the last gpio wake %08x %08x\n", (unsigned)sleepRecord.gpioStatus, (unsigned)sleepRecord.gpioStatus1);
    // Internal RAM, which Wi-Fi needs about 50 KB of (its receive buffers DMA-capable), and
    // the lowest it has been since boot
    printf("memory: internal %u free, largest %u, DMA largest %u, lowest %u; PSRAM %u free, largest %u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    // How close each task has come to its stack's end, to size stacks, which are internal RAM
    printf("stacks: least free");
    static const char *const tasks[] = {"main_task", "9p", "9p-card", "input", "TinyUSB", "esp_timer", "Tmr Svc",
                                        "IDLE0", "IDLE1", "nimble_host", "btController", "wifi", "tiT", "httpd"};
    for (const char *name : tasks)
        if (TaskHandle_t task = xTaskGetHandle(name))
            printf(" %s %u", name, (unsigned)uxTaskGetStackHighWaterMark(task));
    printf("\n");
    if (Device::getInstance().renderer && Device::getInstance().renderer->fontHandler.indexTimings[0])
        printf("fonts: %s\n", Device::getInstance().renderer->fontHandler.indexTimings);
    if (Device::getInstance().bookHandler && Device::getInstance().bookHandler->listTimings[0])
        printf("library: %s; %s\n", Device::getInstance().bookHandler->listTimings, Device::getInstance().bookHandler->indexTimings);
    printf("startup memory:");
    for (int i = 0; i < memoryStepCount; i++) printf(" %s %u/%u@%ums%s", memorySteps[i].where, memorySteps[i].free, memorySteps[i].largest, memorySteps[i].ms, i + 1 < memoryStepCount ? "," : "");
    printf("\n");
    vTaskDelete(NULL);
}
// Handle lines the host sends on the console port. "press NAME" queues a press, with NAME
// one of pageleft, pageright, up, down, left, right, and middle (the joystick's center).
// "show NAME" asks the main loop for a notice, "chapter N" for a chapter of the book, "open
// PATH" for a book by its path on the card, "library" for the books' paths, titles, and
// authors, one line each, and
// "wifi scan" for a list of the networks in range ("wifi examples on" shows example networks
// in the menus instead, for pictures of them). "panels off" stops driving the panels,
// so tests run without waiting for them, and "panels on" drives them again. "card write
// PATH TEXT", "card mkdir PATH", and "card rm PATH" change the card from this task (PATH
// below /sdcard), as the firmware's own changes are, for tests of what a computer using the
// card is told (MTP's events); each answers "card: ok" or "card: error MESSAGE". "card check"
// checks the card's allocation (cardCheck.h), freeing lost clusters, and "card check -n" only
// reports them: a "card check: problem PATH: WHAT" line for each problem found, then one
// "card check: files=N ... ms=N" line, or "card check: error WHY".

// Heap debugging from the console. "heap map" lays out PSRAM as runs of used blocks and
// the free gaps of 16 KB or more between them, which is what decides the largest block a
// picture or font can have. With heap tracing configured (CONFIG_HEAP_TRACING_STANDALONE,
// off in release builds), "heap start" begins a leak trace and "heap dump" lists the PSRAM
// allocations made since that are still held, each with its callers' addresses (decode
// them with addr2line against the ELF).
#ifdef CONFIG_HEAP_TRACING
static const size_t HEAP_TRACE_RECORDS = 3000;
static heap_trace_record_t *heapTraceRecords;
#endif

// The walk holds the heap's lock, so it only records; printing (which may allocate) waits
struct HeapRun { intptr_t start, end; size_t blocks, bytes; bool free; };
// In PSRAM, and only while the map is made: static, it took 12 KB of internal RAM for good
static const size_t HEAP_RUNS = 600;
static HeapRun *heapRuns;
static size_t heapRunCount;

static bool heapMapBlock(walker_heap_into_t heap, walker_block_info_t block, void *data)
{
    intptr_t at = (intptr_t)block.ptr;
    bool gap = !block.used && block.size >= 16384;
    HeapRun *run = heapRunCount ? &heapRuns[heapRunCount - 1] : nullptr;
    if(gap || !run || run->free)
    {
        if(heapRunCount == HEAP_RUNS) return false;
        run = &heapRuns[heapRunCount++];
        *run = {at, at, 0, 0, gap};
    }
    run->end = at + block.size;
    run->blocks++;
    if(block.used || gap) run->bytes += block.size;
    return true;
}

static void heapCommandBody(void *param);
// A task, so nothing may be thrown back into FreeRTOS, nor may it return.
static void heapCommand(void *param) noexcept
{
    Memory::guarded("heapCommand", [&] { heapCommandBody(param); });
    vTaskDelete(nullptr);   // a task may not return, even when its work threw
}

static void heapCommandBody(void *param)
{
    const char *what = (const char *)param;
    if(strcmp(what, "map") == 0)
    {
        // Allocated before the walk, which may not allocate
        heapRuns = (HeapRun *)heap_caps_malloc(HEAP_RUNS * sizeof *heapRuns, MALLOC_CAP_SPIRAM);
        heapRunCount = 0;
        if(heapRuns) heap_caps_walk(MALLOC_CAP_SPIRAM, heapMapBlock, nullptr);
        for(size_t i = 0; i < heapRunCount; i++)
            printf("heap map: %s %08x-%08x %u blocks %u bytes\n", heapRuns[i].free ? "free" : "used",
                   (unsigned)heapRuns[i].start, (unsigned)heapRuns[i].end, (unsigned)heapRuns[i].blocks, (unsigned)heapRuns[i].bytes);
        printf("heap map: end, %u free, largest %u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
        heap_caps_free(heapRuns);
        heapRuns = nullptr;
    }
#ifdef CONFIG_HEAP_TASK_TRACKING
    else if(strcmp(what, "tasks") == 0)
    {
        // Each task's allocations, internal and PSRAM, to find what holds internal RAM. A task
        // that has ended is named by its handle, as looking up its name would be unsafe.
        static heap_task_totals_t totals[40];
        size_t count = 0;
        heap_task_info_params_t params = {};
        params.caps[0] = MALLOC_CAP_INTERNAL; params.mask[0] = MALLOC_CAP_INTERNAL;
        params.caps[1] = MALLOC_CAP_SPIRAM; params.mask[1] = MALLOC_CAP_SPIRAM;
        params.totals = totals;
        params.num_totals = &count;
        params.max_totals = sizeof totals / sizeof totals[0];
        heap_caps_get_per_task_info(&params);
#if configUSE_TRACE_FACILITY
        static TaskStatus_t live[40];
        UBaseType_t running = uxTaskGetSystemState(live, sizeof live / sizeof live[0], nullptr);
#else
        // Without FreeRTOS's trace facility, the live tasks cannot be listed; all are handles
        struct { TaskHandle_t xHandle; const char *pcTaskName; } *live = nullptr;
        UBaseType_t running = 0;
#endif
        for(size_t i = 0; i < count; i++)
        {
            const char *name = totals[i].task ? nullptr : "(before the scheduler)";
            for(UBaseType_t t = 0; t < running && !name; t++)
                if(live[t].xHandle == totals[i].task) name = live[t].pcTaskName;
            char ended[24];
            if(!name) { snprintf(ended, sizeof ended, "(ended %p)", totals[i].task); name = ended; }
            printf("heap: task %-16s internal %6u in %4u blocks, PSRAM %8u in %5u\n", name,
                   (unsigned)totals[i].size[0], (unsigned)totals[i].count[0], (unsigned)totals[i].size[1], (unsigned)totals[i].count[1]);
        }
        printf("heap: tasks end, internal %u free, largest %u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    }
#endif
#ifdef CONFIG_HEAP_TRACING
    else if(strcmp(what, "start") == 0)
    {
        heap_trace_start(HEAP_TRACE_LEAKS);
        printf("heap: tracing leaks\n");
    }
    else if(strcmp(what, "dump") == 0)
    {
        // heap_trace_dump() prints through the ROM's UART, which goes nowhere here
        heap_trace_stop();
        size_t count = heap_trace_get_count();
        for(size_t i = 0; i < count; i++)
        {
            heap_trace_record_t r;
            if(heap_trace_get(i, &r) != ESP_OK || !r.address || r.freed || !esp_ptr_external_ram(r.address)) continue;
            printf("heap trace: %08x %u", (unsigned)(intptr_t)r.address, (unsigned)r.size);
            for(int d = 0; d < CONFIG_HEAP_TRACING_STACK_DEPTH && r.alloced_by[d]; d++)
                printf(" %08x", (unsigned)(intptr_t)r.alloced_by[d]);
            printf("\n");
        }
        heap_trace_resume();
        printf("heap: dump end, %u records\n", (unsigned)count);
    }
#endif
    else printf("heap: unknown command %s\n", what);
    vTaskDelete(NULL);
}

static void cdcReceivedBody(int itf, cdcacm_event_t *event);
// Called from C, so nothing may be thrown back into it.
static void cdcReceived(int itf, cdcacm_event_t *event) noexcept
{
    Memory::guarded("cdcReceived", [&] { cdcReceivedBody(itf, event); });
}

static void cdcReceivedBody(int itf, cdcacm_event_t *event)
{
    static char line[288]; // room for "fetch " and a long address
    static size_t length = 0;
    uint8_t data[64];
    size_t received = 0;
    static const struct { const char *name; gpio_num_t pin; } buttons[] = {
        {"pageleft", PAGE_LEFT_BUTTON}, {"pageright", PAGE_RIGHT_BUTTON}, {"up", ARROW_UP_BUTTON},
        {"down", ARROW_DOWN_BUTTON}, {"left", ARROW_LEFT_BUTTON}, {"right", ARROW_RIGHT_BUTTON},
        {"middle", MIDDLE_BUTTON},
    };
    // Read until the FIFO is empty. The callback comes once a transfer, however many bytes it
    // carries, and TinyUSB takes the next transfer only when the FIFO has room for a whole
    // endpoint buffer, as large as the FIFO itself, so a byte left behind stops the console
    // taking input for good.
    while(tinyusb_cdcacm_read((tinyusb_cdcacm_itf_t)itf, data, sizeof data, &received) == ESP_OK && received > 0)
    {
        for(size_t i = 0; i < received; i++)
        {
            char c = data[i];
            if(c != '\n' && c != '\r')
            {
                if(length < sizeof line - 1) line[length++] = c;
                continue;
            }
            line[length] = 0;
            length = 0;
            if(line[0]) consoleLineAt = esp_timer_get_time();
            if(strncmp(line, "open ", 5) == 0)
            {
                strlcpy(openRequest, line + 5, sizeof openRequest);
                openRequested = true;
                Device::getInstance().consoleAsked = true;
                continue;
            }
            if(strcmp(line, "library") == 0)
            {
                libraryRequested = true;
                Device::getInstance().consoleAsked = true;
                continue;
            }
            if(strncmp(line, "chapter ", 8) == 0)
            {
                chapterRequested = atoi(line + 8);
                continue;
            }
            // Answered at once, from here, to show the console is listening (the first line a
            // host sends after connecting is sometimes lost)
            if(strncmp(line, "ping", 4) == 0 && (line[4] == 0 || line[4] == ' '))
            {
                printf("pong%s\n", line + 4);
                continue;
            }
            if(strcmp(line, "screen") == 0)
            {
                if(mainLoopRunning) {
                    screenRequested = true;
                    Device::getInstance().consoleAsked = true;
                }
                else xTaskCreate(printEarlyScreen, "printScreen", 3072, NULL, 5, NULL);
                continue;
            }
            if(strncmp(line, "heap ", 5) == 0)
            {
                static char what[16];
                strlcpy(what, line + 5, sizeof what);
                xTaskCreate(heapCommand, "heapCommand", 6144, what, 5, NULL);
                continue;
            }
            if(strcmp(line, "status") == 0)
            {
                xTaskCreate(printStatus, "printStatus", 4096, NULL, 5, NULL);
                continue;
            }
            if(strncmp(line, "notice ", 7) == 0)
            {
                rebootNotice = -1;
                for(int n = 0; n < (int)(sizeof rebootNotices / sizeof rebootNotices[0]); n++)
                    if(strcmp(line + 7, rebootNotices[n].name) == 0) rebootNotice = n;
                continue;
            }
            if(strcmp(line, "panels off") == 0 || strcmp(line, "panels on") == 0)
            {
                // For fast tests: the panels are left as they are until turned on again.
                EpdIf::panelsOff = line[8] == 'f';
                ESP_LOGI(TAG, "panels %s", EpdIf::panelsOff ? "off" : "on");
                continue;
            }
            if(strcmp(line, "wifi examples on") == 0 || strcmp(line, "wifi examples off") == 0)
            {
                exampleNetworksRequested = line[15] == 'n';
                continue;
            }
            if(strncmp(line, "type ", 5) == 0 || strncmp(line, "key ", 4) == 0)
            {
                // Typed as a keyboard types: into an open note, else an open text box.
                NoteEditor::instance().console(line);
                continue;
            }
            if(strncmp(line, "bt ", 3) == 0)
            {
                // Bluetooth's commands start and stop the radio, which takes a moment, so each
                // runs in a task of its own rather than in the USB callback.
                xTaskCreate([](void *command) noexcept {
                    Memory::guarded("btConsole", [&] { Bluetooth::console((const char *)command); });
                    free(command);
                    vTaskDelete(NULL);
                }, "btConsole", 6144, strdup(line + 3), 5, NULL);
                continue;
            }
            // "oom N" fails the Nth allocation from now, on any task, as if memory had run
            // out; "oom main N" counts the main task's alone; "oom 0" turns it off. For
            // testing that each piece of work recovers (Memory::failAfter).
            if(strncmp(line, "oom ", 4) == 0)
            {
                bool main = strncmp(line + 4, "main ", 5) == 0;
                unsigned long count = strtoul(line + (main ? 9 : 4), nullptr, 10);
                if(main) Memory::failOnMainTask(count);
                else Memory::failAfter(count);
                printf("oom: allocation %lu from now fails%s; %u failed so far\n", count,
                       main ? " on the main task" : "", (unsigned)Memory::failures());
                continue;
            }
            // "crash": a panic, for testing the crash guard and reading core dumps; its dump
            // replaces the one saved at the last real crash.
            if(strcmp(line, "crash") == 0)
            {
                ESP_LOGE(TAG, "crash: aborting, as asked");
                abort();
            }
            // "memory take BYTES": from a task of its own, a block of PSRAM that size, the main
            // task's caches giving way if need be, then freed: says whether it fit.
            if(strncmp(line, "memory take ", 12) == 0)
            {
                static size_t takeBytes;
                takeBytes = strtoul(line + 12, nullptr, 10);
                xTaskCreate([](void *) noexcept {
                    int64_t began = esp_timer_get_time();
                    void *block = Memory::allocate(takeBytes, MALLOC_CAP_SPIRAM);
                    printf("memory take: %u bytes %s in %lld ms; PSRAM %u free, largest %u\n", (unsigned)takeBytes,
                           block ? "taken" : "refused", (long long)((esp_timer_get_time() - began) / 1000),
                           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
                    free(block);
                    vTaskDelete(NULL);
                }, "memoryTake", 4096, NULL, 5, NULL);
                continue;
            }
            // "stdio check": whether a file's buffer stays within its size (StdioFix).
            if(strcmp(line, "stdio check") == 0)
            {
                xTaskCreate([](void *) noexcept {
                    Memory::guarded("stdioCheck", [] {
                        bool kept = StdioFix::check("/sdcard/book_data/stdio-check.tmp");
                        printf("stdio check: %s\n", kept ? "the buffer kept within its size" : "the buffer overran");
                    });
                    vTaskDelete(NULL);
                }, "stdioCheck", 4096, NULL, 5, NULL);
                continue;
            }
            // "cache stats" prints each cache's counts, "cache reset" zeroes them, and
            // "cache forget PATH" makes the book's next opening its first (the main loop's).
            if(strcmp(line, "cache stats") == 0)
            {
                // From a task of its own: this callback runs on the USB task, which must be
                // free to send what is written, or a write longer than the port's buffer waits
                // for room that never comes and is cut short.
                xTaskCreate([](void *) noexcept {
                    Memory::guarded("cacheStats", [] { CacheStats::print(stdout, "cache:"); });
                    vTaskDelete(NULL);
                }, "cacheStats", 4096, NULL, 5, NULL);
                continue;
            }
            // "profile": each component's own time since the last asking, with -D DIPTYX_PROFILE.
            if(strcmp(line, "profile") == 0)
            {
#ifdef DIPTYX_PROFILE
                xTaskCreate([](void *) noexcept {
                    Memory::guarded("profile", [] { profileReport("profile"); });
                    vTaskDelete(NULL);
                }, "profile", 4096, NULL, 5, NULL);
#else
                printf("profile: off (build with -D DIPTYX_PROFILE)\n");
#endif
                continue;
            }
            if(strcmp(line, "cache reset") == 0)
            {
                CacheStats::reset();
                printf("cache: reset\n");
                continue;
            }
            // "cache budget NAME=BYTES...": a cache's budget (chapters, items, dithered) until
            // the firmware starts again; for measuring.
            if(strncmp(line, "cache budget", 12) == 0)
            {
                std::string out = "cache budget:";
                char name[32];
                unsigned long bytes;
                int used;
                for(const char *q = line + 12; sscanf(q, " %31[^=]=%lu%n", name, &bytes, &used) == 2; q += used)
                    out += std::string(" ") + name + (CacheStats::setBudget(name, bytes) ? "=" + std::to_string(bytes) : " unknown");
                printf("%s\n", out.c_str());
                continue;
            }
            if(strncmp(line, "cache forget ", 13) == 0)
            {
                strlcpy(forgetRequest, line + 13, sizeof forgetRequest);
                forgetRequested = true;
                Device::getInstance().consoleAsked = true;
                continue;
            }
            if(strcmp(line, "refresh library") == 0)
            {
                consoleRefreshRequested = true;
                continue;
            }
            // "panel": the panel tuning (Epd::panelSettings), one line of NAME=VALUE/DEFAULT;
            // "panel NAME=VALUE..." sets and saves them, and "panel reset" puts back the
            // defaults. Frame rates are rounded down to the controller's steps of 10 Hz.
            if(strncmp(line, "panel", 5) == 0 && (line[5] == 0 || line[5] == ' '))
            {
                auto settings = renderer->epd.panelSettings();
                const char *q = line + 5;
                while (*q == ' ') q++;
                std::string error;
                if (strcmp(q, "reset") == 0) {
                    for (auto &setting : settings) *setting.value = setting.byDefault;
                    panelSaveRequested = true;
                } else if (*q) {
                    // Every pair is checked before any is set.
                    std::vector<std::pair<int *, int>> changes;
                    char name[32];
                    int value, used;
                    while (*q && error.empty()) {
                        if (sscanf(q, "%31[^= ]=%d%n", name, &value, &used) != 2) { error = std::string("not NAME=VALUE: ") + q; break; }
                        q += used;
                        while (*q == ' ') q++;
                        auto found = std::find_if(settings.begin(), settings.end(), [&](const Epd::PanelSetting &s) { return strcmp(s.name, name) == 0; });
                        if (found == settings.end()) error = std::string("no setting ") + name;
                        else if (value < found->low || value > found->high)
                            error = std::string(name) + " runs from " + std::to_string(found->low) + " to " + std::to_string(found->high);
                        else {
                            if (strcmp(name, "fullHz") == 0 || strcmp(name, "turnHz") == 0) value = value / 10 * 10;
                            changes.push_back({found->value, value});
                        }
                    }
                    if (error.empty()) {
                        for (auto &change : changes) *change.first = change.second;
                        panelSaveRequested = true;
                    }
                }
                if (!error.empty()) printf("panel: error: %s\n", error.c_str());
                else {
                    std::string out = "panel:";
                    for (auto &setting : settings)
                        out += " " + std::string(setting.name) + "=" + std::to_string(*setting.value) + "/" + std::to_string(setting.byDefault);
                    printf("%s\n", out.c_str());
                }
                continue;
            }
            // "graytest [turn] [P...]": the calibration page, with the cells' twenty percentages.
            if(strncmp(line, "graytest", 8) == 0 && (line[8] == 0 || line[8] == ' '))
            {
                int p[20], n = 0, used;
                const char *q = line + 8;
                grayTestTurn = strncmp(q, " turn", 5) == 0;
                if (grayTestTurn) q += 5;
                while (n < 20 && sscanf(q, "%d%n", &p[n], &used) == 1) { q += used; n++; }
                if (n == 20) memcpy(grayTestPercents, p, sizeof p);
                grayTestRequested = true;
                continue;
            }
            if(strcmp(line, "reopen") == 0) { reopenRequested = true; Device::getInstance().consoleAsked = true; continue; }
            // "stripetest": the stripes and checks, white and black on the left page, the
            // grays on the right, with a full update.
            if(strcmp(line, "stripetest") == 0) { stripeTestRequested = true; continue; }
            if(strcmp(line, "graypictures entry") == 0 || strcmp(line, "graypictures exit") == 0)
            {
                Reader::grayPictureEntry = line[14] == 'n';
                printf("graypictures: %s\n", Reader::grayPictureEntry ? "entry and exit" : "exit");
                continue;
            }
            if(strcmp(line, "gray redraw") == 0)
            {
                grayRedrawRequested = true;
                continue;
            }
            if(strcmp(line, "standby") == 0)
            {
                consoleStandbyRequested = true;
                continue;
            }
            if(strcmp(line, "wifi status") == 0)
            {
                // At once, from here: whether the reader chose to be online, whether the radio
                // is connected, the last failure's reason, and whether the clock is known.
                std::string why = Wifi::failure();
                printf("wifi: online=%s connected=%s clock=%s failure=%s\n", Wifi::online() ? "yes" : "no",
                       Wifi::connected() ? "yes" : "no", Wifi::clockKnown() ? "known" : "unknown",
                       why.empty() ? "none" : why.c_str());
                continue;
            }
            if(strncmp(line, "select ", 7) == 0)
            {
                strlcpy(selectRequest, line + 7, sizeof selectRequest);
                selectRequested = true;
                Device::getInstance().consoleAsked = true;
                continue;
            }
            if(strncmp(line, "card ", 5) == 0)
            {
                const char *rest = line + 5;
                if(strcmp(rest, "check") == 0 || strcmp(rest, "check -n") == 0)
                {
                    CardCheck::Report r;
                    std::string why;
                    int64_t started = esp_timer_get_time();
                    if(!CardFs::check(rest[5] == 0, r, why))
                    {
                        printf("card check: error %s\n", why.c_str());
                        continue;
                    }
                    for(const std::string &p : r.problems) printf("card check: problem %s\n", p.c_str());
                    printf("card check: files=%u folders=%u used=%u free=%u lost=%u freed=%u shared=%u "
                           "mismatched=%u broken=%u bad=%u io=%d ms=%lld\n",
                           (unsigned)r.files, (unsigned)r.folders, (unsigned)r.used, (unsigned)r.free,
                           (unsigned)r.lost, (unsigned)r.freed, (unsigned)r.shared, (unsigned)r.mismatched,
                           (unsigned)r.broken, (unsigned)r.badEntries, r.ioError,
                           (esp_timer_get_time() - started) / 1000);
                    continue;
                }
                // "card io": the card's traffic since the last "card io", which starts the count
                // again. "card bench FOLDER[;FILE...]": stat and open timed in FOLDER, and
                // backward seeks and a sequential read in each FILE (paths on the card, which
                // may hold spaces, so they are parted by semicolons). "card index on|off":
                // FatFs's folder name index (components/fatfs/src/ff_dirindex.inc), for
                // measuring without it; "card io" also gives what it has done.
                if(strcmp(rest, "io") == 0)
                {
                    printf("card io: %s\n", CardDisk::describe(CardDisk::counts()).c_str());
                    CardDisk::reset();
                    FF_DIRINDEX_STATS s = ff_dirindex_stats;
                    ff_dirindex_stats = {};
                    printf("card io: index %s: %lu lookups, %lu found, %lu absent, %lu scanned, %lu folders read\n",
                           ff_dirindex_enabled ? "on" : "off", (unsigned long)s.lookups, (unsigned long)s.found,
                           (unsigned long)s.absent, (unsigned long)s.scanned, (unsigned long)s.built);
                    continue;
                }
                // "card fault": the next read fails, to test the fall back to 20 MHz; "card
                // forget": erase the record of the card kept at 20 MHz.
                if(strcmp(rest, "fault") == 0 || strcmp(rest, "forget") == 0)
                {
                    if(rest[0] == 'f' && rest[1] == 'a') CardDisk::fault();
                    else CardDisk::forgetSlow();
                    printf("card %s: done\n", rest);
                    continue;
                }
                if(strcmp(rest, "index on") == 0 || strcmp(rest, "index off") == 0)
                {
                    // Turned on again, an index kept while it was off is still current: FatFs
                    // keeps every index it holds up to date either way.
                    ff_dirindex_enabled = strcmp(rest, "index on") == 0;
                    printf("card index: %s\n", ff_dirindex_enabled ? "on" : "off");
                    continue;
                }
                if(strncmp(rest, "bench ", 6) == 0)
                {
                    std::vector<std::string> args;
                    for(const char *p = rest + 6; *p;)
                    {
                        const char *end = strchr(p, ';');
                        if(!end) end = p + strlen(p);
                        if(end > p) args.emplace_back(p, end);
                        p = *end ? end + 1 : end;
                    }
                    if(args.empty()) { printf("card bench: error no folder\n"); continue; }
                    // In a task of its own: this one is TinyUSB's, which sends what is printed,
                    // and whose stack the card's reads would overrun.
                    auto *work = new std::vector<std::string>(std::move(args));
                    xTaskCreate([](void *param) noexcept {
                        auto *args = (std::vector<std::string> *)param;
                        Memory::guarded("cardBench", [&] {
                            std::string folder = args->front();
                            std::vector<std::string> files(args->begin() + 1, args->end());
                            CardDisk::bench(folder, files, [](const std::string &line) { printf("%s\n", line.c_str()); });
                            printf("card bench: done\n");
                        });
                        delete args;
                        vTaskDelete(nullptr);
                    }, "cardBench", 8192, work, 5, NULL);
                    continue;
                }
                bool write = strncmp(rest, "write ", 6) == 0, mkdirs = strncmp(rest, "mkdir ", 6) == 0,
                     rm = strncmp(rest, "rm ", 3) == 0;
                std::string arg = rest + (write || mkdirs ? 6 : rm ? 3 : 0), text;
                if(write)
                {
                    size_t space = arg.find(' ');
                    if(space != std::string::npos) { text = arg.substr(space + 1); arg.resize(space); }
                }
                std::string path = "/sdcard" + arg;
                bool ok = false;
                if(arg.empty() || arg[0] != '/' || arg.find("..") != std::string::npos) errno = EINVAL;
                else if(write)
                {
                    FILE *f = fopen(path.c_str(), "w");
                    ok = f && fwrite(text.data(), 1, text.size(), f) == text.size();
                    if(f && fclose(f) != 0) ok = false;
                }
                else if(mkdirs) ok = mkdir(path.c_str(), 0775) == 0;
                else if(rm)
                {
                    struct stat st;
                    ok = stat(path.c_str(), &st) == 0 && (S_ISDIR(st.st_mode) ? rmdir(path.c_str()) : unlink(path.c_str())) == 0;
                }
                else errno = EINVAL;
                if(ok) printf("card: ok\n");
                else printf("card: error %s\n", strerror(errno));
                continue;
            }
            if(strcmp(line, "restart") == 0)
            {
                // A software restart, leaving the bus first so the host sees the device go.
                xTaskCreate([](void *) noexcept {
                    vTaskDelay(pdMS_TO_TICKS(100));
                    tud_disconnect();
                    vTaskDelay(pdMS_TO_TICKS(200));
                    esp_restart();
                }, "restart", 2048, NULL, 10, NULL);
                continue;
            }
            if(strcmp(line, "wifi scan") == 0)
            {
                wifiScanRequested = true;
                continue;
            }
            if(strncmp(line, "fetch ", 6) == 0)
            {
                strlcpy(fetchRequest, line + 6, sizeof fetchRequest);
                continue;
            }
            if(strncmp(line, "set ", 4) == 0)
            {
                strlcpy(setRequest, line + 4, sizeof setRequest);
                setRequested = true;
                Device::getInstance().consoleAsked = true;
                continue;
            }
            if(strncmp(line, "show ", 5) == 0)
            {
                strlcpy(showRequest, line + 5, sizeof showRequest);
                showRequested = true;
                Device::getInstance().consoleAsked = true;
                continue;
            }
            if(strncmp(line, "press ", 6) != 0) continue;
            bool known = false;
            uint32_t number = 0;
            for(const auto &button : buttons)
                if(strcmp(line + 6, button.name) == 0) {
                    number = Device::getInstance().queueButton(button.pin, true);
                    known = true;
                }
            // The press's number, which "ready" reports once its action is done
            if(known) ESP_LOGI(TAG, "%s: queued #%u", line, (unsigned)number);
            else ESP_LOGI(TAG, "%s: no such button", line);
        }
    }
    // A command may have asked the main loop for something: it looks at once.
    Device::wake();
}

static void cdcLineCodingChanged(int itf, cdcacm_event_t *event)
{
    // Only the console's rate is a command; the 9P port's means nothing.
    if(itf != TINYUSB_CDC_ACM_0) return;
    // This runs in the TinyUSB task, which must not block on the console, so the work
    // happens in new tasks or in the main loop.
    switch(event->line_coding_changed_data.p_line_coding->bit_rate)
    {
        case 1200:
            ESP_LOGI(TAG, "1200 bps touch, rebooting into the ROM bootloader");
            {   // a static task, so the reboot does not depend on free memory
                static StaticTask_t rebootTask;
                static StackType_t rebootStack[2048];
                xTaskCreateStatic(rebootToBootloader, "rebootToBootloader", 2048, NULL, 10, rebootStack, &rebootTask);
            }
            break;
        case 600:
            debugStandbyRequested = true;
            break;
        case 2400:
            xTaskCreate(printSdDiagnostics, "printSdDiagnostics", 4096, NULL, 5, NULL);
            break;
        case 4800:
            Device::getInstance().state = Device::State::USB_FileTransfer;
            break;
        case 38400:
            debugDumpRequested = true;
            break;
    }
    Device::wake();   // for the main loop to act on what was asked
}




// Normal mode's USB device: the console's port (a CDC ACM function) and the MTP interface
// (mtp.cpp), which carries 9P for Linux too, through the host package's relay. One
// configuration, as Windows and macOS see a device's functions only when it has one; the
// ESP32-S3's four IN endpoints beside EP0 hold the two functions' two each. File transfer
// mode (usbMassStorage.cpp) is a device of its own.
enum { ITF_CONSOLE, ITF_CONSOLE_DATA, ITF_COUNT = Mtp::INTERFACE + 1 };
static const tusb_desc_device_t usbDevice = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0x303A,
    .idProduct = 0x4003,
    .bcdDevice = 0x0103,   // raised when the functions or OS descriptors change (mtp.cpp)
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};
// MTP is the Still Image class (6, 1, 1) with bulk OUT and IN endpoints and an interrupt
// IN for events; its interface is named "MTP", which libmtp looks for.
static const uint8_t usbConfiguration[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0, TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + 9 + 5 + 3 * 7,
                          TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    TUD_CDC_DESCRIPTOR(ITF_CONSOLE, 4, 0x81, 8, 0x02, 0x82, 64),
    9, TUSB_DESC_INTERFACE, Mtp::INTERFACE, 0, 3, 0x06, 0x01, 0x01, 5,
    // A CDC header descriptor, which Linux's cdc_acm needs to bind the interface (by the
    // host package's new_id) as a port with its three endpoints, for 9P; MTP hosts skip it.
    5, TUSB_DESC_CS_INTERFACE, CDC_FUNC_DESC_HEADER, U16_TO_U8S_LE(0x0110),
    7, TUSB_DESC_ENDPOINT, 0x03, TUSB_XFER_BULK, U16_TO_U8S_LE(64), 0,
    7, TUSB_DESC_ENDPOINT, 0x83, TUSB_XFER_BULK, U16_TO_U8S_LE(64), 0,
    7, TUSB_DESC_ENDPOINT, 0x84, TUSB_XFER_INTERRUPT, U16_TO_U8S_LE(64), 10,
};
static const char *usbStrings[] = {
    (const char[]){0x09, 0x04}, // English
    "Diptyx",
    "Diptyx E-reader",
    "123456",
    "Diptyx serial debug",
    "MTP",
};

// USB: the console's port, and with everything, the console's commands and log and the 9P
// server; without, only its line coding commands, for the crash guard (the 1200 bps touch).
// The 9P port's class driver answers only transfers the server starts, so it is safe idle.
static void startUsb(bool everything)
{
    ESP_LOGI(TAG, "USB initialization");
    tinyusb_config_t tusb_cfg = TINYUSB_DEFAULT_CONFIG();
    tusb_cfg.phy.self_powered = true;
    tusb_cfg.phy.vbus_monitor_io = GPIO_NUM_16;
    tusb_cfg.descriptor.device = &usbDevice;
    tusb_cfg.descriptor.full_speed_config = usbConfiguration;
    tusb_cfg.descriptor.string = usbStrings;
    tusb_cfg.descriptor.string_count = sizeof usbStrings / sizeof usbStrings[0];
    // A host's enumerating the device, or leaving, wakes the main loop.
    tusb_cfg.event_cb = [](tinyusb_event_t *, void *) { Device::wake(); };
    ESP_ERROR_CHECK(tinyusb_driver_install(&tusb_cfg));
    memoryCheckpoint("USB");
    tinyusb_config_cdcacm_t acm_cfg = {};
    acm_cfg.cdc_port = TINYUSB_CDC_ACM_0;
    acm_cfg.callback_rx = everything ? cdcReceived : nullptr;
    acm_cfg.callback_line_coding_changed = cdcLineCodingChanged;
    ESP_ERROR_CHECK(tinyusb_cdcacm_init(&acm_cfg));
    if (!everything) return;
    ESP_ERROR_CHECK(tinyusb_console_init(TINYUSB_CDC_ACM_0));
    Ninep::start();
    Mtp::start();
    memoryCheckpoint("9P");
    ESP_LOGI(TAG, "USB initialization DONE");
}

extern "C" void app_main(void)
{
    appMainAt = rtc_time_slowclk_to_us(rtc_time_get(), esp_clk_slowclk_cal_get());
    memoryCheckpoint("app_main");
#ifdef CONFIG_HEAP_TRACING
    // The trace's records first, at the bottom of PSRAM, so they don't split the heap they measure
    heapTraceRecords = (heap_trace_record_t *)heap_caps_calloc(HEAP_TRACE_RECORDS, sizeof(heap_trace_record_t), MALLOC_CAP_SPIRAM);
    if(heapTraceRecords) heap_trace_init_standalone(heapTraceRecords, HEAP_TRACE_RECORDS);
#endif
    // Keys join the buttons' events, and the main loop sends each where it goes (dispatchKey).
    Device::getInstance().keyDispatcher = dispatchKey;
    Bluetooth::setEventHandler([](const Bluetooth::KeyEvent &event) {
        Device::getInstance().queueKey(event.page, event.usage, event.modifiers, event.down);
    });
    //startup procedure:
    //configure the power pin, rumble, and status led
    //power pin
    // The USB detect pin, read before anything else has configured it.
    auto usbPowered = []() {
        gpio_hold_dis(GPIO_NUM_16);
        gpio_set_direction(GPIO_NUM_16, GPIO_MODE_INPUT);
        gpio_pulldown_en(GPIO_NUM_16);
        vTaskDelay(pdMS_TO_TICKS(10));
        return gpio_get_level(GPIO_NUM_16) != 0;
    };
    auto releaseLatch = []() {
        gpio_hold_dis(GPIO_NUM_38);
        gpio_reset_pin(GPIO_NUM_38);
        gpio_set_direction(GPIO_NUM_38, GPIO_MODE_OUTPUT);
        gpio_set_level(GPIO_NUM_38, 0);
    };
    switch(esp_reset_reason()) {
    case ESP_RST_PANIC: case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT:
        crashBoots++;
        break;
    default:
        crashBoots = 0;
        break;
    }
    if(crashBoots >= CRASH_BOOTS_MAX) { // give up and release the latch, powering off unless on USB
        crashBoots = 0;
        gpio_hold_dis(GPIO_NUM_48);
        // The blue LED flashes first, about 4.5 times a second for 5 s, as a fast busy signal
        // does: the only sign of the failure a user can see.
        gpio_reset_pin(GPIO_NUM_48);
        gpio_set_direction(GPIO_NUM_48, GPIO_MODE_OUTPUT);
        for(int i = 0; i < 45; i++) {
            gpio_set_level(GPIO_NUM_48, i % 2 == 0);
            vTaskDelay(pdMS_TO_TICKS(110));
        }
        gpio_set_level(GPIO_NUM_48, 0);
        releaseLatch();
        // On USB power, which the latch does not cut, it waits with the LED lit and only the
        // console's port on USB, whose 1200 bps touch takes it to the ROM bootloader, where a
        // computer can read the core dump and install a fix without anyone touching the
        // device (diptyx dev core, dev flash). Unplugged, it is off, the latch released.
        // Nothing else starts: not the 9P server, the card, or the console's commands.
        if (usbPowered()) {
            ESP_LOGE(TAG, "%d crash boots in a row: waiting for a computer", CRASH_BOOTS_MAX);
            gpio_set_level(GPIO_NUM_48, 1);
            startUsb(false);
        }
        while(true) vTaskDelay(portMAX_DELAY);
    }
    // The bootloader set the latch already (bootloader_components/power_latch), so a
    // momentary press powers the board: the pin is taken over, level first, without the
    // reset that would let it go for a moment and power the board off.
    gpio_set_level(GPIO_NUM_38, 1);
    gpio_set_direction(GPIO_NUM_38, GPIO_MODE_OUTPUT);
    gpio_hold_en(GPIO_NUM_38);
    //gpio_deep_sleep_hold_en();

    //led pin (held lit by a trip to the ROM bootloader)
    gpio_hold_dis(GPIO_NUM_48);
    gpio_reset_pin(GPIO_NUM_48);
    gpio_set_direction(GPIO_NUM_48, GPIO_MODE_OUTPUT);
    gpio_set_level(GPIO_NUM_48, 1);

    //battery sense control
    gpio_reset_pin(B_SENSE_CTRL);
    gpio_set_direction(B_SENSE_CTRL, GPIO_MODE_OUTPUT);
    gpio_set_level(B_SENSE_CTRL, 0);
    gpio_hold_en(B_SENSE_CTRL);
    gpio_deep_sleep_hold_en();
    
    //rumble pin
    gpio_reset_pin(GPIO_NUM_47);
    gpio_set_direction(GPIO_NUM_47, GPIO_MODE_OUTPUT);
    //short rumble:
    gpio_set_level(GPIO_NUM_47, 1);
    vTaskDelay(4);
    gpio_set_level(GPIO_NUM_47, 0);
    

    //init the usb cdc serial
    startUsb(true);
    ESP_LOGI(TAG, "booting");
    ESP_ERROR_CHECK(nvs_flash_init());
    Wifi::restoreClock(); // the clock is no earlier than when it was last set


    //start the app tasks
    esp_timer_create_args_t stallArgs = {};
    stallArgs.callback = startupStuck;
    stallArgs.name = "startupDeadline";
    if (esp_timer_create(&stallArgs, &startupDeadline) == ESP_OK) esp_timer_start_once(startupDeadline, STARTUP_STALL_US);
    memoryCheckpoint("before main task");
    // Stacks are internal RAM, which Wi-Fi needs. Laying out a book used at most 38.7 KB of
    // main_task's (the same in every book tried, however deeply nested); "status" lists each
    // task's least free. The buttons' input task starts with their interrupts
    // (Device::configureButtons).
    xTaskCreatePinnedToCore(main_task, "main_task", 54000, NULL, 5, NULL, 1);
}