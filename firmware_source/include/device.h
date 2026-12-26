// Device stores global information and variables
#pragma once
#include <string>
#include "board.h"
#include "reader.h"
#include "bookHandler.h"
#include "spacing.h"
#include "notificationHandler.h"
#include "menuHandler.h"
#include "SDCard.h"

#define PAGE_LEFT_BUTTON GPIO_NUM_5
#define ARROW_LEFT_BUTTON GPIO_NUM_1
#define MIDDLE_BUTTON GPIO_NUM_0
#define ARROW_UP_BUTTON GPIO_NUM_2
#define ARROW_DOWN_BUTTON GPIO_NUM_3
#define ARROW_RIGHT_BUTTON GPIO_NUM_4
#define PAGE_RIGHT_BUTTON GPIO_NUM_6
#define USB_POWER_TRIGGER GPIO_NUM_15
#define B_SENSE_CTRL GPIO_NUM_43 

extern gpio_num_t button_pins[];
#define NUM_BUTTONS 7

// The time zones the clock can show, each with its POSIX TZ rule, which handles daylight
// saving time, and the time zone database names it stands for, separated by spaces. The
// first, Automatic, uses the zone the network last gave by DHCP.
struct TimeZone {
    const char *name;
    const char *rule;
    const char *names;
};
extern const TimeZone TIME_ZONES[];
extern const int TIME_ZONE_COUNT;

// Where words are broken at the ends of lines (RenderSettings::hyphenation): always, by the
// language's patterns unless the book's CSS says hyphens: none; as the book's CSS says, which
// by CSS's default breaks words only at the soft hyphens a book holds; or never.
enum Hyphenate { HYPHENATE_ALWAYS, HYPHENATE_BOOK, HYPHENATE_OFF };
// Where a chapter that does not say begins: on the next page, either screen, as CSS breaks a
// page; or on a new spread, its left screen, as the device always did.
enum ChapterStart { CHAPTERS_NEXT_PAGE, CHAPTERS_NEW_SPREAD };

class Device {
public:
    // Nested struct for global settings
    struct RenderSettings {
        int marginsHorizontal = 4 * SPACING_ONE; // points at each side
        int marginsVertical = 4 * SPACING_ONE; // points above and below
        int fontSize = 1;
        int fontBold = 0;
        int fontFamily = 0;
        int fontPoints = 0; // the font's size in pixels per em
        int lineHeight = 1 << 8; // a factor on books' line heights (8 fraction bits); 1, as the book sets them
        int paragraphSpacing = -1; // space between paragraphs in lines, or negative to follow the book
        int paragraphIndent = -1; // first-line indent of each paragraph in em, or negative to follow the book
        int fontUsage = 1; // the text set in the reader's font, rather than the book's (FontHandler::Usage)
        int hyphenation = 0; // HYPHENATE_ALWAYS, HYPHENATE_BOOK (the book's hyphens), or HYPHENATE_OFF
        int chapterStart = CHAPTERS_NEXT_PAGE; // where a chapter that does not say begins (ChapterStart)
    };

    struct DeviceSettings {
        int displayRefresh = 5;
        int buzzerEnabled = 1;
        int buzzerIntensity = 5;
        int nightMode = 0;
        int displayBattery = 1;
        int standbyTimeout = 10;
        int standbyScreen = 1;
        int sunlightMode = 0;
        int showPagePercentage = 0;
        int storeDataOnSD = 1;
        int smartImageDetect = 0;
        int standbyShutdown = 7;
        int timeZone = 0;     // an index into TIME_ZONES; 0 is Automatic
        int sunlightFullRefresh = 0;
        int vcomLeft = 23;
        int vcomRight = 23;
        // A second press within this many ms is a double press; 0: off. The page buttons'
        // window is longer: a turn takes a second to show, so two meant as turns are not so
        // quick, and the buttons are stiffer, with longer travel. The joystick steps through
        // menus a press every few hundred ms, which a longer window would take for jumps.
        int doubleTapMs = 500;          // the page buttons
        int doubleTapJoystickMs = 250;  // the joystick
        int doubleTapWindow(int pin) const;
        int menuPixels = boardPixels(15);  // the menu text size, in pixels per em (8 pt)
        int menuFont = -1;    // the family index of the interface text, -1 until set (Vera Sans); saved by name
        int repeatDelay = 500; // milliseconds a button is held before it repeats, 0 for never
        int repeatInterval = 200; // milliseconds between repeats
        int bluetooth = 0;     // keyboards and remotes: Bluetooth starts at boot when on
        int bluetoothIdle = 0;  // minutes without a key before Bluetooth stops (0: never)
        BookSortingMethod bookSortingMethod = BookSortingMethod::Author;
        BookOrder bookOrder = BookOrder::Series;   // an author's or a folder's books
    };

    // Access the singleton instance
    static Device& getInstance() {
        static Device instance;
        return instance;
    }

    // Delete copy/move to ensure single instance
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;
    Device(Device&&) = delete;
    Device& operator=(Device&&) = delete;

    // Example state variables
    enum class State {
        Reading,
        Menu,
        USB_FileTransfer,
        retiredManual,  // upstream's manual reader: a saved state of it opens the manual in the reader
        Notes
        };

    enum class usbState {
        Unconnected,
        Charging,
        FileTransfer
    };
    State state = State::Menu;
    usbState usb_state = usbState::Unconnected;

    // Global settings instance
    RenderSettings renderSettings;
    DeviceSettings deviceSettings;
    Reader *reader = nullptr;
    MenuHandler *menuHandler = nullptr;
    BookHandler *bookHandler = nullptr;
    Renderer *renderer = nullptr;
    NotificationHandler *notificationHandler = nullptr;
    SDCard *sd = nullptr;
    bool safeBoot = false;

    std::string activeBookPath; //active book is the book that is now opened, which can also be the manual
    std::string recentBookPath; //recent book is the book that will be displayed under 'open recent', which is never the manual
    // The room each is given at startup without PSRAM (loadAppState).
    static constexpr size_t PATH_ROOM = 256;
    
    volatile int buttonStates[7] = {0};
    volatile int buttonLatchedStates[7] = {0};
    // Input events, in the order they happened: the buttons' changes (the input task's,
    // debounced), the console's presses, and keys going down and up, from a Bluetooth keyboard
    // or the console's "key" and "type". Each has a number, for the log, and the time it
    // happened. The main loop takes them in order (latchQueued), one press at a time, as the
    // actions take them, so presses made while the device is busy are each acted on rather
    // than run together, and a key is never taken before a press that came first.
    struct ButtonEvent {
        uint32_t number;
        int64_t time;   // microseconds since boot
        uint8_t pin;
        bool down;
        bool jump;      // a press that jumps a page, as a double press does (Page Up, Page Down)
        bool key;       // a key, with its usage page, usage, and modifiers, rather than a pin
        uint16_t page, usage;
        uint8_t modifiers;
        bool text = false;       // a character typed (the soft keyboard's), rather than a key
        uint32_t character = 0;  // its code point
    };
    // Add an event; time 0 is now. When the queue is full, the oldest event is dropped.
    // Returns the event's number.
    uint32_t queueButton(gpio_num_t pin, bool down, bool jump = false, int64_t time = 0);
    uint32_t queueKey(uint16_t page, uint16_t usage, uint8_t modifiers, bool down);
    // A character typed, as the soft keyboard types one, from another task: a keyboard on the
    // computer the simulator runs on, typing in its own layout.
    uint32_t queueText(uint32_t character);
    // The main loop's choice of where a key goes: to what takes keys, or to a button, which it
    // latches (latchPress), returning true. Set once, at startup.
    bool (*keyDispatcher)(const ButtonEvent &event) = nullptr;
    // Latch a press of pin, as the event number (a button's, or a key's that stands for it)
    // that happened at time.
    void latchPress(gpio_num_t pin, bool jump, uint32_t number, int64_t time);
    // The number of the last press latched, which "ready" reports once its action is done, so
    // a host waits for its own press rather than for whatever finished last.
    uint32_t lastPress = 0;
    // How many presses have been latched or taken, for the idle time before standby, which a
    // press starts again (lastPress may not change: the first press is number 0).
    uint32_t pressesTaken = 0;
    // Take the oldest queued press of pin, for a wait outside the main loop.
    bool takeQueuedPress(gpio_num_t pin);
    // Drop the queued events.
    void clearQueuedButtons();
    // Take the queued events in order, from the main loop alone: a key goes where the key
    // dispatcher sends it, and the next press is latched, if no press is latched and presses
    // are not held back; a key that stands for a button latches it, and ends the taking.
    void latchQueued();
    int64_t buttonDoneAt[7] = {0}; // microseconds, when each button's last action finished
    int64_t buttonStartAt[7] = {0}; // microseconds, when its last repeat started
    int buttonRepeats[7] = {0};    // repeats since the button went down
    bool buttonPending[7] = {false}; // its action ran in this pass of the main loop
    // Whether a button's action should run. It runs on a new press, and while the button is
    // held, first the repeat delay after the first action finished (a redraw can take longer
    // than the delay), then each repeat interval after the previous repeat started.
    bool buttonFires(gpio_num_t pin);
    // How far the action buttonFires last allowed should move a long list: one item for a
    // press, REPEAT_STEPS for each repeat while held. A fixed step a redraw, however long the
    // redraws take, is predictable, and what is shown is where the selection is.
    static const int REPEAT_STEPS = 5;
    int actionSteps = 1;
    // Whether the list a repeating button moves through is long enough (more than
    // LONG_LIST entries) for the fast refresh and value skipping. The action sets it.
    static const int LONG_LIST = 9;
    bool longList = false;
    int listSteps(int entries) { longList = entries > LONG_LIST; return longList ? actionSteps : 1; }
    // Called at the top of each pass of the main loop, once the last actions have finished.
    bool finishButtonActions(); // true when an action ran since the last call
    // Whether a button (or a key standing for one) is held down.
    bool buttonHeld();
    // Hold a button down, or let it go, for a key of a Bluetooth keyboard that stands for it,
    // so a held key repeats as the button does.
    void holdButton(gpio_num_t pin, bool held)
    {
        if (pin < 0 || pin >= 7) return;
        heldByKey[pin] = held;
        buttonStates[pin] = buttonDown[pin] || held;
    }
    volatile bool heldByKey[7] = {false};
    // After a slow redraw during a repeat, count the next step's intervals from now, so the
    // step does not skip for the time the redraw took.
    void restartRepeatTiming();
    // Whether a button has repeated and its release has not been seen yet.
    bool repeatUnfinished();

    // // Example methods
    // void turnOn() { state = State::Active; }
    // void turnOff() { state = State::Off; }
    // void resetSettings() { settings = Settings(); }
    // Startup is still making progress (main.cpp's stall deadline starts over); called at
    // each step of startup and as its progress bars move.
    // Startup advanced (a step done, a progress bar moved), named when step is given: it
    // restarts the startup deadline, and "status" reports it as startup=STEP:COUNT.
    static void startupProgress(const char *step = nullptr);
    static void buzz() {
#if !defined(DIPTYX_X3_HARDWARE)   // the X3 has no buzzer
        if(!Device::getInstance().deviceSettings.buzzerEnabled) return;
        gpio_set_level(GPIO_NUM_47, 1);
        vTaskDelay(Device::getInstance().deviceSettings.buzzerIntensity);
        gpio_set_level(GPIO_NUM_47, 0);
#endif
    }

    static void dubbleBuzz()
    {
        Device::buzz();
        vTaskDelay(20);
        Device::buzz();
    }

    static void waitForDisplays(); // let a refresh in flight finish before cutting power
#if defined(DIPTYX_X3_HARDWARE)
    // The X3 has no power latch: off is deep sleep, which its power button (GPIO3, low when
    // pressed) wakes from, a wake being a start afresh.
    static void shutdown();
#else
    static void shutdown() {
        waitForDisplays();
        gpio_hold_dis(GPIO_NUM_38); //disable the hold on the power pin
        gpio_set_level(GPIO_NUM_38, 0); //set the led and power to low
        gpio_set_level(GPIO_NUM_48, 0);
        while(gpio_get_level(GPIO_NUM_42)) //this loops if the button is still being pressed
        {
            vTaskDelay(1);
        }
        vTaskDelay(pdMS_TO_TICKS(500));
        while(!gpio_get_level(GPIO_NUM_42)) //this loops when the button has been released
        {
            vTaskDelay(1);
        }
        // Still running, so on USB power, which the latch does not cut: a tap of the button
        // starts the device again, as a tap powers it on from battery (30 ms, past bounce).
        int64_t pressedAt = 0;
        while(true)
        {
            if(!gpio_get_level(GPIO_NUM_42)) pressedAt = 0;
            else if(!pressedAt) pressedAt = esp_timer_get_time();
            else if(esp_timer_get_time() - pressedAt >= 30000) esp_restart();
            vTaskDelay(pdMS_TO_TICKS(10));
        }

    };
#endif
    void saveAppState();
    void loadAppState();
    void errorBlinkLED(int count);
    void displayOffScreen(std::string message);
    void configureButtons();
    void clearButtonLatches();
    // Hold back new presses for duration microseconds; they are latched when it ends. A
    // longer hold already in place is kept.
    void setLatchTimeOut(int duration);
    // Whether the clock has been set, by NTP, or restored at boot from when it last was.
    bool clockSet();
    // The local time to the minute, such as "2:21 PM", in the time zone setting, or the
    // network's; an empty string when the clock has not been set or no time zone is known.
    std::string clockText();
    // Idle past the standby timeout with the radios off, the page stays up until deep sleep
    // (main.cpp's standby), the menus showing "Standby" where their clock goes, which stops
    // so the device need not wake each minute for it. A press ends it.
    bool resting = false;
    // t in the device's time zone (Time zone, or the network's or the mounting computer's
    // for Automatic), without the C library's zone, which stays UTC so the card's FAT times
    // are UTC whatever is shown (localTime.h); false, with out in UTC, when no zone is known.
    bool localTime(time_t t, struct tm &out);
    // Hold back presses for duration microseconds from now, ending any longer hold.
    void resetLatchTimeOut(int duration);
    void pollButtons();
    // Have the input task read the buttons again and arm their interrupts for where they
    // are, after something else (standby) has set the pins' wakeup levels.
    void rearmButtons();
    // Whether the input task is reading changes the main loop must not sleep through.
    static bool inputSettlingNow();
    // Wait, in the main loop, until an input event is queued or something calls wake (the
    // console, after a line), or at most microseconds; a negative wait has no limit.
    static void waitForInput(int64_t microseconds);
    static void wake();
    void monitorDoubleTap(int buttonPin);
    void clearDoubleTap();
    volatile bool monitoringDoubleTap = false;
    volatile int doubleTapPin = 0;
    int64_t doubleTapStart = 0;
    // When each latched press happened, which may be well before it is acted on, if it came
    // while the device was busy.
    volatile int64_t pressedAt[7] = {0};
    volatile bool doubleTapDetected = false;
    // The jump doubleTapDetected asks for came from Page Up or Page Down on a keyboard, a
    // single press, rather than a double press.
    volatile bool pageKey = false;
    volatile int64_t latchTimeOut = 0; // microseconds since boot
    static constexpr int BUTTON_EVENTS = 64;
    ButtonEvent buttonEvents[BUTTON_EVENTS];
    int buttonEventHead = 0, buttonEventCount = 0;
    uint32_t buttonEventNumber = 0;
    portMUX_TYPE buttonEventLock = portMUX_INITIALIZER_UNLOCKED;
    // Drawing follows input: while the main loop acts on presses and keys (deferDraws), the
    // menus, the reader, and the note editor change their state and record what the screen
    // owes (drawOwed) rather than draw it, and the main loop draws it once no press or key
    // waits and the panels show the last update. Presses that come while the panels update
    // are all taken before the screen is drawn again, which shows where they ended.
    bool deferDraws = false;
    bool drawOwed = false;
    // Draw what is owed, for the current state alone: a menu's owed drawing is dropped once a
    // book is open, say.
    void drawOwedNow();
    // A notice covers the screen: what was owed before it is not drawn over it.
    void dropOwedDraws();
    // Whether a press or a key waits: one latched, or one queued (a release does not count).
    bool pressWaiting();
    // Whether a press waits to be acted on, for work done between presses to give way to.
    bool inputPending() const
    {
        if (buttonEventCount > 0) return true;
        for (int i = 0; i < 7; i++)
            if (buttonLatchedStates[i]) return true;
        return false;
    }
    // Set by the console task when it hands the main loop a request ("screen", "open PATH",
    // "set", and the like), and cleared as the main loop serves them: work done between
    // presses gives way to it as to a press. A chapter counted in the background once held
    // "screen" unanswered for its whole 59 s on the device.
    volatile bool consoleAsked = false;
    bool buttonDown[7] = {false};     // each button's level as the input task last took it
    int64_t buttonEdgeAt[7] = {0};    // when it last changed, to ignore contact bounce

    //Book* recentBook = nullptr;
    //std::string recentBookPath;
    //void pollButtonsLatching();

    int rightButtonState = 1;
    int middleButtonState = 1;
    int leftButtonState = 1;
    int upButtonState = 1;
    int downButtonState = 1;
    int leftPageButtonState = 1;
    int rightPageButtonState = 1;

    void saveSettings();
    void loadSettings();
    void loadFont();
    // Set interface text in the menuFont setting's family.
    void applyMenuFont();
    // The interface's language (Translation), by its tag, kept in NVS apart from the other
    // settings, as it is needed before they are read; "" is English.
    static std::string savedLanguage();
    // Act on the latched presses by the state (src/buttons.cpp); whether a note took input.
    bool dispatchPresses();
    // The button that goes back, for a keyboard's Escape: from a book to its menu, the
    // middle; in the menus, the left page button, or the right where they are mirrored.
    gpio_num_t backButton();
    bool memoryNoticeShown = false;   // the notice that memory ran out, until Close (Page Left)
    // A pass of the main loop threw, most likely for want of memory, and its work was
    // abandoned as it unwound: each board's loop (and the simulator's) calls this.
    static void recoverFromShortage(const char *what) noexcept;
    static void saveLanguage(const std::string &tag);
    // Index the card's fonts again, after fonts arrived or went while the device ran, keeping
    // the book and menu fonts by family name. Returns whether the menu font changed.
    bool rescanFonts();
    void initADC();
    float getBatteryVoltage();
    // The last reading, and the last taken on battery power (on USB the battery reads at its
    // charging voltage), each with when it was taken (esp_timer time; 0 for none), for the
    // console's "status": a measure of drain over a time away from USB.
    float lastVolts = 0, lastBatteryVolts = 0;
    int64_t lastVoltsAt = 0, lastBatteryVoltsAt = 0;
    int getBatteryPercentage();

private:
    // Private constructor
    Device() = default;
};

// Where a key goes, taken by the main loop in its place among the presses (buttons.cpp).
bool dispatchKey(const Device::ButtonEvent &event);
