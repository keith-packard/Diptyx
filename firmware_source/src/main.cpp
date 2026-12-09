#include <map>
#include <sys/stat.h>
#include <stdio.h>
#include <string.h>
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
#include "simpleReader.h"
#include "renderer.h"
#include "esp_sleep.h"
#include "driver/gpio.h"
#include "nvs_flash.h"
#include "esp_timer.h"
#include "usbMassStorage.h"
#include "driver/adc.h"
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"
#include "tinyusb_console.h"
#include "tinyusb_default_config.h"
#include "driver/rtc_io.h"
#include "menuHandler.h"
#include "device.h"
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

// A computer that mounts the card over USB (9P) answers the USB question as charging does, as
// it has no need of file transfer mode. The question waits this long after USB power arrives
// for it to attach, so a computer that does is never asked.
static constexpr int64_t USB_QUESTION_GRACE_US = 1000000;
static int64_t usbPluggedAt = 0;        // when USB power arrived, for the pending question
static bool usbQuestionShown = false;   // whether the pending question is drawn yet
#include "tusb.h"
#include "calibre.h"
#include "bluetooth.h"
#include "noteEditor.h"
#include "esp_app_desc.h"
#include "cJSON.h"
#include "esp_heap_trace.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"

static const int64_t WEB_IDLE_US = 15 * 60 * 1000000LL; // the web server stops after this long without a request
static const int64_t FONT_QUIET_US = 3 * 1000000LL; // fonts sent over Wi-Fi are indexed after this long without a request
int64_t last_interaction_time = 0;
#define POSITION_IDLE_US 3000000 // the reading position is saved after this long without a page turn
int displayTimeOut = 10; //time in seconds before shutting down screens (in menus)

// A 4800 bps line coding change enters file transfer mode, which ends when the host ejects
// the card. A 600 bps line coding change enters standby with a timer wakeup, to exercise the
// wake path over USB. The magic value tells the next boot that the timer wakeup is not the
// standby shutdown timer.
#define DEBUG_STANDBY_MAGIC 0x5d5eb007
static RTC_NOINIT_ATTR uint32_t debugStandbyMagic;
static volatile bool debugStandbyRequested = false;
// A 38400 bps line coding change dumps the displayed screens from the main loop.
static volatile bool debugDumpRequested = false;
// A notice the host asked to see ("show NAME"), which the main loop draws.
static char showRequest[24];
static volatile bool showRequested = false;
// A chapter the host asked to open in the book being read ("chapter N", by its place in
// the book's spine), or -1.
static volatile int chapterRequested = -1;
// A book the host asked to open by its path ("open PATH"), and a listing of the library's
// books it asked for ("library"); the main loop serves both, as it owns the books.
static char openRequest[256];
static volatile bool openRequested = false;
static volatile bool libraryRequested = false;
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
    {"install", "Installing firmware from a computer. Keep the Diptyx connected; it restarts when done."},
    {"backup", "Saving the settings to a computer. The Diptyx restarts when done."},
    {"restore", "Restoring settings from a computer. The Diptyx restarts when done."},
};
static volatile int rebootNotice = -1;            // the notice asked for, or -1
static volatile bool rebootNoticeRequested = false; // the reboot task waits for it to be drawn
static volatile bool rebootNoticeShown = false;
static void serveRebootNotice();
// What is on the screen, asked for with "screen": the main loop prints it, as it owns the
// menus; before the main loop runs, the console task answers itself.
static volatile bool screenRequested = false;
static void printScreen();
// Keys of a Bluetooth keyboard typed into the keyboard panel, which the main loop owns.
static QueueHandle_t textKeys;
// A key of a Bluetooth keyboard or remote, queued as a press of the button it stands for.
// The joystick moves only up and down, so left and right are the page buttons, as
// remotes that send arrows expect.
static void bluetoothKey(Bluetooth::Key key, bool down)
{
    // The arrows and page keys hold their buttons down while they are, so they repeat as the
    // buttons do; Enter and Escape are single presses, as repeating them would open or leave
    // one thing after another.
    static gpio_num_t heldPin[16] = {GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC,
                                     GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC};
    int k = (int)key;
    if (!down) {
        if (heldPin[k] != GPIO_NUM_NC) Device::getInstance().holdButton(heldPin[k], false);
        heldPin[k] = GPIO_NUM_NC;
        return;
    }
    gpio_num_t pin;
    Device &device = Device::getInstance();
    if (key == Bluetooth::Key::PageUp || key == Bluetooth::Key::PageDown) {
        // In a book they turn pages; in menus and the chapter and bookmark lists they jump a
        // page, as a double press of up or down does.
        bool page = device.state == Device::State::Reading && device.reader && device.reader->state == Reader::State::Reading;
        if (page) key = key == Bluetooth::Key::PageUp ? Bluetooth::Key::PageLeft : Bluetooth::Key::PageRight;
        else {
            pin = key == Bluetooth::Key::PageUp ? ARROW_UP_BUTTON : ARROW_DOWN_BUTTON;
            device.queueButton(pin, true, true);
            return;
        }
    }
    switch (key) {
    case Bluetooth::Key::PageLeft: case Bluetooth::Key::Left: pin = PAGE_LEFT_BUTTON; break;
    case Bluetooth::Key::PageRight: case Bluetooth::Key::Right: pin = PAGE_RIGHT_BUTTON; break;
    case Bluetooth::Key::Up: pin = ARROW_UP_BUTTON; break;
    case Bluetooth::Key::Down: pin = ARROW_DOWN_BUTTON; break;
    case Bluetooth::Key::Back:
        // Escape goes back: in the menus as the left page button does, and from a book to the menus.
        pin = Device::getInstance().state == Device::State::Reading ? MIDDLE_BUTTON : PAGE_LEFT_BUTTON;
        break;
    default: pin = MIDDLE_BUTTON; break;
    }
    device.queueButton(pin, true);
    if (key != Bluetooth::Key::Middle && key != Bluetooth::Key::Back) {
        heldPin[k] = pin;
        Device::getInstance().holdButton(pin, true);
    }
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
static void transferStuck(void *)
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
SimpleReader *simpleReader = nullptr;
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



void main_task(void *param) {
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
    device.renderer = renderer;
    renderer->init();

    sd = new SDCard("/sdcard", GPIO_NUM_41, GPIO_NUM_40, GPIO_NUM_39); //mount the sd card
    sdDiagRecordMount(wakeupReason, sd->attempts, sd->firstError, sd->lastError);

    reader = new Reader();
    device.reader = reader;
    simpleReader = new SimpleReader();
    device.simpleReader = simpleReader;
    renderer->framebuffer = reader->leftPageFrameBuffer; //set it to something, just to be sure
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




    now = esp_timer_get_time();
    while(gpio_get_level(GPIO_NUM_42) && !gpio_get_level(GPIO_NUM_16)) { //check if we need to force shutdown
            vTaskDelay(10);
            
            if(esp_timer_get_time() - now> 3000000) //shutdown if pressed for more than 3s
            {
                Device::dubbleBuzz();
                notificationHandler->drawPowerOffNotification();
                Device::shutdown();
            }

        }



    // Booting with USB connected asks first whether to charge or to connect to the
    // computer, before the library loads, so books can be added without waiting for it.
    // The question needs the menu font and size, so the fonts are indexed and the settings
    // read first. Connecting goes straight to file transfer, which restarts the device
    // when the computer is done.
    bool timerShutdown = wakeupReason==ESP_SLEEP_WAKEUP_TIMER && !debugStandbyWake;
    bool usbAtBoot = !timerShutdown && gpio_get_level(GPIO_NUM_16) && !gpio_get_level(USB_POWER_TRIGGER);
    if(!usbAtBoot) notificationHandler->drawSplash(); // while the fonts and library load
    renderer->fontHandler.indexFonts(); //load the fonts

    menuHandler =  new MenuHandler(renderer); //populate the handlers
    device.menuHandler = menuHandler;
    bookHandler = new BookHandler();
    device.bookHandler = bookHandler;

    device.loadAppState(); //load the state of the bookhandler
    device.initADC();
    device.loadSettings();
    device.applyMenuFont();
    menuHandler->updateMenuSize();
    device.saveSettings();

    bool connectAtBoot = false;
    bool answeredByHost = false;
    if(usbAtBoot)
    {
        device.usb_state=Device::usbState::Query;
        // USB came up as the firmware started; a computer mounting the card has usually
        // attached by now, the fonts and settings having loaded meanwhile.
        while(!Ninep::attached() && esp_timer_get_time() < USB_QUESTION_GRACE_US && gpio_get_level(GPIO_NUM_16)) vTaskDelay(10);
        if(Ninep::attached())
        {
            ESP_LOGI(TAG, "USB question: answered by the computer attaching to the card");
            device.usb_state=Device::usbState::Charging;
            answeredByHost = true;
        }
        else
        {
            notificationHandler->drawUSBQuery();
            ESP_LOGI(TAG, "USB question: pageleft charges, pageright connects"); // for a host pressing buttons
        }
        // The question takes its answer from the presses queued after it is asked; none is
        // latched meanwhile.
        device.resetLatchTimeOut(INT32_MAX);
        device.clearButtonLatches();
        device.clearQueuedButtons();
        while(device.usb_state==Device::usbState::Query)
        {
            vTaskDelay(10);
            serveRebootNotice();
            if(!gpio_get_level(GPIO_NUM_16)) device.usb_state=Device::usbState::Unconnected; // unplugged
            else if(device.takeQueuedPress(PAGE_LEFT_BUTTON)) device.usb_state=Device::usbState::Charging;
            else if(device.takeQueuedPress(PAGE_RIGHT_BUTTON)) device.usb_state=Device::usbState::FileTransfer;
            else if(Ninep::attached())
            {
                // The computer mounted the card over USB: it is using the card while the
                // device runs, so it has no need of file transfer mode.
                ESP_LOGI(TAG, "USB question: answered by the computer attaching to the card");
                device.usb_state=Device::usbState::Charging;
                answeredByHost = true;
            }
        }
        // The answer, and any presses made while it was asked, are not for the menus.
        device.clearQueuedButtons();
        device.clearButtonLatches();
        device.resetLatchTimeOut(0);
        if(device.usb_state!=Device::usbState::Unconnected)
        {
            if(!answeredByHost) Device::buzz();
            gpio_wakeup_disable(USB_POWER_TRIGGER);
            gpio_wakeup_enable(USB_POWER_TRIGGER,GPIO_INTR_HIGH_LEVEL);
            esp_sleep_enable_gpio_wakeup();
        }
        while(!gpio_get_level(PAGE_LEFT_BUTTON) || !gpio_get_level(PAGE_RIGHT_BUTTON)) vTaskDelay(10); // until it is let go
        connectAtBoot = device.usb_state==Device::usbState::FileTransfer;
        if(!connectAtBoot) notificationHandler->drawSplash();
    }

    if(connectAtBoot) device.state=Device::State::USB_FileTransfer;
    else
    {
        if(device.safeBoot) renderer->fontHandler.loadFont(-1, 0); //in safeboot we use unifont only
        else device.loadFont();
        bookHandler->listBooks();
        notificationHandler->splashShown = false; // loading is done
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
            esp_reset_reason_t reason = esp_reset_reason();
            if(reason==ESP_RST_PANIC || reason==ESP_RST_INT_WDT || reason==ESP_RST_TASK_WDT || reason==ESP_RST_WDT)
            {
                ESP_LOGW(TAG, "Starting in the menu after a crash (reset reason %d)", (int)reason);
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
                notificationHandler->drawIndexingNotification(book->title,0);
                bookHandler->reindexBook(book);
            }
            if(reader->init(book,renderer))
            {
                reader->openPage();
                device.recentBookPath = book->path;
                menuHandler->SetBookElementActive(book);
            }
            else
            {
                device.state=Device::State::Menu; // the book cannot be read any more
                menuHandler->drawMenu();
            }
        }
        else if(device.state==Device::State::simpleReader) //or boot into the simplereader
        {
            simpleReader->init(Device::getInstance().activeBookPath,renderer);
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
    if(device.deviceSettings.bluetooth) Bluetooth::start();
    mainLoopRunning = true;
    while(1) //this is the main interaction loop
    {
        // Record when the last actions finished, for key repeat. Once an action has finished
        // and its display update is done, "ready" tells a host pressing buttons to go on.
        static bool readyOwed = true; // also owed once the main loop starts
        readyOwed |= device.finishButtonActions();
        if(device.takeRepeatEnded())
        {
            if(device.state==Device::State::Menu) menuHandler->redrawAfterRepeat();
            else if(device.state==Device::State::Notes) NoteEditor::instance().cleanup();
            else if(device.state==Device::State::Reading && reader->state==Reader::State::BookMarkMenu)
            {
                renderer->epd.cleanupPartial = true;
                reader->bookMarkMenuHandler->drawMenu();
                renderer->epd.cleanupPartial = false;
            }
        }
        if(renderer->epd.displaysPoweredOn)
        {
            esp_sleep_enable_timer_wakeup(displayTimeOut*1000000 + 100000); //if the displays are powered on, we will wakeup  in 10 seconds to turn them off
        }
        Device::getInstance().resetLatchTimeOut(10000);
        Device::getInstance().clearButtonLatches();
        // With no button down, let the refresh in flight finish and the panels power down.
        bool anyButtonDown = false;
        for(int i=0;i<NUM_BUTTONS;i++) anyButtonDown |= device.buttonStates[button_pins[i]];
        // The menus list the libraries and networks found as their searches answer.
        if(device.state==Device::State::Menu)
        {
            menuHandler->pollLibrarySearch();
            menuHandler->pollWifiScan();
            menuHandler->pollBluetooth();
            Bluetooth::KeyEvent typed;
            while(xQueueReceive(textKeys, &typed, 0) == pdTRUE) {
                menuHandler->textKey(typed);
                last_interaction_time = esp_timer_get_time();
            }
        }
        // The web transfer item names the device as it is announced.
        if(Wifi::mdnsPoll() && device.state==Device::State::Menu)
        {
            menuHandler->updateWebTransferItem();
            menuHandler->drawMenu();
        }
        // The Wi-Fi menu's clock is redrawn as the minute changes, waking for it.
        if(device.state==Device::State::Menu && !anyButtonDown && menuHandler->tickClock() && !renderer->epd.displaysPoweredOn)
            esp_sleep_enable_timer_wakeup((60 - time(nullptr) % 60) * 1000000ULL + 100000);
        if(!anyButtonDown) {
            renderer->epd.finishRefresh();
            if(readyOwed) {
                ESP_LOGI(TAG, "ready");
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
                else esp_sleep_enable_timer_wakeup(POSITION_IDLE_US);
            }
        }
        // Light sleep would drop the Wi-Fi connection while a feature has the radio up, and a
        // Bluetooth keyboard's connection, whose keys would not wake the loop either.
        if(!gpio_get_level(GPIO_NUM_16) && !device.repeatUnfinished() && !Wifi::connected() && !Bluetooth::running()) // if USB is not connected we go into light sleep, unless a repeat's end is yet to be seen
        {
            esp_light_sleep_start();
        }
        esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);  
        esp_sleep_enable_timer_wakeup(device.deviceSettings.standbyTimeout*60000000 + 100000); //reset the timers

        vTaskDelay(pdMS_TO_TICKS(20)); //short delay for debouncing
        // The poller task reads the buttons; the next press it queued is latched here, if it
        // has not been already.
        device.latchQueued();
        // Presses made while the actions below run are held back until the latches they
        // act on are cleared, then latched for the next pass.
        device.setLatchTimeOut(INT32_MAX);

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
        if(showRequested)
        {
            showRequested = false;
            ESP_LOGI(TAG, "show %s: %s", showRequest, showNotice(showRequest) ? "shown" : "no such notice");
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
                menuHandler->openBook(found);
            }
            ESP_LOGI(TAG, "open %s: %s", path.c_str(), outcome);
            readyOwed = true;
        }
        if(chapterRequested >= 0)
        {
            int chapter = chapterRequested;
            chapterRequested = -1;
            bool reading = device.state==Device::State::Reading && reader->book;
            if(reading) reader->openChapter(chapter);
            ESP_LOGI(TAG, "chapter %d: %s", chapter, reading ? "opened" : "no book is open");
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
        // What the web server is doing shows under its menu item.
        std::string webActivity;
        if(WebServer::takeActivity(webActivity))
        {
            menuHandler->webActivity = webActivity;
            menuHandler->updateWebTransferItem();
            if(device.state==Device::State::Menu) menuHandler->drawMenu();
        }
        // Fonts sent or deleted over Wi-Fi are indexed once uploads have paused for a few
        // seconds, while the menu shows and none of its font pickers is open, so nothing
        // laid out or drawn changes its fonts underneath.
        static bool fontsOwed = false;
        if(WebServer::takeFontsChanged()) fontsOwed = true;
        if(Ninep::takeFontsChanged()) fontsOwed = true;
        if(fontsOwed && device.state==Device::State::Menu && !menuHandler->showingFontPickers() &&
           (!WebServer::running() || esp_timer_get_time() - WebServer::lastRequest() > FONT_QUIET_US) &&
           esp_timer_get_time() - Ninep::lastRequest() > FONT_QUIET_US)
        {
            fontsOwed = false;
            ESP_LOGI(TAG, "Indexing the fonts again");
            bool menuFontChanged = device.rescanFonts();
            menuHandler->refillFontPickers();
            if(menuFontChanged) menuHandler->drawMenu();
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
        if(!libraryChanges.empty() && !(device.state==Device::State::Menu && menuHandler->inLibrary()))
        {
            // Each book is taken as it is now: its last change counts, and one added that is
            // gone again, replaced and then deleted, say, is removed rather than read.
            std::map<std::string, bool> removed;
            for(auto &change : libraryChanges) removed[change.path] = change.removed;
            for(auto &[path, gone] : removed)
            {
                struct stat st;
                if(gone || stat(path.c_str(), &st) != 0) bookHandler->removeBook(path);
                else bookHandler->addBook(path);
            }
            libraryChanges.clear();
            bookHandler->organize();
            menuHandler->layoutLibraryMenu();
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

        if (esp_timer_get_time() - renderer->epd.DisplayPowerTimer > displayTimeOut*1000000 && renderer->epd.displaysPoweredOn) //check if we wake up because the displays were still on
        {
            ESP_LOGI(TAG, "Powering down still active displays...");
            renderer->epd.refreshIdle(); // the full refresh the interface put off
            renderer->epd.SleepBoth(); //turn both displays off
            //esp_sleep_enable_timer_wakeup((device.deviceSettings.standbyTimeout-displayTimeOut)*60000000 + 100000); //and reset the sleep timer
            continue; //and go back to sleep
        }

        int64_t now = esp_timer_get_time();
        if(gpio_get_level(GPIO_NUM_42))
        {
            while(gpio_get_level(GPIO_NUM_42)) { //check if we wake because the power button is pressed
                vTaskDelay(10);
                if(esp_timer_get_time() - now> 3000000) //if the power button is pressed for 3 seconds, we enter the shutdown procedure
                {
                    if(device.reader->book && device.state==Device::State::Reading)
                    {
                        device.bookHandler->saveBook(device.reader->book);
                    }
                    Device::dubbleBuzz();
                    device.notificationHandler->drawPowerOffNotification();
                    renderer->deepSleep();
                    Device::shutdown();
                }
            }
        vTaskDelay(pdMS_TO_TICKS(100));
        }
        



       
        if(gpio_get_level(GPIO_NUM_16) && !gpio_get_level(USB_POWER_TRIGGER) && device.usb_state==Device::usbState::Unconnected) //check if we wake because of a usb cable being plugged in
        {
            if(device.state!=Device::State::simpleReader)
            {
                // The question is drawn once the grace period passes without a computer
                // attaching to the card (below).
                device.usb_state=Device::usbState::Query;
                usbPluggedAt = esp_timer_get_time();
                usbQuestionShown = false;
                gpio_wakeup_disable(USB_POWER_TRIGGER);
                gpio_wakeup_enable(USB_POWER_TRIGGER,GPIO_INTR_HIGH_LEVEL);
                esp_sleep_enable_gpio_wakeup();
                continue;
            }
            else
            {
                device.usb_state=Device::usbState::Charging;
                gpio_wakeup_disable(USB_POWER_TRIGGER);
                gpio_wakeup_enable(USB_POWER_TRIGGER,GPIO_INTR_HIGH_LEVEL);
                esp_sleep_enable_gpio_wakeup();
                continue;
            }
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
            else if(device.state!=Device::State::simpleReader)
            {
                menuHandler->drawMenu();
            }
        }

        // The status line's USB mark shows whether a computer is using the card; it is drawn
        // while charging, and the question's answer draws it as it was then (below).
        static bool markInUse = false;
        if(device.usb_state==Device::usbState::Charging && Ninep::inUse() != markInUse)
        {
            markInUse = Ninep::inUse();
            if(device.state==Device::State::Reading) reader->refreshStatus();
            else if(device.state==Device::State::Menu) menuHandler->refreshStatus();
            else if(device.state==Device::State::Notes) NoteEditor::instance().redraw();
        }

        //check if we wake because we need to enter deep sleep
        now = esp_timer_get_time();
        if (debugStandbyRequested || now - last_interaction_time > device.deviceSettings.standbyTimeout*60000000) {
            ESP_LOGI(TAG, "Entering deep sleep due to inactivity...");
            if(device.reader->book && device.state==Device::State::Reading)
            {
                device.bookHandler->saveBook(device.reader->book);
            }
            if(device.state==Device::State::Notes) NoteEditor::instance().save();

            device.displayOffScreen("Standby");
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
            menuHandler->stopWebTransfer();
            menuHandler->stopCalibre();
            Wifi::stop();
            renderer->deepSleep();
            esp_deep_sleep_start();
        }
        last_interaction_time = now;

        //Now, we check if the buttons are pressed, and act depending on the current state:
        // A note being written takes the buttons, its keys, and its saves, unless the device
        // is asking about USB.
        if(device.state==Device::State::Notes && device.usb_state!=Device::usbState::Query)
        {
            static const gpio_num_t noteButtons[] = {PAGE_LEFT_BUTTON, MIDDLE_BUTTON, ARROW_UP_BUTTON, ARROW_DOWN_BUTTON, PAGE_RIGHT_BUTTON};
            for(gpio_num_t pin : noteButtons)
                if(device.buttonFires(pin)) NoteEditor::instance().button(pin);
            if(NoteEditor::instance().poll()) last_interaction_time = esp_timer_get_time();
        }
        if(device.usb_state==Device::usbState::Query && Ninep::attached())
        {
            // The computer mounted the card over USB, which answers the question as
            // charging does: the device goes on running while the computer uses the card.
            ESP_LOGI(TAG, "USB question: answered by the computer attaching to the card, %lld ms after USB power",
                     (long long)((esp_timer_get_time() - usbPluggedAt) / 1000));
            device.usb_state=Device::usbState::Charging;
            // The question, if drawn, is cleared by drawing the screen again; otherwise only
            // the status line changes, for its USB mark.
            markInUse = Ninep::inUse();
            if(usbQuestionShown)
            {
                device.notificationHandler->drawUSBQuery();
                if(device.state==Device::State::Reading) reader->openPage();
                else if(device.state==Device::State::Notes) NoteEditor::instance().redraw();
                else menuHandler->drawMenu();
            }
            else if(device.state==Device::State::Reading) reader->refreshStatus();
            else if(device.state==Device::State::Menu) menuHandler->refreshStatus();
            else if(device.state==Device::State::Notes) NoteEditor::instance().redraw();
            continue;
        }
        if(device.usb_state==Device::usbState::Query && !usbQuestionShown)
        {
            if(esp_timer_get_time() - usbPluggedAt < USB_QUESTION_GRACE_US) continue;
            device.notificationHandler->drawUSBQuery();
            ESP_LOGI(TAG, "USB question: pageleft charges, pageright connects"); // for a host pressing buttons
            usbQuestionShown = true;
            // Presses made before it was asked do not answer it.
            device.clearButtonLatches();
            device.clearQueuedButtons();
            continue;
        }
        if(device.buttonFires(PAGE_LEFT_BUTTON))
        {
            if(device.usb_state==Device::usbState::Query)
            {
                Device::buzz();
                device.usb_state=Device::usbState::Charging;
                device.notificationHandler->drawUSBQuery();
                if(device.state==Device::State::Reading) reader->openPage();
                else if(device.state==Device::State::Notes) NoteEditor::instance().redraw();
                else menuHandler->drawMenu();
                Device::buzz();
                continue;
            }
            else if(device.state==Device::State::Menu)
            {
                menuHandler->leftPageAction();
            }
            else if(device.state==Device::State::Reading)
            {
                reader->leftPageAction();
            }
            else if(device.state==Device::State::simpleReader)
            {
                simpleReader->leftPageAction();
            }
        }
        if(device.buttonFires(MIDDLE_BUTTON))
        {
            if(device.usb_state==Device::usbState::FileTransfer || device.usb_state==Device::usbState::Query)
            {

            }
            else if(device.state==Device::State::Menu)
            {
                menuHandler->middleButtonAction();
            }
            else if(device.state==Device::State::Reading)
            {
                reader->middleButtonAction();
            }
            else if(device.state==Device::State::simpleReader)
            {
                simpleReader->middleButtonAction();
            }
        }
        if(device.buttonFires(ARROW_UP_BUTTON))
        {
            if(device.usb_state==Device::usbState::Query)
            {
                continue;
            }
            else if(device.state==Device::State::Menu)
            {
                menuHandler->upButtonAction();
            }
            else if(device.state==Device::State::Reading)
            {
                reader->upButtonAction();
            }
        }
        if(device.buttonFires(ARROW_DOWN_BUTTON))
        {   
            ESP_LOGI("MAIN", "Main loop button press");
            if(device.usb_state==Device::usbState::Query)
            {
                continue;
            }
            else if(device.state==Device::State::Menu)
            {
                menuHandler->downButtonAction();
            }
            else if(device.state==Device::State::Reading)
            {
                reader->downButtonAction();
            }
        }
        if(device.buttonFires(PAGE_RIGHT_BUTTON))
        {
            if(device.usb_state==Device::usbState::Query)
            {
                Device::buzz();
                device.usb_state=Device::usbState::FileTransfer;
                if(device.state==Device::State::Notes) NoteEditor::instance().save(); // before the card goes to the computer
                device.notificationHandler->drawUSBQuery();
                device.state=Device::State::USB_FileTransfer;
                Device::buzz();
            }
            else if(device.state==Device::State::Menu)
            {
                menuHandler->rightPageAction();
            }
            else if(device.state==Device::State::Reading)
            {
                reader->rightPageAction();
            }
            else if(device.state==Device::State::simpleReader)
            {
                simpleReader->rightPageAction();
            }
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
                if(!gpio_get_level(PAGE_RIGHT_BUTTON) || esp_timer_get_time() - waitingSince > 10LL * 60 * 1000000) break;
                vTaskDelay(10);
            }
            if(!cabled) {
                while(!gpio_get_level(PAGE_RIGHT_BUTTON)) vTaskDelay(10); // until Exit is let go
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

    vTaskDelete(NULL);  
}

// Draw the notice the reboot task asked for, from the task that drives the panels.
static void serveRebootNotice()
{
    if(!rebootNoticeRequested) return;
    rebootNoticeRequested = false;
    Device &device = Device::getInstance();
    device.notificationHandler->drawNotification(rebootNotices[rebootNotice].text);
    device.renderer->epd.waitForRefresh();
    ESP_LOGI(TAG, "reboot notice: %s", rebootNotices[rebootNotice].name);
    rebootNoticeShown = true;
}

// Reboot into the ROM bootloader when the host sets 1200 baud (the Arduino "1200 bps
// touch"), so new firmware can be flashed without holding the joystick while plugging in.
// A notice the host named is drawn first, if the main loop or the boot question draws it
// within a few seconds; the reboot does not wait longer, so a busy or wedged firmware is
// still reached.
static void rebootToBootloader(void *param)
{
    vTaskDelay(pdMS_TO_TICKS(100)); // let TinyUSB finish the host's control transfer
    if(rebootNotice >= 0)
    {
        rebootNoticeShown = false;
        rebootNoticeRequested = true;
        for(int i = 0; i < 40 && !rebootNoticeShown; i++) vTaskDelay(pdMS_TO_TICKS(100));
    }
    // Leave the bus first, so the host sees the firmware's device go: handed straight to the
    // USB-Serial/JTAG controller, the pull-up never drops, and the host keeps talking to a
    // device that is gone without ever finding the ROM bootloader's.
    tud_disconnect();
    vTaskDelay(pdMS_TO_TICKS(200));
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
}

static void printSdDiagnostics(void *param)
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

static void printEarlyScreen(void *param)
{
    printf("screen: {\"mode\":\"%s\"}\n", Device::getInstance().usb_state == Device::usbState::Query ? "question" : "starting");
    vTaskDelete(NULL);
}

// Answer "status" with one line a host can read: whether the main loop runs, the state, the
// USB state ("question" while asking whether to charge or connect), the web server and
// calibre's connection, and the firmware's version. It is answered outside the main loop, so
// a host learns why the main loop does not answer other commands.
static void printStatus(void *param)
{
    Device &device = Device::getInstance();
    static const char *const states[] = {"reading", "menu", "transfer", "manual", "notes"};
    static const char *const usb[] = {"none", "question", "charging", "transfer"};
    printf("status: phase=%s state=%s usb=%s web=%s calibre=%s version=%s\n",
           mainLoopRunning ? "running" : "starting", states[(int)device.state], usb[(int)device.usb_state],
           WebServer::running() ? "on" : "off", Calibre::running() ? "on" : "off",
           esp_app_get_description()->version);
    vTaskDelete(NULL);
}
// Handle lines the host sends on the console port. "press NAME" queues a press, with NAME
// one of pageleft, pageright, up, down, left, right, and middle (the joystick's center).
// "show NAME" asks the main loop for a notice, "chapter N" for a chapter of the book, "open
// PATH" for a book by its path on the card, "library" for the books' paths, titles, and
// authors, one line each, and
// "wifi scan" for a list of the networks in range ("wifi examples on" shows example networks
// in the menus instead, for pictures of them). "panels off" stops driving the panels,
// so tests run without waiting for them, and "panels on" drives them again.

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
static HeapRun heapRuns[600];
static size_t heapRunCount;

static bool heapMapBlock(walker_heap_into_t heap, walker_block_info_t block, void *data)
{
    intptr_t at = (intptr_t)block.ptr;
    bool gap = !block.used && block.size >= 16384;
    HeapRun *run = heapRunCount ? &heapRuns[heapRunCount - 1] : nullptr;
    if(gap || !run || run->free)
    {
        if(heapRunCount == sizeof heapRuns / sizeof heapRuns[0]) return false;
        run = &heapRuns[heapRunCount++];
        *run = {at, at, 0, 0, gap};
    }
    run->end = at + block.size;
    run->blocks++;
    if(block.used || gap) run->bytes += block.size;
    return true;
}

static void heapCommand(void *param)
{
    const char *what = (const char *)param;
    if(strcmp(what, "map") == 0)
    {
        heapRunCount = 0;
        heap_caps_walk(MALLOC_CAP_SPIRAM, heapMapBlock, nullptr);
        for(size_t i = 0; i < heapRunCount; i++)
            printf("heap map: %s %08x-%08x %u blocks %u bytes\n", heapRuns[i].free ? "free" : "used",
                   (unsigned)heapRuns[i].start, (unsigned)heapRuns[i].end, (unsigned)heapRuns[i].blocks, (unsigned)heapRuns[i].bytes);
        printf("heap map: end, %u free, largest %u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    }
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

static void cdcReceived(int itf, cdcacm_event_t *event)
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
            // While the device asks at boot whether to charge or connect, the main loop has not
            // started and the library is not loaded, so the commands it serves are answered here
            // at once, telling the host why, rather than left for whenever someone answers.
            if(!mainLoopRunning && Device::getInstance().usb_state == Device::usbState::Query &&
               (strncmp(line, "open ", 5) == 0 || strcmp(line, "library") == 0 ||
                strncmp(line, "chapter ", 8) == 0 || strncmp(line, "show ", 5) == 0 ||
                strcmp(line, "wifi scan") == 0 || strncmp(line, "fetch ", 6) == 0))
            {
                ESP_LOGI(TAG, "%s: answer the USB question first", line);
                continue;
            }
            if(strncmp(line, "open ", 5) == 0)
            {
                strlcpy(openRequest, line + 5, sizeof openRequest);
                openRequested = true;
                continue;
            }
            if(strcmp(line, "library") == 0)
            {
                libraryRequested = true;
                continue;
            }
            if(strncmp(line, "chapter ", 8) == 0)
            {
                chapterRequested = atoi(line + 8);
                continue;
            }
            if(strcmp(line, "screen") == 0)
            {
                if(mainLoopRunning && Device::getInstance().usb_state != Device::usbState::Query) screenRequested = true;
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
                NoteEditor::instance().console(line);
                continue;
            }
            if(strncmp(line, "bt ", 3) == 0)
            {
                // Bluetooth's commands start and stop the radio, which takes a moment, so each
                // runs in a task of its own rather than in the USB callback.
                xTaskCreate([](void *command) {
                    Bluetooth::console((const char *)command);
                    free(command);
                    vTaskDelete(NULL);
                }, "btConsole", 6144, strdup(line + 3), 5, NULL);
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
            if(strncmp(line, "show ", 5) == 0)
            {
                strlcpy(showRequest, line + 5, sizeof showRequest);
                showRequested = true;
                continue;
            }
            if(strncmp(line, "press ", 6) != 0) continue;
            bool known = false;
            for(const auto &button : buttons)
                if(strcmp(line + 6, button.name) == 0) {
                    Device::getInstance().queueButton(button.pin, true);
                    known = true;
                }
            ESP_LOGI(TAG, "%s: %s", line, known ? "queued" : "no such button");
        }
    }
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
}

void buttonPoller(void *param) //the buttonpoller runs on a different core from the main task, it reads buttons async
{
    while(true)
    {
        Device::getInstance().pollButtons();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}



// Normal mode's USB device: the console and the 9P file server, each a CDC ACM port. File
// transfer mode (usbMassStorage.cpp) is a device of its own, so the mass storage interface
// ESP-IDF's default descriptor would add here is left out: with it, two CDC ports would need
// six IN endpoints, and the ESP32-S3 has five, EP0's included.
enum { ITF_CONSOLE, ITF_CONSOLE_DATA, ITF_FILES, ITF_FILES_DATA, ITF_COUNT };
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
    .bcdDevice = 0x0100,
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};
static const uint8_t usbConfiguration[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0, TUD_CONFIG_DESC_LEN + 2 * TUD_CDC_DESC_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    TUD_CDC_DESCRIPTOR(ITF_CONSOLE, 4, 0x81, 8, 0x02, 0x82, 64),
    TUD_CDC_DESCRIPTOR(ITF_FILES, 5, 0x83, 8, 0x04, 0x84, 64),
};
static const char *usbStrings[] = {
    (const char[]){0x09, 0x04}, // English
    "Diptyx",
    "Diptyx E-reader",
    "123456",
    "Diptyx serial debug",
    "Diptyx files",
};

extern "C" void app_main(void)
{
#ifdef CONFIG_HEAP_TRACING
    // The trace's records first, at the bottom of PSRAM, so they don't split the heap they measure
    heapTraceRecords = (heap_trace_record_t *)heap_caps_calloc(HEAP_TRACE_RECORDS, sizeof(heap_trace_record_t), MALLOC_CAP_SPIRAM);
    if(heapTraceRecords) heap_trace_init_standalone(heapTraceRecords, HEAP_TRACE_RECORDS);
#endif
    Bluetooth::setKeyHandler(bluetoothKey);
    // While a note is open, the editor takes every key; while the keyboard panel is open, the
    // main loop types them into it; otherwise keys stand for the buttons.
    textKeys = xQueueCreate(32, sizeof(Bluetooth::KeyEvent));
    Bluetooth::setEventHandler([](const Bluetooth::KeyEvent &event) {
        if (NoteEditor::instance().queueKey(event)) return true;
        Device &device = Device::getInstance();
        if (device.state == Device::State::Menu && device.menuHandler && device.menuHandler->typingText()) {
            xQueueSend(textKeys, &event, 0);
            return true;
        }
        return false;
    });
    //startup procedure:
    //configure the power pin, rumble, and status led
    //power pin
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
        gpio_hold_dis(GPIO_NUM_38);
        gpio_reset_pin(GPIO_NUM_38);
        gpio_set_direction(GPIO_NUM_38, GPIO_MODE_OUTPUT);
        gpio_set_level(GPIO_NUM_38, 0);
        while(true) vTaskDelay(portMAX_DELAY);
    }
    gpio_reset_pin(GPIO_NUM_38);
    gpio_set_direction(GPIO_NUM_38, GPIO_MODE_OUTPUT);
    gpio_set_level(GPIO_NUM_38, 1);
    gpio_hold_en(GPIO_NUM_38);
    //gpio_deep_sleep_hold_en();

    //led pin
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
    ESP_LOGI(TAG, "USB initialization");
    tinyusb_config_t tusb_cfg = TINYUSB_DEFAULT_CONFIG();
    tusb_cfg.phy.self_powered = true;
    tusb_cfg.phy.vbus_monitor_io = GPIO_NUM_16;
    tusb_cfg.descriptor.device = &usbDevice;
    tusb_cfg.descriptor.full_speed_config = usbConfiguration;
    tusb_cfg.descriptor.string = usbStrings;
    tusb_cfg.descriptor.string_count = sizeof usbStrings / sizeof usbStrings[0];
    ESP_ERROR_CHECK(tinyusb_driver_install(&tusb_cfg));
    tinyusb_config_cdcacm_t acm_cfg = {
        .cdc_port = TINYUSB_CDC_ACM_0,
        .callback_rx = cdcReceived,
        .callback_line_coding_changed = cdcLineCodingChanged,
    };
    ESP_ERROR_CHECK(tinyusb_cdcacm_init(&acm_cfg));
    ESP_ERROR_CHECK(tinyusb_console_init(TINYUSB_CDC_ACM_0));
    Ninep::start();
    ESP_LOGI(TAG, "USB initialization DONE");
    ESP_LOGI(TAG, "booting");
    ESP_ERROR_CHECK(nvs_flash_init());
    Wifi::restoreClock(); // the clock is no earlier than when it was last set


    //start the app tasks
    xTaskCreatePinnedToCore(main_task, "main_task", 70000, NULL, 5, NULL, 1);
    xTaskCreatePinnedToCore(buttonPoller, "buttonPoller", 5000, NULL, 5, NULL, 0);
}