#include "cacheStats.h"
#include "allocation.h"
#include "bookFontCache.h"
#include "bookFolder.h"
#include "hyphenator.h"
#include "outlineFont.h"
#include "pictureSizes.h"
#include "profile.h"
#include <algorithm>
#include "frame.h"
#include "esp_app_desc.h"
#include <climits>
#include <strings.h>
#include "menuHandler.h"
#include "translation.h"
#include "wifi.h"
#include "webServer.h"
#include <time.h>
#include "htmlParser.h"
#include "pageShowcase.h"
#include "device.h"
#include "esp_log.h"
#include "usbMassStorage.h"
#if !defined(DIPTYX_BOARD_X3)   // the X3 has no USB OTG
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"
#include "tinyusb_console.h"
#include "tinyusb_default_config.h"
#endif
#include "http.h"
#include "opds.h"
#include "mdns.h"
#include "calibre.h"
#include <sys/stat.h>
#include <unistd.h>
#include "cJSON.h"
#include "note.h"
#include "noteEditor.h"
#include "libraryCatalog.h"
#include "engravings.h"

PageShowcase pageShowcase;

// Example networks the menus show in place of those the device sees and knows ("wifi
// examples on" on the console), so pictures of the menus name no one's network. Only what
// the menus show changes; joining still uses the saved networks.
static bool exampleNetworks = false;
// Literals, kept in flash, made networks when shown.
static const struct ExampleNetwork {
    const char *ssid;
    int rssi, channel;
    bool open;
} EXAMPLE_NETWORKS[] = {
    {"Example Home", -46, 6, false},
    {"Example Café", -58, 1, true},
    {"Example Library", -67, 11, false},
    {"Example Neighbor", -81, 6, false},
};

static std::vector<Wifi::Network> exampleNetworkList()
{
    std::vector<Wifi::Network> list;
    for (const ExampleNetwork &n : EXAMPLE_NETWORKS) list.push_back({n.ssid, n.rssi, n.channel, n.open});
    return list;
}

static std::vector<Wifi::KnownNetwork> knownNetworksShown()
{
    if (exampleNetworks) return {{"Example Home", ""}, {"Example Office", ""}};
    return Wifi::knownNetworks();
}

static bool savedNetworkShown(std::string &ssid, std::string &password)
{
    if (exampleNetworks) {
        ssid = "Example Home";
        return true;
    }
    return Wifi::savedNetwork(ssid, password);
}

void MenuHandler::showExampleNetworks(bool on)
{
    build();
    exampleNetworks = on;
    if (on && !wifiNetworks.empty()) wifiNetworks = exampleNetworkList();
    layoutWifiMenu();
    updateWifiShortcut();
}

// Stop the radio, unless the web server or calibre's connection still uses it.
static void releaseRadio()
{
    if (!WebServer::running() && !Calibre::running()) Wifi::stop();
}

// An action that leads somewhere, such as to the manual, marked ❭.
static std::shared_ptr<ActionElement> leading(std::shared_ptr<ActionElement> item)
{
    item->leadsTo = true;
    return item;
}

// The VCOM settings' names, "-0.10V" to "-4.05V", made by the compiler into flash.
static constexpr int VCOM_STEPS = 80;
struct VcomNames {
    char text[VCOM_STEPS][8] = {};
    constexpr VcomNames()
    {
        for (int i = 0; i < VCOM_STEPS; i++) {
            int hundredths = 10 + 5 * i;
            char *s = text[i];
            s[0] = '-';
            s[1] = char('0' + hundredths / 100);
            s[2] = '.';
            s[3] = char('0' + hundredths / 10 % 10);
            s[4] = char('0' + hundredths % 10);
            s[5] = 'V';
        }
    }
};
static constexpr VcomNames VCOM_NAMES;

MenuHandler::MenuHandler(Renderer *renderer)
{
    this->renderer = renderer;
    // A board of one page draws its menus in the frame its pages are drawn in.
    if (BOARD_PAGES == 1) {
        this->leftPageFrameBuffer = boardFrame();
        this->rightPageFrameBuffer = nullptr;
    } else {
        this->leftPageFrameBuffer = (unsigned char*)calloc(FRAME_BYTES,sizeof(unsigned char));
        this->rightPageFrameBuffer = (unsigned char*)calloc(FRAME_BYTES,sizeof(unsigned char));
    }
    // Without PSRAM, the menus are made when first used (build): about 18 KB of items, which
    // reading a book needs more.
    if (BOARD_PSRAM) build();
}

void MenuHandler::release()
{
    if (BOARD_PSRAM || !built) return;
    currentElement.reset();
    mainMenu.reset();
    settingsMenu.reset();
    deviceSettingsMenu.reset();
    readSettingsMenu.reset();
    einkSettingsMenu.reset();
    libraryMenu.reset();
    librarySubMenuElement.reset();
    fontSelectBox.reset();
    fontSizeBox.reset();
    menuFontBox.reset();
    languageBox.reset();
    menuSizeBox.reset();
    favoriteBooksFolder.reset();
    wifiMenu.reset();
    bluetoothMenu.reset();
    librariesMenu.reset();
    notesMenu.reset();
    calibreLibrary.reset();
    catalogMenu.reset();
    decltype(retiredCatalogItems)().swap(retiredCatalogItems);
    wifiShortcut.reset();
    webTransferItem.reset();
    calibreItem.reset();
    cardCheckItem.reset();
    elementBeforeBookSettings.reset();
    fontPicker.reset();
    sentMenu = nullptr;
    menuSent = ~0u;
    shownElement = nullptr;
    owed = Owed::None;
    // The library's top level, kept between visits, is the menus' mode's.
    decltype(catalogTop)().swap(catalogTop);
    catalogTopGeneration = UINT32_MAX;
    built = false;
}

void MenuHandler::build()
{
    if (built) return;
    built = true;
    mainMenu = std::make_shared<MenuElement>(renderer, N_("Diptyx E-reader"),std::string(""));
    libraryMenu = std::make_shared<MenuElement>(renderer, N_("Library"),N_("Open & read books"));
    settingsMenu = std::make_shared<MenuElement>(renderer, N_("Settings"),N_("Edit main settings, render settings, etc."));
    deviceSettingsMenu = std::make_shared<MenuElement>(renderer, N_("Device settings"),N_("Edit device behaviour"));
    readSettingsMenu = std::make_shared<MenuElement>(renderer, N_("Book settings"),N_("Edit the reading experience"));
    einkSettingsMenu = std::make_shared<MenuElement>(renderer, N_("E-ink settings"),N_("Edit E-ink display behaviour"));
    // Their headings, lowercase as the logo's name is set; an item's label in the menu above
    // keeps its capital.
    libraryMenu->title = N_("library");
    settingsMenu->title = N_("settings");
    deviceSettingsMenu->title = N_("device settings");
    readSettingsMenu->title = N_("book settings");
    einkSettingsMenu->title = N_("e-ink settings");
    // A menu short enough for the left page shows an inset on the right: beside a titled
    // menu, the creature by its title (MenuElement's menuInset), and beside the others,
    // their own.


    auto horizontalMarginBox = std::make_shared<ValueElement>(renderer, N_("Horizontal margin"),N_("Distance between text & display edge"),
    std::vector<int> {0,4*SPACING_ONE,8*SPACING_ONE,12*SPACING_ONE,16*SPACING_ONE}, std::vector<Label> {N_("None"),N_("4 pt"),N_("8 pt"),N_("12 pt"),N_("16 pt")},&(Device::getInstance().renderSettings.marginsHorizontal) );

    auto verticalMarginBox = std::make_shared<ValueElement>(renderer, N_("Vertical margin"),N_("Distance between text & display edge"),
    std::vector<int> {0,4*SPACING_ONE,8*SPACING_ONE,12*SPACING_ONE,16*SPACING_ONE}, std::vector<Label> {N_("None"),N_("4 pt"),N_("8 pt"),N_("12 pt"),N_("16 pt")},&(Device::getInstance().renderSettings.marginsVertical));

    auto batteryVoltageBox = std::make_shared<ValueElement>(renderer, N_("Battery indicator"),N_("Show or hide battery indicator"),
    std::vector<int> {0,1}, std::vector<Label> {N_("Off"),N_("On")},&(Device::getInstance().deviceSettings.displayBattery));

    auto lineSpaceBox = std::make_shared<ValueElement>(renderer, N_("Line height"),N_("As the book sets it, or scaled"),
    std::vector<int> {LINE_HEIGHTS[0],LINE_HEIGHTS[1],LINE_HEIGHTS[2],LINE_HEIGHTS[3],LINE_HEIGHTS[4],LINE_HEIGHTS[5],LINE_HEIGHTS[6]}, std::vector<Label> {"90%",N_("As book"),"110%","125%","150%","175%","200%"},&(Device::getInstance().renderSettings.lineHeight));

    auto paragraphSpacingBox = std::make_shared<ValueElement>(renderer, N_("Paragraph spacing"),N_("Space between paragraphs"),
    std::vector<int> {-1,0,SPACING_ONE/4,SPACING_ONE/2,3*SPACING_ONE/4,SPACING_ONE}, std::vector<Label> {N_("As book"),N_("None"),N_("1/4 line"),N_("1/2 line"),N_("3/4 line"),N_("1 line")},&(Device::getInstance().renderSettings.paragraphSpacing));

    auto paragraphIndentBox = std::make_shared<ValueElement>(renderer, N_("Paragraph indent"),N_("First line's indent"),
    std::vector<int> {-1,0,SPACING_ONE,2*SPACING_ONE,3*SPACING_ONE}, std::vector<Label> {N_("As book"),N_("None"),N_("1em"),N_("2em"),N_("3em")},&(Device::getInstance().renderSettings.paragraphIndent));

    auto textBoldBox = std::make_shared<ValueElement>(renderer, N_("Default font weight"),N_("Default boldness of text in books"),
    std::vector<int> {0,1}, std::vector<Label> {N_("Auto"),N_("Bold")},&(Device::getInstance().renderSettings.fontBold));

    auto fontUsageBox = std::make_shared<ValueElement>(renderer, N_("Use my font for"),N_("Text in your font rather than the book's"),
    std::vector<int> {0,1,2}, std::vector<Label> {N_("All"),N_("Body"),N_("None")},&(Device::getInstance().renderSettings.fontUsage));
    // Always hyphenates by the language's patterns unless the book's CSS says not to, which
    // departs from CSS's default (only the soft hyphens a book holds) for evener justified text.
    auto hyphenationBox = std::make_shared<ValueElement>(renderer, N_("Hyphenation"),N_("Words broken at the ends of lines"),
    std::vector<int> {HYPHENATE_ALWAYS,HYPHENATE_BOOK,HYPHENATE_OFF}, std::vector<Label> {N_("Always"),N_("Book's choice"),N_("Off")},&(Device::getInstance().renderSettings.hyphenation));

    // Where a chapter begins when its book does not say (break-before: left or right, or its
    // spine's page-spread): on the next page, as CSS breaks a page, or on a new spread.
    auto chapterStartBox = std::make_shared<ValueElement>(renderer, N_("Chapters begin"),N_("Unless the book chooses a side"),
    std::vector<int> {CHAPTERS_NEXT_PAGE,CHAPTERS_NEW_SPREAD}, std::vector<Label> {N_("Next page"),N_("New spread")},&(Device::getInstance().renderSettings.chapterStart));

    auto showPagePercentageBox = std::make_shared<ValueElement>(renderer, N_("Page display"),N_("Page number or percentage"),
    std::vector<int> {1,0}, std::vector<Label> {N_("Percentage"),N_("Number")},&(Device::getInstance().deviceSettings.showPagePercentage));

    auto displayRefreshBox = std::make_shared<ValueElement>(renderer, N_("Full refresh interval"),N_("Fully refresh displays after x pages"),
    std::vector<int> {0,1,2,3,4,5}, std::vector<Label> {"0","1","2","3","4","5"},&(Device::getInstance().deviceSettings.displayRefresh));

    auto buzzerBox = std::make_shared<ValueElement>(renderer, N_("Haptic buzzer"),N_("Buzz on presses and notices"),
    std::vector<int> {0,1}, std::vector<Label> {N_("Off"),N_("On")},&(Device::getInstance().deviceSettings.buzzerEnabled));

    auto buzzerIntensityBox = std::make_shared<ValueElement>(renderer, N_("Buzzer intensity"),N_("Strength of buzzes"),
    std::vector<int> {1,2,3,4,5,6,7,8,9}, std::vector<Label> {"1","2","3","4","5","6","7","8","9"},&(Device::getInstance().deviceSettings.buzzerIntensity));

    auto nightModeBox = std::make_shared<ValueElement>(renderer, N_("Dark mode"),N_("Invert all colors"),
    std::vector<int> {0,1}, std::vector<Label> {N_("Off"),N_("On")},&(Device::getInstance().deviceSettings.nightMode));

    auto sunlightModeBox = std::make_shared<ValueElement>(renderer, N_("Sunlight mode"),N_("Less ghosting in sunlight, but slower"),
    std::vector<int> {0,1}, std::vector<Label> {N_("Off"),N_("On")},&(Device::getInstance().deviceSettings.sunlightMode));

    auto standbyTimeoutBox = std::make_shared<ValueElement>(renderer, N_("Standby timeout"),N_("Minutes idle before standby"),
    std::vector<int> {0,2,5,10,20}, std::vector<Label> {N_("Never"),"2","5","10","20"},&(Device::getInstance().deviceSettings.standbyTimeout));

    auto standbyScreenBox = std::make_shared<ValueElement>(renderer, N_("Standby screen"),N_("What standby shows"),
    std::vector<int> {0,1,2}, std::vector<Label> {N_("None"),N_("Current book"),N_("Custom")},&(Device::getInstance().deviceSettings.standbyScreen));

    auto storeDataOnSDBox = std::make_shared<ValueElement>(renderer, N_("Data storage location"),N_("Location to store book data files"),
    std::vector<int> {0,1}, std::vector<Label> {N_("Internal"),N_("SD")},&(Device::getInstance().deviceSettings.storeDataOnSD));

    auto smartImageDetectBox = std::make_shared<ValueElement>(renderer, N_("Smart image updates"),N_("Limit full screen updates to large images"),
    std::vector<int> {0,1}, std::vector<Label> {N_("Off"),N_("On")},&(Device::getInstance().deviceSettings.smartImageDetect));

     auto sunlightFullRefreshBox = std::make_shared<ValueElement>(renderer, N_("Sunlight mode full refresh"),N_("Force full refresh in sunlight mode"),
    std::vector<int> {0,1}, std::vector<Label> {N_("Off"),N_("On")},&(Device::getInstance().deviceSettings.sunlightFullRefresh));

    auto doubleTapBox = std::make_shared<ValueElement>(renderer, N_("Page button double press"),N_("Twice quickly changes chapter"),
    std::vector<int> {0,333,500,667}, std::vector<Label> {N_("Off"),N_("1/3 s"),N_("1/2 s"),N_("2/3 s")},&(Device::getInstance().deviceSettings.doubleTapMs));
    auto doubleTapJoystickBox = std::make_shared<ValueElement>(renderer, N_("Joystick double press"),N_("Twice quickly jumps a page of a list"),
    std::vector<int> {0,200,250,333}, std::vector<Label> {N_("Off"),N_("1/5 s"),N_("1/4 s"),N_("1/3 s")},&(Device::getInstance().deviceSettings.doubleTapJoystickMs));

    auto standbyShutdownBox = std::make_shared<ValueElement>(renderer, N_("Shutdown timer"),N_("Shutdown after long standby"),
    std::vector<int> {0,1,2,3,7,14,21,28}, std::vector<Label> {N_("disabled"),N_("1 day"),N_("2 days"),N_("3 days"),N_("1 week"),N_("2 weeks"),N_("3 weeks"),N_("4 weeks")},&(Device::getInstance().deviceSettings.standbyShutdown));


    
    // The VCOM voltages, -0.10 V to -4.05 V in steps of 5 mV, named from a table made when
    // the firmware is compiled (VCOM_NAMES): made as it ran, the two settings' 160 names were
    // strings of their own.
    std::vector<int> vcomValues;
    std::vector<Label> vcomNames;
    vcomValues.reserve(VCOM_STEPS);
    vcomNames.reserve(VCOM_STEPS);
    for(int i=0;i<VCOM_STEPS;i++)
    {
        vcomValues.push_back(i);
        vcomNames.push_back(Label::literal(VCOM_NAMES.text[i]));
    }

    auto vcomLeftBox = std::make_shared<ValueElement>(renderer, N_("Vcom voltage left"),N_("Don't edit, refer to the web-docs"),
    vcomValues, vcomNames,&(Device::getInstance().deviceSettings.vcomLeft));

    auto vcomRightBox = std::make_shared<ValueElement>(renderer, N_("Vcom voltage right"),N_("Don't edit, refer to the web-docs"),
    vcomValues, vcomNames,&(Device::getInstance().deviceSettings.vcomRight));

    fontSizeBox = std::make_shared<ValueElement>(renderer, N_("Font size"),N_("Size of the text in books"),
    std::vector<int> {1}, std::vector<Label> {"placeholder"},&(Device::getInstance().renderSettings.fontPoints));
    fontSizeBox->picker = true;

    auto manualButton = leading(std::make_shared<ActionElement>(
    renderer,
    N_("Device Manual"),
    N_("Review the Diptyx manual"),
    [this]() {
        // Read in the reader as any book is, its place kept; leaving it returns here.
        Book *manual = Device::getInstance().bookHandler->manualBook();
        if (manual) openBook(manual);
    }
));

    // The version is shown in the item itself, with where to find its source; chosen, it
    // shows them under the logo, until the next press.
    static const char *SOURCE = "duodecimo.org";
    auto versionButton = std::make_shared<ActionElement>(
    renderer,
    N_("Firmware version"),
    esp_app_get_description()->version,
    []() {
        NotificationHandler *notices = Device::getInstance().notificationHandler;
        notices->drawSplashNotice(&logo_name, nullptr, {{esp_app_get_description()->version, true}, {SOURCE, false}}, 0);
        notices->showSplashNotice();
    },
    SOURCE
);

    auto restoreBookSettingsButton = std::make_shared<ActionElement>(
    renderer,
    N_("Restore book settings"),
    N_("Restore the default book settings"),
    []() {
        Device::getInstance().renderSettings.fontBold = false;
        Device::getInstance().renderSettings.lineHeight = SPACING_ONE;
        Device::getInstance().renderSettings.paragraphSpacing = -1;
        Device::getInstance().renderSettings.paragraphIndent = -1;
        Device::getInstance().renderSettings.fontUsage = 1;
        Device::getInstance().renderSettings.hyphenation = HYPHENATE_ALWAYS;
        Device::getInstance().renderSettings.chapterStart = CHAPTERS_NEXT_PAGE;
        Device::getInstance().renderSettings.marginsVertical = 4 * SPACING_ONE;
        Device::getInstance().renderSettings.marginsHorizontal = 4 * SPACING_ONE;
        Device::getInstance().renderSettings.fontPoints = boardPixels(16);
        Device::getInstance().renderSettings.fontFamily = Device::getInstance().renderer->fontHandler.familyIndex(FontHandler::BUILTIN_FAMILY);
        Device::getInstance().saveSettings();
        
        for(int i=0;i<Device::getInstance().menuHandler->readSettingsMenu->children.size();i++) //and update the values in the settings
        {
        if(Device::getInstance().menuHandler->readSettingsMenu->children[i]->getType()==UIElementType::Value)
        {
            std::static_pointer_cast<ValueElement>(Device::getInstance().menuHandler->readSettingsMenu->children[i])->ReadValue();
        }
    }
        Device::getInstance().menuHandler->drawMenu();
    }
);

auto fileTransferButton = leading(std::make_shared<ActionElement>(
    renderer,
    N_("Transfer files over USB"),
    N_("Enter USB mass storage mode"),
    []() {
        // Enter the main loop's file transfer mode. It waits for a cable.
        Device::getInstance().usb_state = Device::usbState::FileTransfer;
        Device::getInstance().state = Device::State::USB_FileTransfer;
    }
));


    
    auto dropDownTestBox = std::make_shared<DropdownElement>(renderer, N_("Sort by"),
    std::vector<int> {1,0,2}, std::vector<std::string> {N_("Folder"),N_("Author"),N_("Title")},reinterpret_cast<int*>(&(Device::getInstance().deviceSettings.bookSortingMethod)),    []() {Device::getInstance().menuHandler->layoutLibraryMenu();});
    
    //dropdown item for book sorting: author, folder, alphabetic
    //auto librarySettingsBox = std::make_shared<HorizontalActionElement>(renderer, N_("Settings"), []() {});

    librarySubMenuElement = std::make_shared<HorizontalMenuElement>(renderer, std::string("SubMenu"),std::string(""));

    auto recentBookElement = std::make_shared<RecentBookElement>(renderer);
    favoriteBooksFolder = std::make_shared<FavoritesFolderElement>(renderer);

    currentElement = libraryMenu;
    mainMenu->addChild(recentBookElement);

    // The X3's library lists its books by author alone, from the catalog (openCatalogLibrary),
    // so it offers only the order of an author's books.
    if (BOARD_PSRAM) librarySubMenuElement->addChild(dropDownTestBox);
    // TRANSLATORS: the library's choice of how an author's or a folder's books are listed: by
    // title, by when they were published, or with each series' books together, in order.
    auto bookOrderBox = std::make_shared<DropdownElement>(renderer, N_("Books by"),
        std::vector<int> {(int)BookOrder::Title, (int)BookOrder::Date, (int)BookOrder::Series},
        std::vector<std::string> {N_("Title"), N_("Date"), N_("Series")},
        reinterpret_cast<int*>(&(Device::getInstance().deviceSettings.bookOrder)), []() {
            // The Diptyx's folders hold their books in order; the X3's authors read theirs
            // from the catalog as each is entered.
            if (BOARD_PSRAM) Device::getInstance().menuHandler->layoutLibraryMenu();
        });
    librarySubMenuElement->addChild(bookOrderBox);

    mainMenu->addChild(libraryMenu);
    if (BOARD_NOTES) {
        notesMenu = std::make_shared<MenuElement>(renderer, N_("Notes"),
                                                  N_("Write notes with a Bluetooth keyboard"));
        notesMenu->title = N_("notes");
        mainMenu->addChild(notesMenu);
    }
    mainMenu->addChild(settingsMenu);
    // Each made on every board, as the menus update them, but listed only where the board can
    // do what it does (board.h).
    if (BOARD_USB_DRIVE) mainMenu->addChild(fileTransferButton);
    webTransferItem = std::make_shared<ActionElement>(renderer, std::string(), std::string(), [this]() { toggleWebTransfer(); });
    if (BOARD_RADIOS) mainMenu->addChild(webTransferItem);
    calibreItem = std::make_shared<ActionElement>(renderer, std::string(), std::string(), [this]() { toggleCalibre(); });
    if (BOARD_RADIOS) mainMenu->addChild(calibreItem);
    updateCalibreItem();
    librariesMenu = std::make_shared<MenuElement>(renderer, N_("Network libraries"),
                                                  N_("Book catalogs online and nearby"));
    librariesMenu->title = N_("network libraries");
    if (BOARD_RADIOS) mainMenu->addChild(librariesMenu);
    // A catalog is entered from the libraries, and returns to them, without being one of them.
    catalogMenu = std::make_shared<MenuElement>(renderer, N_("Catalog"), std::string());
    catalogMenu->setParent(librariesMenu);
    updateWebTransferItem();
    if (BOARD_ASSETS) mainMenu->addChild(manualButton);
    mainMenu->addChild(versionButton);
    settingsMenu->addChild(readSettingsMenu);
    settingsMenu->addChild(deviceSettingsMenu);
    settingsMenu->addChild(einkSettingsMenu);
    wifiMenu = std::make_shared<MenuElement>(renderer, N_("Wi-Fi"), N_("Join a network"));
    wifiMenu->title = N_("wi-fi");
    if (BOARD_RADIOS) settingsMenu->addChild(wifiMenu);
    bluetoothMenu = std::make_shared<MenuElement>(renderer, N_("Bluetooth"),
                                                  N_("Keyboards and page-turn remotes"));
    bluetoothMenu->title = N_("bluetooth");
    if (BOARD_RADIOS) settingsMenu->addChild(bluetoothMenu);
    updateWifiShortcut();
    layoutFontSelect();
    updateFontSize();
    readSettingsMenu->addChild(fontSizeBox);
    readSettingsMenu->addChild(lineSpaceBox);
    readSettingsMenu->addChild(paragraphSpacingBox);
    readSettingsMenu->addChild(paragraphIndentBox);
    readSettingsMenu->addChild(horizontalMarginBox);
    readSettingsMenu->addChild(verticalMarginBox);
    // The menu font, then its size, as in Book settings. The sizes offered are the menu
    // font's (updateMenuSize).
    // The language of the interface, from the card's translations (/sdcard/locale), each
    // listed by its own name; choosing one restarts, so all the text is made in it.
    {
        std::vector<int> values;
        std::vector<std::string> names;
        const auto &languages = Translation::languages();
        for (int i = 0; i < (int)languages.size(); i++) {
            values.push_back(i);
            names.push_back(languages[i].name);
            if (languages[i].tag == Translation::current()) languageChoice = i;
        }
        languageBox = std::make_shared<ValueElement>(renderer, N_("Language"), N_("The language of the menus"),
                                                     values, names, &languageChoice);
        languageBox->picker = true;
        deviceSettingsMenu->addChild(languageBox);
    }
    menuFontBox = familyPicker(N_("Menu font"), N_("Typeface of the text in menus"), &(Device::getInstance().deviceSettings.menuFont));
    if (BOARD_MENU_FONT) deviceSettingsMenu->addChild(menuFontBox);
    menuSizeBox = std::make_shared<ValueElement>(renderer, N_("Menu text size"),N_("Size of the text in menus"),
    std::vector<int> {boardPixels(15)}, std::vector<Label> {N_("8 pt")}, &(Device::getInstance().deviceSettings.menuPixels));
    menuSizeBox->picker = true;
    deviceSettingsMenu->addChild(menuSizeBox);
    auto repeatDelayBox = std::make_shared<ValueElement>(renderer, N_("Key repeat delay"),N_("Hold time before a button repeats"),
    std::vector<int> {0,300,500,750,1000}, std::vector<Label> {N_("Off"),N_("0.3 s"),N_("0.5 s"),N_("0.75 s"),N_("1 s")},&(Device::getInstance().deviceSettings.repeatDelay));
    deviceSettingsMenu->addChild(repeatDelayBox);
    auto repeatIntervalBox = std::make_shared<ValueElement>(renderer, N_("Key repeat interval"),N_("Time between repeats while held"),
    std::vector<int> {100,200,300,500}, std::vector<Label> {N_("0.1 s"),N_("0.2 s"),N_("0.3 s"),N_("0.5 s")},&(Device::getInstance().deviceSettings.repeatInterval));
    deviceSettingsMenu->addChild(repeatIntervalBox);
    deviceSettingsMenu->addChild(batteryVoltageBox);
    readSettingsMenu->addChild(textBoldBox);
    readSettingsMenu->addChild(fontUsageBox);
    readSettingsMenu->addChild(hyphenationBox);
    readSettingsMenu->addChild(chapterStartBox);
    readSettingsMenu->addChild(showPagePercentageBox);
    // Dark and sunlight modes are the whole device's, in Device settings; they are here too,
    // as the in-book menu opens Book settings, so they can be changed while reading.
    readSettingsMenu->addChild(std::make_shared<ValueElement>(renderer, N_("Dark mode"), N_("Invert all colors"),
        std::vector<int> {0,1}, std::vector<Label> {N_("Off"),N_("On")}, &(Device::getInstance().deviceSettings.nightMode)));
    readSettingsMenu->addChild(std::make_shared<ValueElement>(renderer, N_("Sunlight mode"), N_("Less ghosting in sunlight, but slower"),
        std::vector<int> {0,1}, std::vector<Label> {N_("Off"),N_("On")}, &(Device::getInstance().deviceSettings.sunlightMode)));
    readSettingsMenu->addChild(restoreBookSettingsButton);
    deviceSettingsMenu->addChild(buzzerBox);
    deviceSettingsMenu->addChild(buzzerIntensityBox);
    deviceSettingsMenu->addChild(doubleTapBox);
    deviceSettingsMenu->addChild(doubleTapJoystickBox);
    deviceSettingsMenu->addChild(nightModeBox);
    deviceSettingsMenu->addChild(sunlightModeBox);
    deviceSettingsMenu->addChild(standbyTimeoutBox);
    deviceSettingsMenu->addChild(standbyScreenBox);
    deviceSettingsMenu->addChild(standbyShutdownBox);
    // The zones' names where the table keeps them, in flash: copied, they were 3.6 KB.
    std::vector<int> zones;
    std::vector<Label> zoneNames;
    zones.reserve(TIME_ZONE_COUNT);
    zoneNames.reserve(TIME_ZONE_COUNT);
    for (int i = 0; i < TIME_ZONE_COUNT; i++) {
        zones.push_back(i);
        zoneNames.push_back(Label::literal(TIME_ZONES[i].name));
    }
    deviceSettingsMenu->addChild(std::make_shared<ValueElement>(renderer, N_("Time zone"), N_("For the clock"),
                                                                zones, zoneNames, &(Device::getInstance().deviceSettings.timeZone)));
    deviceSettingsMenu->addChild(storeDataOnSDBox);
    // The remedy for a library or card that looks wrong, and the step after running
    // upstream's firmware: the card checked, space a crash lost freed, and then, on a card
    // with nothing else wrong, every book's record and details read again at a restart. A
    // damaged card is left for a computer to repair, as reading it again would not help.
    cardCheckItem = std::make_shared<ActionElement>(renderer, N_("Check card and library"),
                                                    N_("Free lost space, read every book again"), [this]() {
        Device &device = Device::getInstance();
        device.notificationHandler->drawNotification(N_("Checking the card"));
        CardCheck::Report report;
        std::string why;
        bool ok = CardFs::check(true, report, why);
        ESP_LOGI("MenuHandler", "card check: %s", cardCheckSummary(ok, report, why).c_str());
        if (!ok || report.damaged()) {
            showCardCheck(ok, report, why, true);
            return;
        }
        if (report.freed) {
            device.notificationHandler->drawNotification(cardCheckSummary(ok, report, why));
            vTaskDelay(pdMS_TO_TICKS(3000));
        }
        device.saveAppState();
        device.bookHandler->refreshAtRestart();
        esp_restart();
    });
    deviceSettingsMenu->addChild(cardCheckItem);

    einkSettingsMenu->addChild(displayRefreshBox);
    einkSettingsMenu->addChild(smartImageDetectBox);
    einkSettingsMenu->addChild(sunlightFullRefreshBox);
    einkSettingsMenu->addChild(vcomLeftBox);
    einkSettingsMenu->addChild(vcomRightBox);
    //drawMenu();
    if (!BOARD_PSRAM) updateMenuSize();   // made late, after the start filled the rest
}

std::string MenuHandler::cardCheckSummary(bool ok, const CardCheck::Report &r, const std::string &why)
{
    if (!ok) return Translation::format(_("Not checked: %s"), {why});
    if (r.damaged()) return _("The card is damaged");
    if (!r.lost) return _("The card has no problems");
    char size[32];
    uint64_t bytes = (uint64_t)r.lost * r.clusterBytes;
    if (bytes >= 1024 * 1024) snprintf(size, sizeof size, "%.1f", bytes / 1048576.0);
    else snprintf(size, sizeof size, "%u", (unsigned)(bytes / 1024));
    if (bytes >= 1024 * 1024)
        return Translation::format(r.freed ? _("Freed %s MB lost in a crash") : _("%s MB lost in a crash"), {size});
    return Translation::format(r.freed ? _("Freed %s KB lost in a crash") : _("%s KB lost in a crash"), {size});
}

void MenuHandler::showCardCheck(bool ok, const CardCheck::Report &report, const std::string &why, bool notice)
{
    build();
    cardCheckItem->elementExtraDescription = cardCheckSummary(ok, report, why);
    Device &device = Device::getInstance();
    if (notice && (!ok || report.damaged()) && device.state == Device::State::Menu) {
        device.notificationHandler->drawSplashNotice(ENGRAVING_ERROR_LEFT, ENGRAVING_ERROR_RIGHT,
                                                     {{cardCheckItem->elementExtraDescription, true},
                                                      {_("Repair it from a computer, as the manual describes"), false}},
                                                     0);
        device.notificationHandler->showSplashNotice();
    } else if (currentElement == deviceSettingsMenu && device.state == Device::State::Menu) {
        drawMenu();
    }
}

// Returns the selected item's picker if it is open, else null.
static std::shared_ptr<ValueElement> openPicker(std::shared_ptr<MenuElement> menu)
{
    if(menu->children.empty() || menu->children[menu->selectedChildIndex]->getType()!=UIElementType::Value) return nullptr;
    auto value = std::static_pointer_cast<ValueElement>(menu->children[menu->selectedChildIndex]);
    return value->picker && value->selected ? value : nullptr;
}

// Move an open picker's selection by some steps. It wraps around the ends when the values
// scroll infinitely, and otherwise stops at them.
static void movePicker(ValueElement &value, int step)
{
    int count = value.values.size();
    int index = value.selectedValueIndex + step;
    if(value.infinitescrolling) index = ((index % count) + count) % count;
    value.selectedValueIndex = std::max(0, std::min(index, count - 1));
}

void MenuHandler::upButtonAction() //all this type checking is kinda crazy, and should really be handled by the objects themselves
{
    build();
    if(textEntry) { finishTextEntry(textEntry->up()); return; }
    if(choiceBar) return;
    if (auto menu = std::static_pointer_cast<MenuElement>(currentElement)) {
        if(auto picker = openPicker(menu))
        {
            movePicker(*picker, -Device::getInstance().listSteps(picker->values.size()));
            drawValuePartial();
            return;
        }
        if(menu->children.size()>0 && menu->children[menu->selectedChildIndex]->getType()==UIElementType::HorizontalMenu)
        {
            if(auto horizontalMenu = std::static_pointer_cast<HorizontalMenuElement>(menu->children[menu->selectedChildIndex]))
            {
                if(horizontalMenu->children.size()>0 && horizontalMenu->children[horizontalMenu->selectedChildIndex]->getType()==UIElementType::DropdownSub)
                {
                    auto dropDownElement = std::static_pointer_cast<DropdownElement>(horizontalMenu->children[horizontalMenu->selectedChildIndex]);
                    if(dropDownElement->selected)
                    {
                        if(dropDownElement->selectedValueIndex>0) dropDownElement->selectedValueIndex--;
                        drawMenu();
                        return;
                    }
                }
            }
        }
        // The second of two quick presses (a double press) jumps a page, whether it arrives
        // in the main loop or while the first press's update is drawn.
        if(Device::getInstance().doubleTapDetected)
        {
            bool pageKey = Device::getInstance().pageKey;
            Device::getInstance().clearDoubleTap();
            doubleTapUpAction(pageKey);
            return;
        }
        if(menu->selectedChildIndex>0)
        {
            //if(!this->buzzDisabled) Device::buzz();
            if(menu->children[menu->selectedChildIndex]->getType()==UIElementType::Value)
            {
                std::static_pointer_cast<ValueElement>(menu->children[menu->selectedChildIndex])->selected = false;
                std::static_pointer_cast<ValueElement>(menu->children[menu->selectedChildIndex])->ReadValue();
            }
            int steps = Device::getInstance().listSteps(menu->children.size());
            int index = std::max(0, menu->selectedChildIndex - steps);
            // Skipping stops at the previous page's last item, so each page is seen.
            if(menu->selectedChildIndex >= menu->pageStart && index < menu->pageStart) index = menu->pageStart - 1;
            menu->stepFrom = menu->selectedChildIndex;
            menu->selectedChildIndex = index;
            Device::getInstance().monitorDoubleTap(ARROW_UP_BUTTON);
            drawMenuSelection();
            //if(!this->buzzDisabled) Device::buzz();
        }

    }
}

void MenuHandler::downButtonAction()
{
    build();
    if(textEntry) { finishTextEntry(textEntry->down()); return; }
    if(choiceBar) return;
    if (auto menu = std::static_pointer_cast<MenuElement>(currentElement)) {
        if(auto picker = openPicker(menu))
        {
            movePicker(*picker, Device::getInstance().listSteps(picker->values.size()));
            drawValuePartial();
            return;
        }

        if(menu->children.size()>0 && menu->children[menu->selectedChildIndex]->getType()==UIElementType::HorizontalMenu)
        {
            if(auto horizontalMenu = std::static_pointer_cast<HorizontalMenuElement>(menu->children[menu->selectedChildIndex]))
            {
                if(horizontalMenu->children.size()>0 && horizontalMenu->children[horizontalMenu->selectedChildIndex]->getType()==UIElementType::DropdownSub)
                {
                    auto dropDownElement = std::static_pointer_cast<DropdownElement>(horizontalMenu->children[horizontalMenu->selectedChildIndex]);
                    if(dropDownElement->selected) 
                    {
                        if(dropDownElement->selectedValueIndex < dropDownElement->values.size()-1) dropDownElement->selectedValueIndex++;
                        drawMenu();
                        return;
                    }
                }
            }
        }
        if(Device::getInstance().doubleTapDetected)
        {
            bool pageKey = Device::getInstance().pageKey;
            Device::getInstance().clearDoubleTap();
            doubleTapDownAction(pageKey);
            return;
        }
        if(menu->children.size()!=0 && menu->selectedChildIndex<menu->children.size()-1)
        {
            //if(!this->buzzDisabled) Device::buzz();
            if(menu->children[menu->selectedChildIndex]->getType()==UIElementType::Value)
            {
                std::static_pointer_cast<ValueElement>(menu->children[menu->selectedChildIndex])->selected = false;
                std::static_pointer_cast<ValueElement>(menu->children[menu->selectedChildIndex])->ReadValue();
            }
            int steps = Device::getInstance().listSteps(menu->children.size());
            int index = std::min((int)menu->children.size() - 1, menu->selectedChildIndex + steps);
            // Skipping stops at the next page's first item, so each page is seen.
            if(menu->selectedChildIndex < menu->pageEnd && index >= menu->pageEnd) index = menu->pageEnd;
            menu->stepFrom = menu->selectedChildIndex;
            menu->selectedChildIndex = index;
            Device::getInstance().monitorDoubleTap(ARROW_DOWN_BUTTON);
            drawMenuSelection();
            //if(!this->buzzDisabled) Device::buzz();
        }
    }
}

void MenuHandler::doubleTapDownAction(bool pageKey)
{
    build();
    auto menu = std::static_pointer_cast<MenuElement>(currentElement);
    if (pageKey) menu->pageDown();
    else menu->nextPage();
    drawMenuSelection();
}

void MenuHandler::doubleTapUpAction(bool pageKey)
{
    build();
    auto menu = std::static_pointer_cast<MenuElement>(currentElement);
    if (pageKey) menu->pageUp();
    else menu->prevPage();
    drawMenuSelection();
}

void MenuHandler::middleButtonAction()
{
    build();
    if(textEntry) { textEntry->press(); return; }
    if(choiceBar) {
        int chosen = choiceBar->chosen();
        choiceBar.reset();
        auto done = std::move(choiceDone);
        if(done) done(chosen);
        return;
    }
    if(currentElement->getType()==UIElementType::Menu || currentElement->getType()==UIElementType::Folder)
    {    
        auto menu = std::static_pointer_cast<MenuElement>(currentElement);
        if(menu->children.size() > 0)
        {
            if(menu->children[menu->selectedChildIndex]->getType()==UIElementType::Menu ||
                menu->children[menu->selectedChildIndex]->getType()==UIElementType::Folder)
            {        
                //if(!this->buzzDisabled) Device::buzz();
                if(menu->children[menu->selectedChildIndex]==wifiMenu) refreshWifiMenu();
                if(menu->children[menu->selectedChildIndex]==librariesMenu) openLibraries();
                if(notesMenu && menu->children[menu->selectedChildIndex]==notesMenu) openNotes();
                if(!BOARD_PSRAM && menu->children[menu->selectedChildIndex]==libraryMenu) openCatalogLibrary();
                if(menu->children[menu->selectedChildIndex]==bluetoothMenu) openBluetooth();
                std::static_pointer_cast<MenuElement>(menu->children[menu->selectedChildIndex])->entering();
                this->currentElement = menu->children[menu->selectedChildIndex];
                renderer->epd.forceRefresh();
                drawMenu();
                //if(!this->buzzDisabled) Device::buzz();
            }
            else if(menu->children[menu->selectedChildIndex]->getType()==UIElementType::Action)
            {        
                auto actionElement = std::static_pointer_cast<ActionElement>(menu->children[menu->selectedChildIndex]);
                renderer->epd.forceRefresh();
                actionElement->trigger();
                //if(!this->buzzDisabled) Device::buzz();
            }
            else if(menu->children[menu->selectedChildIndex]->getType()==UIElementType::Book)
            {
                // Center opens a book, as it opens everything else; Right marks favorites.
                auto bookElement = std::static_pointer_cast<BookElement>(menu->children[menu->selectedChildIndex]);
                if(bookElement->book) openBook(bookElement->book);
            }
            else if(menu->children[menu->selectedChildIndex]->getType()==UIElementType::Value)
            {
                //if(!this->buzzDisabled) Device::buzz();
                auto valueElement = std::static_pointer_cast<ValueElement>(menu->children[menu->selectedChildIndex]);
                if(valueElement == fontSelectBox || valueElement == menuFontBox)
                {
                    openFontPicker(valueElement);
                    return;
                }
                if(valueElement->toggles() && !valueElement->selected)
                {
                    valueElement->selectedValueIndex = 1 - valueElement->selectedValueIndex;
                    applyValue(valueElement);
                    renderer->epd.forceRefresh();
                    renderer->epd.takeOwedRefresh();
                    drawMenu();
                    return;
                }
                if(valueElement->selected) 
                {
                    applyValue(valueElement);
                    renderer->epd.forceRefresh();
                    renderer->epd.takeOwedRefresh(); // a confirmed value is looked at, as on the sample page
                }
                valueElement->selected = !valueElement->selected;
                drawMenu();
                //if(!this->buzzDisabled) Device::buzz();
            }
            else if(menu->children[menu->selectedChildIndex]->getType()==UIElementType::HorizontalMenu)
            {
                //if(!this->buzzDisabled) Device::buzz();
                auto menuElement = std::static_pointer_cast<HorizontalMenuElement>(menu->children[menu->selectedChildIndex]);
                
                auto selectedElement = std::static_pointer_cast<UIHorizontalElement>(menuElement->children[menuElement->selectedChildIndex]);
                if(selectedElement->getType()==UIElementType::DropdownSub)
                {
                    auto dropDownElement = std::static_pointer_cast<DropdownElement>(selectedElement);
                    // Opened at the setting's value: the X3 never reads the library's
                    // choices at its start (updateSettingsValues), so it opened at the first.
                    if (!dropDownElement->selected) dropDownElement->ReadValue();
                    dropDownElement->selected = !dropDownElement->selected;
                    if(!dropDownElement->selected) 
                    {
                        dropDownElement->writeValue();
                        Device::getInstance().saveSettings();
                        if(dropDownElement->action) dropDownElement->action();
                    }
                }

                drawMenu();
                //if(!this->buzzDisabled) Device::buzz();
            }
            // else if(menu->children[menu->selectedChildIndex]->getType()==UIElementType::Dropdown)
            // {
            //     //if(!this->buzzDisabled) Device::buzz();
            //     auto dropDownElement = std::static_pointer_cast<DropdownElement>(menu->children[menu->selectedChildIndex]);
            //     if(dropDownElement->selected) 
            //     {
            //         dropDownElement->writeValue();
            //         Device::getInstance().saveSettings();
            //         renderer->epd.forceRefresh();
            //     }
            //     dropDownElement->selected = !dropDownElement->selected;
            //     drawMenu();
            //     //if(!this->buzzDisabled) Device::buzz();
            // }
        }
    }
}

// The font picker's groups (FontHandler::familyGroup), the rest a level further, Other's.
namespace {
using enum FontHandler::FontGroup;
const char *const *const FONT_GROUP_NAMES = FontHandler::GROUP_NAMES;
int fontGroup(const FontHandler::fontFamily &fam) { return FontHandler::familyGroup(fam); }
}

void MenuHandler::openFontPicker(const std::shared_ptr<ValueElement> &value)
{
    build();
    auto settings = currentElement;
    FontHandler &fonts = renderer->fontHandler;
    int current = value->values.empty() ? -1 : value->values[value->selectedValueIndex];
    std::vector<int> members[GROUPS];
    for (int i = 0; i < (int)fonts.families.size(); i++) members[fontGroup(fonts.families[i])].push_back(i);
    for (auto &group : members)
        std::sort(group.begin(), group.end(), [&](int a, int b) {
            return strcasecmp(fonts.families[a].label.c_str(), fonts.families[b].label.c_str()) < 0;
        });

    // Whether entries of these heights fill no more than the screen, both pages, laid out as
    // MenuElement::renderElement lays them out.
    MenuMetrics m = menuMetrics(renderer);
    int room = (EPD_WIDTH - m.statusTop - m.titleHeight - m.line) - m.titleHeight;
    int line = m.line + 2 * m.pad + 1, headed = 2 * (m.line + 2 * m.pad) + 1;   // FontEntryElement's heights
    auto fits = [&](const std::vector<int> &heights) {
        int pages = 1, used = 0;
        for (int h : heights) {
            if (used + h > room) { pages++; used = 0; }
            used += h;
        }
        return pages <= 2;
    };
    auto choose = [this, value, settings](int family) {
        for (size_t i = 0; i < value->values.size(); i++)
            if (value->values[i] == family) value->selectedValueIndex = i;
        applyValue(value);
        currentElement = settings;   // the picker is kept until the next replaces it: this runs in it
        renderer->epd.forceRefresh();
        drawMenu();
    };
    // A level of the picker: units in order, each a group, or several (Other's); every group
    // shown in place under its heading if all fit, else each unit in place while the rest
    // still fit as entries, and the rest as entries leading to levels of their own.
    std::function<std::shared_ptr<MenuElement>(const std::string &, const std::vector<std::vector<int>> &, bool)> level;
    level = [&](const std::string &title, const std::vector<std::vector<int>> &units, bool top)
        -> std::shared_ptr<MenuElement> {
        auto menu = std::make_shared<MenuElement>(renderer, title, "");
        menu->inset = nullptr;
        menu->rules = false;   // the names stand alone, each group under its heading's rule
        std::vector<std::vector<int>> shown;
        for (const auto &unit : units) {
            std::vector<int> groups;
            for (int g : unit) if (!members[g].empty()) groups.push_back(g);
            if (!groups.empty()) shown.push_back(groups);
        }
        auto groupHeights = [&](int g, std::vector<int> &heights) {
            for (size_t i = 0; i < members[g].size(); i++) heights.push_back(i == 0 ? headed : line);
        };
        (void)top;
        std::vector<int> all;
        for (const auto &unit : shown) for (int g : unit) groupHeights(g, all);
        std::vector<bool> inPlace(shown.size(), true);
        bool single = shown.size() == 1 && shown[0].size() == 1;   // pages through, however long
        if (!single && !fits(all)) {
            // In place while they fit with an entry for each unit after; a unit of several
            // groups (Other) only when everything fits, which it did not.
            std::vector<int> heights;
            for (size_t u = 0; u < shown.size(); u++) {
                std::vector<int> trial = heights;
                for (int g : shown[u]) groupHeights(g, trial);
                for (size_t rest = u + 1; rest < shown.size(); rest++) trial.push_back(line);
                inPlace[u] = shown[u].size() == 1 && fits(trial);
                if (inPlace[u]) for (int g : shown[u]) groupHeights(g, heights);
                else heights.push_back(line);
            }
        }
        for (size_t u = 0; u < shown.size(); u++) {
            if (inPlace[u]) {
                for (int g : shown[u])
                    for (size_t i = 0; i < members[g].size(); i++) {
                        int family = members[g][i];
                        auto entry = std::make_shared<FontEntryElement>(renderer, family, fonts.families[family].label,
                                                                        i == 0 && !single ? FONT_GROUP_NAMES[g] : "",
                                                                        [choose, family]() { choose(family); });
                        menu->addChild(entry);
                        if (family == current) menu->selectedChildIndex = menu->children.size() - 1;
                    }
                continue;
            }
            // A unit too long for the page: a level of its own, its groups each a unit there.
            std::vector<std::vector<int>> inner;
            for (int g : shown[u]) inner.push_back({g});
            std::string name = shown[u].size() == 1 ? FONT_GROUP_NAMES[shown[u][0]] : "Other";
            auto sub = level(name, inner, false);
            menu->addChild(sub);
            // (the picker's actions are all FontEntryElements)
            for (const auto &child : sub->children)
                if (child->getType() == UIElementType::Action &&
                    std::static_pointer_cast<FontEntryElement>(child)->family == current)
                    menu->selectedChildIndex = menu->children.size() - 1;
            // A level of one group too long for both pages pages through it, as menus do.
        }
        return menu;
    };
    std::vector<std::vector<int>> units = {{SERIF_TEXT}, {SANS_TEXT},
                                           {MONOSPACE_GROUP, SCRIPT, DISPLAY, SERIF_INCOMPLETE, SANS_INCOMPLETE, BITMAP}};
    fontPicker = level(value->elementName, units, true);
    fontPicker->setParent(settings);
    currentElement = fontPicker;
    renderer->epd.forceRefresh();
    drawMenu();
}

void MenuHandler::applyValue(const std::shared_ptr<ValueElement> &valueElement)
{
    build();
    valueElement->writeValue();
    if(valueElement->valueAdress==&(Device::getInstance().deviceSettings.storeDataOnSD))
    {
        if(Device::getInstance().deviceSettings.storeDataOnSD) Device::getInstance().bookHandler->transferDataToSD();
        else Device::getInstance().bookHandler->transferDataToFlash();
    }
    if(valueElement==menuFontBox)
    {
        Device::getInstance().applyMenuFont();
        updateMenuSize();
    }
    if(valueElement==languageBox)
    {
        const auto &languages = Translation::languages();
        std::string tag = languageChoice > 0 && languageChoice < (int)languages.size() ? languages[languageChoice].tag : "";
        if(tag != (Translation::current() == "en" ? "" : Translation::current()))
        {
            Device::saveLanguage(tag);
            Device::getInstance().saveSettings();
            Translation::use(tag);
            Device::getInstance().notificationHandler->drawNotification(_("Restarting in the language chosen"));
            esp_restart();
        }
        else
        {
            // Chosen again, the language's file is read again, as a translator who has just
            // changed it wants (text the menus kept from before changes as they are made again).
            Translation::use(tag);
            drawMenu();
        }
    }
    if(valueElement->valueAdress==&(Device::getInstance().deviceSettings.bluetooth))
    {
        if(Device::getInstance().deviceSettings.bluetooth) Bluetooth::start();
        else Bluetooth::stop();
        layoutBluetoothMenu();
    }
    // Only the book font's family and size change the font, its sizes, and with them the
    // menus' font. Loaded again for every setting, the font closed its face, which spoiled the
    // menu's gray text, and an on/off value took longer than a second to show on the X3.
    if (valueElement == fontSelectBox || valueElement == fontSizeBox) {
        updateFontSize();
        updateFont();
    }
    Device::getInstance().saveSettings();
}

std::shared_ptr<ValueElement> MenuHandler::findValue(const std::string &name)
{
    build();
    std::shared_ptr<ValueElement> found;
    std::function<void(const std::shared_ptr<UIElement> &)> search = [&](const std::shared_ptr<UIElement> &element) {
        if (found || !element) return;
        if (element->getType() == UIElementType::Value && strcasecmp(element->elementName.c_str(), name.c_str()) == 0) {
            found = std::static_pointer_cast<ValueElement>(element);
            return;
        }
        if (element->getType() == UIElementType::Menu)
            for (auto &child : std::static_pointer_cast<MenuElement>(element)->children) search(child);
    };
    search(mainMenu);
    return found;
}

// The setting of that name, laying out the menus built only when opened (Bluetooth's) if it
// is not found at first.
std::shared_ptr<ValueElement> MenuHandler::findSetting(const std::string &name)
{
    build();
    std::shared_ptr<ValueElement> found = findValue(name);
    if (!found && bluetoothMenu) {
        layoutBluetoothMenu();
        found = findValue(name);
    }
    return found;
}

// The shown menu's selection moved to the item of that name; returns its index, or -1.
int MenuHandler::selectByName(const std::string &name)
{
    build();
    auto menu = std::static_pointer_cast<MenuElement>(currentElement);
    if (!menu || textEntry || choiceBar) return -1;
    for (size_t i = 0; i < menu->children.size(); i++)
        if (menu->children[i]->elementName == name) {
            if (menu->children[menu->selectedChildIndex]->getType() == UIElementType::Value)
                std::static_pointer_cast<ValueElement>(menu->children[menu->selectedChildIndex])->selected = false;
            menu->selectedChildIndex = (int)i;
            drawMenu();
            return (int)i;
        }
    return -1;
}

std::string MenuHandler::valueByName(const std::string &name)
{
    build();
    std::shared_ptr<ValueElement> found = findSetting(name);
    if (!found) return "no such setting";
    found->ReadValue();
    if (found->selectedValueIndex < 0 || found->selectedValueIndex >= (int)found->valueDescriptions.size()) return "";
    return found->valueDescriptions[found->selectedValueIndex];
}

std::string MenuHandler::setByName(const std::string &name, const std::string &value)
{
    build();
    std::shared_ptr<ValueElement> found = findSetting(name);
    if (!found) return "no such setting";
    int index = -1;
    for (size_t i = 0; i < found->valueDescriptions.size() && index < 0; i++)
        if (strcasecmp(found->valueDescriptions[i].c_str(), value.c_str()) == 0) index = i;
    char *end = nullptr;
    long number = strtol(value.c_str(), &end, 10);
    for (size_t i = 0; i < found->values.size() && index < 0 && end && !*end && !value.empty(); i++)
        if (found->values[i] == number) index = i;
    if (index < 0) {
        std::string choices;
        for (auto &choice : found->valueDescriptions) choices += (choices.empty() ? "" : ", ") + choice;
        return "no such value; choose from " + choices;
    }
    found->selectedValueIndex = index;
    applyValue(found);
    updateSettingsValues(); // an item elsewhere for the same setting shows the new value
    return found->valueDescriptions[index];
}

void MenuHandler::rightButtonAction()
{
    build();
    auto menu = std::static_pointer_cast<MenuElement>(currentElement);
    if(menu->selectedChildIndex>=menu->children.size()) return;
    if(menu->children.size()>0 && menu->children[menu->selectedChildIndex]->getType()==UIElementType::HorizontalMenu)
    {
        if(auto horizontalMenu = std::static_pointer_cast<HorizontalMenuElement>(menu->children[menu->selectedChildIndex]))
        {
            if(horizontalMenu->children.size()>0 && horizontalMenu->children[horizontalMenu->selectedChildIndex]->getType()==UIElementType::DropdownSub)
            {
                auto dropDownElement = std::static_pointer_cast<DropdownElement>(horizontalMenu->children[horizontalMenu->selectedChildIndex]);
                if(dropDownElement->selected)
                {
                    dropDownElement->selected = false;
                    dropDownElement->ReadValue();
                    drawMenu();
                    return;
                }
            }
        }
    }
    if(openPicker(menu)) middleButtonAction(); // confirms
    else if(menu->children[menu->selectedChildIndex]->getType()==UIElementType::Value &&
    std::static_pointer_cast<ValueElement>(menu->children[menu->selectedChildIndex])->selected)
    {
        //if(!this->buzzDisabled) Device::buzz();
        auto valueElement = std::static_pointer_cast<ValueElement>(menu->children[menu->selectedChildIndex]);
        if(valueElement->selectedValueIndex<valueElement->values.size()-1 || valueElement->infinitescrolling==true) valueElement->selectedValueIndex++;
        if(valueElement->selectedValueIndex>valueElement->values.size()-1) valueElement->selectedValueIndex-= valueElement->values.size();
        drawValuePartial();
        //if(!this->buzzDisabled) Device::buzz();
    }
    else if(menu->children[menu->selectedChildIndex]->getType()==UIElementType::Book)
    {
        // Right marks a book as a favorite, or removes the mark; Center opens it.
        auto bookElement = std::static_pointer_cast<BookElement>(menu->children[menu->selectedChildIndex]);
        Book *book = bookElement->book;
        if(!book) return; // there is no recent book on a fresh boot
        book->favorite = !book->favorite;
        Device::getInstance().bookHandler->saveBook(book);
        favoriteBooksFolder->initChildren();
        drawMenu();
    }
    else if(notesMenu && currentElement == notesMenu && menu->selectedChildIndex >= 1 &&
            menu->selectedChildIndex - 1 < (int)notePaths.size())
    {
        // Right offers to delete a note, as it marks a book a favorite; Center opens it.
        std::string path = notePaths[menu->selectedChildIndex - 1];
        std::string title = menu->children[menu->selectedChildIndex]->elementName;
        int selected = menu->selectedChildIndex;
        choiceBar = std::make_unique<ChoiceBar>(renderer, leftPageFrameBuffer, Translation::format(_("Delete %s?"), {Renderer::isolated(title)}),
                                                std::vector<std::string> {_("Keep it"), _("Delete it")}, 0);
        choiceDone = [this, path, selected](int chosen) {
            if (chosen == 1) {
                remove(path.c_str());
                ESP_LOGI("MenuHandler", "deleted note %s", path.c_str());
                openNotes();
                notesMenu->selectedChildIndex = std::min<int>(selected, (int)notesMenu->children.size() - 1);
            }
            drawMenu();
        };
        choiceBar->show();
    }
    else if(menu->children[menu->selectedChildIndex]->getType()==UIElementType::HorizontalMenu)
    {
            //if(!this->buzzDisabled) Device::buzz();
            auto element = std::static_pointer_cast<HorizontalMenuElement>(menu->children[menu->selectedChildIndex]);
            if(element->selectedChildIndex < element->children.size()-1) element->selectedChildIndex++;
            drawMenu();
    }
    else middleButtonAction();
}

// What crosses between the modes (Memory::enterMode), in static memory, so a change makes
// and keeps nothing of either: the book to open, and where the menus were left for it. The
// place is the main menu's way down, the item entered at each level by its index and its
// name's hash (a level made again otherwise, or no longer there, ends the way there), and
// the item selected in the menu shown.
namespace {
struct Handoff {
    static const int DEPTH = 8;
    // A book's path, its folders and name: the card's are 100 to 200 bytes. Static memory is
    // the X3's heap too, so a path longer than this is not opened (askChangeToBook says so).
    char path[512] = {};
    enum class Change : uint8_t { None, Book, Menus } owed = Change::None;
    uint8_t depth = 0;
    bool placed = false;   // the place is the menus' (not just the main menu)
    uint16_t index[DEPTH] = {};
    uint32_t hash[DEPTH] = {};
    uint16_t selected = 0;
};
Handoff handoff;
// Set while changeToBook opens the book, which is how every opening goes without PSRAM.
bool changing = false;

uint32_t nameHash(const std::string &name)
{
    uint32_t h = 2166136261u;   // FNV-1a
    for (unsigned char c : name) h = (h ^ c) * 16777619u;
    return h;
}

bool isMenuElement(const std::shared_ptr<UIElement> &element)
{
    return element && (element->getType() == UIElementType::Menu || element->getType() == UIElementType::Folder);
}
}

// The place, from the menu shown up to the main menu.
static void recordPlace(const std::shared_ptr<UIElement> &current, const std::shared_ptr<MenuElement> &top)
{
    handoff.placed = false;
    handoff.depth = 0;
    if (!isMenuElement(current) || !top) return;
    int indexes[Handoff::DEPTH];
    uint32_t hashes[Handoff::DEPTH];
    int depth = 0;
    std::shared_ptr<UIElement> element = current;
    while (element != top) {
        std::shared_ptr<UIElement> parent = element->getParent();
        if (!isMenuElement(parent) || depth == Handoff::DEPTH) return;
        auto &children = std::static_pointer_cast<MenuElement>(parent)->children;
        int at = (int)(std::find(children.begin(), children.end(), element) - children.begin());
        if (at == (int)children.size()) return;
        indexes[depth] = at;
        hashes[depth] = nameHash(element->elementName);
        depth++;
        element = parent;
    }
    for (int i = 0; i < depth; i++) {
        handoff.index[i] = (uint16_t)indexes[depth - 1 - i];
        handoff.hash[i] = hashes[depth - 1 - i];
    }
    handoff.depth = (uint8_t)depth;
    handoff.selected = (uint16_t)std::max(0, std::static_pointer_cast<MenuElement>(current)->selectedChildIndex);
    handoff.placed = true;
}

void MenuHandler::askChangeToBook(const std::string &path)
{
    if (BOARD_PSRAM) { openBookAt(path); return; }
    if (path.size() >= sizeof handoff.path) {
        Device::getInstance().notificationHandler->drawErrorNotification(path, _("This book could not be read."));
        return;
    }
    memcpy(handoff.path, path.c_str(), path.size() + 1);
    handoff.owed = Handoff::Change::Book;
}

void MenuHandler::askChangeToMenus()
{
    if (BOARD_PSRAM) return;
    handoff.owed = Handoff::Change::Menus;
}

void MenuHandler::changeOwed()
{
    Handoff::Change owed = handoff.owed;
    handoff.owed = Handoff::Change::None;
    if (owed == Handoff::Change::Book) changeToBook(handoff.path);
    else if (owed == Handoff::Change::Menus) changeToMenus();
}

// What either mode holds let go, as it ends: the book open (saved first), every book's
// record, the menus' items, the caches, and every face, so the next mode finds the pages
// as startup left them.
static void endMode(MenuHandler &menus)
{
    Device &device = Device::getInstance();
    Reader *reader = device.reader;
    if (reader && reader->book) {
        reader->settle();
        device.bookHandler->saveBook(reader->book);
        reader->close();
    }
    device.bookHandler->saveOwed();
    device.bookHandler->forgetBooks(nullptr);
    menus.release();
    LibraryCatalog::close();
    for (int i = 0; i < 64 && Memory::release(); i++) {}
    device.renderer->fontHandler.closeForMode();
    device.renderer->endMode();
    Hyphenator::forgetAll();
    PictureSizes::shared().endMode();
    BookFolder::endMode();
    HtmlParser::endMode();
    StyleSheet::endMode();
    BookFontCache::endMode();
    ContentParser::forgetPictureShapes();
    OutlineFont::endMode();
    // A face left open is the next mode's dependency: named in the log (Memory::enterMode
    // reports its blocks).
    if (Memory::faces.held()) OutlineFont::report();
}

bool MenuHandler::changeToBook(const char *given)
{
    Device &device = Device::getInstance();
    if (BOARD_PSRAM) { openBookAt(given); return device.reader && device.reader->book; }
    // The path is the handoff's, as what given names may be freed with the mode.
    if (given != handoff.path) {
        size_t length = strlen(given);
        if (length >= sizeof handoff.path) return false;
        memcpy(handoff.path, given, length + 1);
    }
    if (device.state == Device::State::Menu && built && &Memory::modePool() == &Memory::menus) recordPlace(currentElement, mainMenu);
    endMode(*this);
    Memory::enterMode(Memory::book);
    // The handoff's own path, which lasts: a copy made in the book's mode was still held as
    // a refused book (DRM) changed back to the menus, a block left by the mode.
    const char *path = handoff.path;
    BookHandler &handler = *device.bookHandler;
    // Its record, when it has one: indexing it afresh would load it twice.
    Book *book = handler.openBeforeListing(path);
    if (!book) book = handler.findBookByPath(path);
    if (!book) {
        handler.addBook(path);
        book = handler.findBookByPath(path);
    }
    if (book) {
        device.loadFont();
        device.state = Device::State::Menu;
        changing = true;
        openBook(book);
        changing = false;
    }
    if (device.reader && device.reader->book) return true;
    // It could not be opened: its notice is shown, and the menus are where it was left.
    ESP_LOGE("menu", "%s could not be opened", path);
    if (!book) device.notificationHandler->drawErrorNotification(path, _("This book could not be read."));
    changeToMenus();
    return false;
}

void MenuHandler::enterMenusMode()
{
    if (BOARD_PSRAM) return;
    endMode(*this);
    Memory::enterMode(Memory::menus);
    Device::getInstance().state = Device::State::Menu;
    Device::getInstance().loadFont();
}

void MenuHandler::changeToMenus()
{
    if (BOARD_PSRAM) return;
    enterMenusMode();
    build();
    currentElement = mainMenu;
    // The way down, each level entered as Confirm enters it, as far as it is still there.
    // Only the library's: the other menus that are made as they are entered start a search
    // for networks or devices.
    std::shared_ptr<MenuElement> menu = mainMenu;
    for (int i = 0; handoff.placed && i < handoff.depth; i++) {
        int at = handoff.index[i];
        if (at >= (int)menu->children.size()) break;
        std::shared_ptr<UIElement> child = menu->children[at];
        if (!isMenuElement(child) || nameHash(child->elementName) != handoff.hash[i]) break;
        bool library = child == libraryMenu || inLibrary();
        if (!library || child == wifiMenu || child == librariesMenu || child == bluetoothMenu || (notesMenu && child == notesMenu)) break;
        menu->selectedChildIndex = at;
        if (child == libraryMenu) openCatalogLibrary();
        auto entered = std::static_pointer_cast<MenuElement>(child);
        entered->entering();
        currentElement = entered;
        menu = entered;
        if (i + 1 == handoff.depth)
            menu->selectedChildIndex = std::min<int>(handoff.selected, std::max<int>(0, (int)menu->children.size() - 1));
    }
    renderer->epd.forceRefresh();
    drawMenu();
}

// Open a book in the reader, reindexing it first if the render settings changed.
void MenuHandler::openBook(Book *book)
{
    // Without PSRAM, opened only by a change of mode, by its path: the Book given is the mode's.
    if (!BOARD_PSRAM && !changing) {
        askChangeToBook(book->path);
        return;
    }
    if(book->badParse)
    {
        Device::getInstance().notificationHandler->drawErrorNotification(book->title, book->parseError);
        vTaskDelay(500);
        // Changing to the book's mode (without PSRAM), the menus are drawn again as changeToBook
        // returns to theirs: drawn here, they were built in the book's pool beside what the
        // failed open left there, and a DRM book's refusal ran the pool out.
        if (!changing) drawMenu();
        return;
    }
    Device::getInstance().bookHandler->complete(book); // its page counts, from its record
    // A book with no page counts, or none but empty chapters, was paginated while its
    // chapters could not be read (on the X3, card reads once failed for want of memory);
    // paginate it again in case they can be read now. That takes a while, so its notice
    // has its engravings; otherwise only its band is drawn over the library.
    bool paginate = !book->matchesRenderSettings(book->getCurrentRenderSettings()) || book->chapterPageCounts.empty() ||
                    (book->totalPageCount <= 0 && !book->pagesEstimated());
    int64_t noticeFrom = esp_timer_get_time();
    ESP_LOGI("menu", "timing: opening %s, %s", book->path.c_str(), paginate ? "to be paginated" : "its pages counted");
    profileReport("before opening");
    Device::getInstance().notificationHandler->drawBookOpeningNotification(book->title, paginate);
    ESP_LOGI("menu", "timing: opening notice drawn in %lld ms", (long long)((esp_timer_get_time() - noticeFrom) / 1000));
    profileReport("opening notice");
    if(paginate || !BOARD_PSRAM) {
        // The reader still holds the last book, its chapters and pictures cached (up to
        // 3 MB), which a long book's package document then lacked room to parse in.
        Device::getInstance().reader->close();
        // Without PSRAM, what the caches hold for the last book (its faces, glyphs, and
        // styles) is given back too, before the package is read: all 18 of the X3's pages
        // were held as What If? closed, and Programming Rust's package then found none.
        // The glyphs the caches keep even then go too, so the pages they held come back.
        if (!BOARD_PSRAM) {
            for (int i = 0; i < 64 && Memory::release(); i++) {}
            OutlineFont::forgetGlyphs();
            // The menus' items too (made again when a menu is next shown), which the main
            // loop lets go only once the book's page is shown: opened from a library of 85
            // books, the book loaded and its first spreads were laid out beside the library's
            // 400 blocks, and The Last Unicorn's chapter 5 ran out of memory. The item whose
            // action opens the book is held by its caller until it returns.
            release();
        }
    }
    if(paginate) Device::getInstance().bookHandler->reindexBook(book);
    Reader *reader = Device::getInstance().reader;
    int64_t loadFrom = esp_timer_get_time();
    bool loaded = !book->badParse && reader->init(book,renderer);
    ESP_LOGI("menu", "timing: book loaded in %lld ms", (long long)((esp_timer_get_time() - loadFrom) / 1000));
    profileReport("book loaded");
    if(!loaded)
    {
        Device::getInstance().notificationHandler->endIndexing();
        Device::getInstance().notificationHandler->drawErrorNotification(book->title, book->parseError);
        vTaskDelay(500);
        if (!changing) drawMenu();   // as above: changeToBook draws them in their own mode
        return;
    }

    renderer->epd.forceRefresh();
    Device::getInstance().state=Device::State::Reading;
    {
        // They outlast every mode: in what lasts (made at startup, a path's room reserved
        // there, so a path no longer than that takes nothing more).
        Memory::Region::Use region(Memory::lasting);
        Device::getInstance().activeBookPath = book->path;
        Device::getInstance().recentBookPath = book->path;
    }
    Device::getInstance().saveAppState();
    int64_t pageFrom = esp_timer_get_time();
    reader->openPage();
    Device::getInstance().notificationHandler->endIndexing();
    ESP_LOGI("menu", "timing: first spread shown in %lld ms; opened in %lld ms", (long long)((esp_timer_get_time() - pageFrom) / 1000),
             (long long)((esp_timer_get_time() - noticeFrom) / 1000));
}

// Open Book settings from the reader. Leaving them returns to the book, and the menu that
// was open stays where it was.
void MenuHandler::openBookSettings(Book *book)
{
    build();
    bookToReturnTo = book;
    elementBeforeBookSettings = currentElement;
    currentElement = readSettingsMenu;
    renderer->epd.forceRefresh();
    drawMenu();
}

void MenuHandler::rightPageAction()
{
    build();
    if(textEntry) { finishTextEntry(textEntry->right()); return; }
    if(choiceBar) { choiceBar->right(); return; }
    rightButtonAction();
}

void MenuHandler::leftPageAction()
{
    build();
    if(textEntry) { finishTextEntry(textEntry->left()); return; }
    if(choiceBar) { choiceBar->left(); return; }
    // Leaving the libraries ends the search for them, and the radio, unless the web server
    // or calibre uses it.
    if(currentElement == librariesMenu)
    {
        stopLibrarySearch();
        releaseRadio();
    }
    // In the catalog, the back button returns to the feed before, until the first.
    if(currentElement == catalogMenu && !catalogHistory.empty())
    {
        auto [previous, selected] = catalogHistory.back();
        catalogHistory.pop_back();
        openCatalog(previous, false, selected);
        drawMenu();
        return;
    }
    leftButtonAction();
}

void MenuHandler::finishTextEntry(TextEntry::Outcome outcome)
{
    if(outcome == TextEntry::Outcome::Typing) return;
    std::unique_ptr<TextEntry> entry = std::move(textEntry);
    auto done = std::move(textEntryDone);
    renderer->epd.forceRefresh();
    // The notices that follow draw only the left page; take away the keyboard's right half.
    if (entry->spread()) {
        renderer->clearScreenBuffer(rightPageFrameBuffer);
        renderer->epd.DisplayPicturePartial(false, rightPageFrameBuffer, 0, 0, EPD_HEIGHT, EPD_WIDTH);
    }
    if(outcome == TextEntry::Outcome::Done && done) done(entry->text());
    else drawMenu();
}

// The clock line of the Wi-Fi status: what set the clock. The time itself is in the
// right page's status bar.
std::string MenuHandler::clockLine()
{
    if (!Device::getInstance().clockSet()) return _("The clock is not set");
    std::string source = Wifi::clockSource();
    if (source.empty()) source = wifiTimeServer;
    return source.empty() ? "" : Translation::format(_("Time set by %s"), {source});
}

// While a menu spread across both pages shows the time, redraw the right page as the
// minute changes. This returns whether a menu shows the time, for the main loop to wake
// for the next minute.
bool MenuHandler::tickClock()
{
    build();
    if (!spread() || textEntry || Device::getInstance().resting) return false;
    std::string now = Device::getInstance().clockText();
    if (now.empty()) return false;
    if (now != shownClock) {
        bool first = shownClock.empty();
        shownClock = now;
        if (!first) refreshStatus();
    }
    return true;
}

// Draw the status line's page again for a change in it, the time or the USB mark. A
// change of a few pixels leaves no full refresh owed; otherwise the pages would be cleared
// and redrawn when the panels power down after each one.
void MenuHandler::refreshStatus()
{
    build();
    // A drawing owed draws the status line with it.
    if (owed != Owed::None) return;
    bool owed = renderer->epd.idleRefreshPending;
    // Drawn to panels powered down (nothing pressed for the menus' hold), they are powered
    // down again at once, rather than held ten seconds for a press that is not coming: the
    // clock's tick each minute held them powered a sixth of the time.
    bool idle = !renderer->epd.displaysPoweredOn;
    renderMenu();
    // The status line is on the spread's second page: the left, when the menus are mirrored.
    bool left = renderer->mirroring();
    renderer->epd.deferFullRefresh = true;
    renderer->epd.DisplayPicturePartial(left, left ? leftPageFrameBuffer : rightPageFrameBuffer, 0, 0, EPD_HEIGHT, EPD_WIDTH);
    renderer->epd.deferFullRefresh = false;
    renderer->epd.idleRefreshPending = owed;
    if (idle) renderer->epd.briefHold = true;
}

// A network's signal, in words a reader knows, with its strength.
static std::string signalWords(int rssi)
{
    // TRANSLATORS: a Wi-Fi signal's strength and its level in dBm.
    static const char *const WORDS[] = {N_("Weak signal (%s dBm)"), N_("Fair signal (%s dBm)"),
                                        N_("Good signal (%s dBm)"), N_("Strong signal (%s dBm)")};
    return Translation::format(_(WORDS[Wifi::signalLevel(rssi)]), {std::to_string(rssi)});
}

// The Wi-Fi menu opens at once with its status and the saved network, and lists the
// networks a scan finds when it answers (MenuHandler::pollWifiScan).
void MenuHandler::refreshWifiMenu()
{
    build();
    wifiScanWasConnected = Wifi::connected();
    wifiScanning = Wifi::startScan();
    wifiNetworks.clear();
    layoutWifiMenu();
}

void MenuHandler::pollWifiScan()
{
    build();
    if (!wifiScanning || !Wifi::scanResults(wifiNetworks)) return;
    if (exampleNetworks) wifiNetworks = exampleNetworkList();
    wifiScanning = false;
    if (!wifiScanWasConnected) Wifi::stop();
    layoutWifiMenu();
    if (currentElement == wifiMenu && !textEntry && !choiceBar) drawMenu();
}

void MenuHandler::layoutWifiMenu()
{
    build();
    std::string selected = wifiMenu->children.empty() ? "" : wifiMenu->children[wifiMenu->selectedChildIndex]->elementName;
    std::vector<Wifi::KnownNetwork> known = knownNetworksShown();
    wifiMenu->children.clear();
    wifiMenu->selectedChildIndex = 0;
    wifiMenu->addChild(std::make_shared<ActionElement>(renderer, N_("Status"), wifiStatus(), [this]() { drawMenu(); }, clockLine()));
    for (const auto &network : wifiNetworks)
    {
        if (network.ssid.empty()) continue; // a hidden network
        bool saved = std::any_of(known.begin(), known.end(), [&](const Wifi::KnownNetwork &k) { return k.ssid == network.ssid; });
        // TRANSLATORS: a network's signal (above), whether it is open or secured, and saved.
        std::string description = Translation::format(
            network.open ? (saved ? _("%s, open, saved") : _("%s, open")) : (saved ? _("%s, secured, saved") : _("%s, secured")),
            {signalWords(network.rssi)});
        std::string ssid = network.ssid;
        bool open = network.open;
        int channel = network.channel;
        // A secured network leads to the keyboard for its password; an open one is joined at once.
        auto item = std::make_shared<ActionElement>(renderer, ssid, description, [this, ssid, open, channel]() { joinNetwork(ssid, open, channel); });
        item->leadsTo = !open;
        wifiMenu->addChild(item);
    }
    if (wifiScanning)
        wifiMenu->addChild(std::make_shared<ActionElement>(renderer, N_("Looking for networks…"), std::string(), nullptr));
    else if (wifiNetworks.empty())
        wifiMenu->addChild(std::make_shared<ActionElement>(renderer, N_("No networks found"), N_("Look again"),
                                                           [this]() { refreshWifiMenu(); drawMenu(); }));
    // The networks joined before, most recent first, each forgotten by choosing it.
    if (!known.empty())
    {
        auto savedMenu = std::make_shared<MenuElement>(renderer, N_("Saved networks"),
                                                       Translation::format(Translation::ngettext("%s network; choose one to forget it",
                                                                                                 "%s networks; choose one to forget it", known.size()),
                                                                           {std::to_string(known.size())}));
        savedMenu->title = N_("saved networks");
        for (size_t i = 0; i < known.size(); i++)
        {
            std::string ssid = known[i].ssid;
            bool last = i == 0;
            savedMenu->addChild(std::make_shared<ActionElement>(renderer, ssid,
                                                                last ? N_("Joined last; forget it and its password") : N_("Forget it and its password"),
                                                                [this, ssid, last]() {
                // Forgetting the network last joined leaves it, too.
                if (last)
                {
                    stopWebTransfer();
                    stopCalibre();
                    Wifi::stop();
                }
                Wifi::forgetNetwork(ssid);
                updateWifiShortcut();
                refreshWifiMenu();
                currentElement = wifiMenu;
                drawMenu();
            }));
        }
        wifiMenu->addChild(savedMenu);
    }
    // The name the device answers to on the network, typed, or automatic when cleared.
    std::string given = Wifi::deviceName();
    wifiMenu->addChild(leading(std::make_shared<ActionElement>(renderer, N_("Device name"),
                                                       given.empty() ? Translation::format(_("Automatic: %s"), {Wifi::hostname() + ".local"})
                                                                     : Translation::format(_("%1$s, as %2$s"), {Renderer::isolated(given), Wifi::hostname() + ".local"}),
                                                       [this, given]() {
        textEntry = std::make_unique<TextEntry>(renderer, leftPageFrameBuffer, rightPageFrameBuffer, N_("Device name"),
                                                N_("Type a name for the device on your network, or clear it to have one chosen, then choose Done."),
                                                given);
        textEntryDone = [this](const std::string &name) {
            Wifi::setDeviceName(name);
            updateWebTransferItem();
            layoutWifiMenu();
            drawMenu();
        };
        textEntry->show();
    })));
    // The password the web page asks for, and calibre's connection answers with. It is shown
    // only in the box the item opens, not in the menu, where anyone nearby could read it.
    std::string password = Wifi::accessPassword();
    wifiMenu->addChild(leading(std::make_shared<ActionElement>(renderer, N_("Password"),
                                                               std::string(password.empty() ? N_("None: the web page is open to the network")
                                                                                            : N_("Asked for by the web page and Calibre")),
                                                               [this, password]() {
        textEntry = std::make_unique<TextEntry>(renderer, leftPageFrameBuffer, rightPageFrameBuffer, N_("Password"),
                                                N_("Type a password for the web page and Calibre, or clear it to leave them open, then choose Done."),
                                                password);
        textEntryDone = [this](const std::string &typed) {
            Wifi::setAccessPassword(typed);
            layoutWifiMenu();
            drawMenu();
        };
        textEntry->show();
    })));
    // The selection stays on the item it was on, as the networks arrive.
    for (size_t i = 0; i < wifiMenu->children.size(); i++)
        if (wifiMenu->children[i]->elementName == selected) wifiMenu->selectedChildIndex = i;
}

// Join a network: an open one at once, else after asking for the password, starting from
// the saved one for a known network, to use as it is or edit.
void MenuHandler::joinNetwork(const std::string &ssid, bool open, int channel)
{
    std::string savedPassword;
    if (open) connectTo(ssid, "", channel);
    else
    {
        bool saved = Wifi::knownPassword(ssid, savedPassword);
        // A password just refused is offered again to correct, with the left arrow chosen
        // to move back to the mistake, rather than typed again from the start.
        auto refused = refusedPasswords.find(ssid);
        if (refused != refusedPasswords.end()) {
            textEntry = std::make_unique<TextEntry>(renderer, leftPageFrameBuffer, rightPageFrameBuffer, _("Wi-Fi password"),
                                                    Translation::format(_("The password typed for %s was not accepted. Correct it below, then choose Done."), {Renderer::isolated(ssid)}),
                                                    refused->second);
            textEntry->startOn(SoftKeyboard::Kind::Back);
        }
        else
            textEntry = std::make_unique<TextEntry>(renderer, leftPageFrameBuffer, rightPageFrameBuffer, _("Wi-Fi password"),
                                                    Translation::format(saved ? _("The saved password for %s is below. Choose Done to use it, or edit it first.")
                                                                              : _("Type the password for %s, then choose Done."), {Renderer::isolated(ssid)}),
                                                    saved ? savedPassword : "");
        textEntryDone = [this, ssid, channel](const std::string &password) { connectTo(ssid, password, channel); };
        textEntry->show();
    }
}

static std::string jsonString(const std::string &text)
{
    std::string out = "\"";
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c < 0x20) { char escape[8]; snprintf(escape, sizeof escape, "\\u%04x", c); out += escape; }
        else out += c;
    }
    return out + "\"";
}

// The library as the menu shows it, for the web server's page: the favorites, then each
// way of sorting, its groups in the menu's order, each with its books by title. Paths are
// relative to the card.
std::string MenuHandler::libraryJson()
{
    BookHandler *books = Device::getInstance().bookHandler;
    auto bookList = [](const std::vector<Book *> &list, bool favoritesOnly) {
        std::string out = "[";
        for (Book *book : sortedByTitle(list)) {
            if (!book || (favoritesOnly && !book->favorite)) continue;
            std::string path = book->path.compare(0, 7, "/sdcard") == 0 ? book->path.substr(7) : book->path;
            if (out.size() > 1) out += ",";
            out += "{\"title\":" + jsonString(Book::wholeTitle(book->path, book->title)) + ",\"author\":" + jsonString(book->author) +
                   ",\"path\":" + jsonString(path) + "}";
        }
        return out + "]";
    };
    auto groups = [&](std::vector<Folder> folders) {
        std::sort(folders.begin(), folders.end(), [](const Folder &a, const Folder &b) {
            const std::string &an = a.sortName.empty() ? a.name : a.sortName;
            const std::string &bn = b.sortName.empty() ? b.name : b.sortName;
            return strcasecmp(an.c_str(), bn.c_str()) < 0;
        });
        std::string out = "[";
        for (const Folder &folder : folders) {
            if (out.size() > 1) out += ",";
            out += "{\"name\":" + jsonString(folder.name) + ",\"books\":" + bookList(folder.bookList, false) + "}";
        }
        return out + "]";
    };
    const char *sort = "author";
    switch (Device::getInstance().deviceSettings.bookSortingMethod) {
        case BookSortingMethod::Folder: sort = "folder"; break;
        case BookSortingMethod::Alphabetical: sort = "title"; break;
        default: break;
    }
    return std::string("{\"sort\":\"") + sort + "\",\"favorites\":" + bookList(books->bookList, true) +
           ",\"author\":" + groups(books->authorList) + ",\"folder\":" + groups(books->folderList) +
           ",\"title\":" + groups(books->alphabeticList) + "}";
}

bool MenuHandler::inLibrary()
{
    for (std::shared_ptr<UIElement> element = currentElement; element; element = element->getParent())
        if (element == libraryMenu) return true;
    return false;
}

// An entry of the library, named so as to be found in the library made again: a book by its
// path, a folder by its name, Favorite Books apart from an author of that name, and anything
// else (a letter range, the sorting choices) by its label.
static std::string libraryKey(const std::shared_ptr<UIElement> &element, const std::shared_ptr<UIElement> &favorites)
{
    if (element == favorites) return "*";
    switch (element->getType()) {
    case UIElementType::Book: {
        Book *book = std::static_pointer_cast<BookElement>(element)->book;
        return book ? "b" + book->path : "";
    }
    case UIElementType::Folder: return "f" + element->elementName;
    default: return "m" + element->elementName;
    }
}

static bool isMenu(const std::shared_ptr<UIElement> &element)
{
    return element && (element->getType() == UIElementType::Menu || element->getType() == UIElementType::Folder);
}

// What a menu of the library shows: its title, and each entry with its description (a book's
// progress, a folder's count) and mark.
static std::string shownLibrary(const std::shared_ptr<MenuElement> &menu, const std::shared_ptr<UIElement> &favorites)
{
    std::string shown = menu->elementName + "\n" + menu->subtitle + "\n" + std::to_string(menu->selectedChildIndex);
    for (const auto &child : menu->children)
        shown += "\n" + libraryKey(child, favorites) + "\t" + child->elementDescription + "\t" + child->elementExtraDescription;
    return shown;
}

MenuHandler::LibraryPlace MenuHandler::libraryPlace()
{
    LibraryPlace place;
    if (!inLibrary() || !isMenu(currentElement)) return place;
    auto menu = std::static_pointer_cast<MenuElement>(currentElement);
    place.inLibrary = true;
    for (std::shared_ptr<UIElement> element = currentElement; element && element != libraryMenu; element = element->getParent())
        place.path.insert(place.path.begin(), libraryKey(element, favoriteBooksFolder));
    int count = (int)menu->children.size();
    place.selected = menu->selectedChildIndex;
    // The selected entry, then its neighbors, nearest first, the next before the previous.
    if (place.selected >= 0 && place.selected < count)
        place.candidates.push_back(libraryKey(menu->children[place.selected], favoriteBooksFolder));
    for (int step = 1; step <= 8; step++)
    {
        if (place.selected + step < count) place.candidates.push_back(libraryKey(menu->children[place.selected + step], favoriteBooksFolder));
        if (place.selected - step >= 0) place.candidates.push_back(libraryKey(menu->children[place.selected - step], favoriteBooksFolder));
    }
    place.shown = shownLibrary(menu, favoriteBooksFolder);
    return place;
}

bool MenuHandler::restoreLibraryPlace(const LibraryPlace &place)
{
    build();
    if (!place.inLibrary) return false;
    // The menus on the way down, as far as they are still there.
    std::shared_ptr<MenuElement> menu = libraryMenu;
    bool whole = true;
    for (const auto &key : place.path)
    {
        std::shared_ptr<MenuElement> next;
        for (const auto &child : menu->children)
            if (isMenu(child) && libraryKey(child, favoriteBooksFolder) == key) { next = std::static_pointer_cast<MenuElement>(child); break; }
        if (!next) { whole = false; break; }
        menu = next;
    }
    // The selected entry, or its nearest neighbor still there: in that menu, or, when it is
    // gone (a folder emptied, a letter range renamed), wherever the library has it now.
    // Favorite Books, holding the same books again, is looked in only when it was open.
    bool inFavorites = !place.path.empty() && place.path.front() == "*";
    std::function<bool(const std::shared_ptr<MenuElement> &, const std::string &)> find =
        [&](const std::shared_ptr<MenuElement> &in, const std::string &key) {
            for (size_t i = 0; i < in->children.size(); i++)
            {
                const auto &child = in->children[i];
                if (libraryKey(child, favoriteBooksFolder) == key) { menu = in; menu->selectedChildIndex = i; return true; }
                if (isMenu(child) && (child != favoriteBooksFolder || inFavorites) && !whole &&
                    find(std::static_pointer_cast<MenuElement>(child), key)) return true;
            }
            return false;
        };
    bool found = false;
    std::shared_ptr<MenuElement> start = whole ? menu : std::shared_ptr<MenuElement>(libraryMenu);
    for (const auto &key : place.candidates)
        if (!key.empty() && (found = find(start, key))) break;
    if (!found)
    {
        menu->selectedChildIndex = std::clamp(place.selected, 0, std::max(0, (int)menu->children.size() - 1));
        if (!whole) menu->selectedChildIndex = 0;
    }
    // Each menu above selects the way down, so going back retraces it.
    for (std::shared_ptr<UIElement> element = menu; element && element != libraryMenu;)
    {
        auto parent = element->getParent();
        if (!isMenu(parent)) break;
        auto parentMenu = std::static_pointer_cast<MenuElement>(parent);
        for (size_t i = 0; i < parentMenu->children.size(); i++)
            if (parentMenu->children[i] == element) parentMenu->selectedChildIndex = i;
        element = parent;
    }
    currentElement = menu;
    return shownLibrary(menu, favoriteBooksFolder) != place.shown;
}

// The libraries: those built in, a catalog by its address, then those found on the network
// by mDNS as they answer: calibre's content servers (_calibre._tcp, whose feed is at the
// path its TXT record gives, /opds by default) and other OPDS servers (_opds._tcp). Wi-Fi
// is joined for the search, and kept while the libraries are browsed.
// Public catalogs whose books download as EPUB without a login. Literals, kept in flash, each
// made a Library as it is listed (a table of Libraries was built in RAM at every start).
struct BuiltInLibrary {
    const char *name, *url, *search, *detail;
};
static const BuiltInLibrary BUILT_IN_LIBRARIES[] = {
    // Gutenberg's feeds name a search description that is not there; this is its search.
    {"Project Gutenberg", "https://www.gutenberg.org/ebooks.opds/", "https://www.gutenberg.org/ebooks/search.opds/?query={searchTerms}",
     N_("Over 75,000 free books")},
    {"Unglue.it", "https://unglue.it/api/opds/", "", N_("Free and openly licensed books")},
    {"Wikisource", "https://ws-export.wmcloud.org/opds/en/Ready_for_export.xml", "", N_("Works from English Wikisource")},
    {"Ebooks libres et gratuits", "https://www.ebooksgratuits.com/opds/", "", N_("Classiques en français")},
    {"textos.info", "https://www.textos.info/catalogo.atom", "", N_("Clásicos en español")},
};

// The catalogs added by address, and the logins of any catalog, by its first feed, in
// /sdcard/book_data/catalogs.json, which the web server does not serve.
static const char *CATALOGS = "/sdcard/book_data/catalogs.json";

static std::vector<MenuHandler::Library> readCatalogs()
{
    std::vector<MenuHandler::Library> catalogs;
    FILE *f = fopen(CATALOGS, "r");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    if (!f) return catalogs;
    std::string text;
    char buffer[512];
    for (size_t n; (n = fread(buffer, 1, sizeof buffer, f)) > 0;) text.append(buffer, n);
    Memory::released(f, fclose);
    cJSON *root = cJSON_Parse(text.c_str()), *entry;
    auto unwind_root = Memory::onUnwind([&] { if (root) cJSON_Delete(root); });
    cJSON_ArrayForEach(entry, root) {
        auto field = [&](const char *key) {
            const char *value = cJSON_GetStringValue(cJSON_GetObjectItem(entry, key));
            return std::string(value ? value : "");
        };
        MenuHandler::Library catalog{field("name"), field("url"), field("search"), "", field("user"), field("password"), field("scheme")};
        catalog.key = field("key");
        catalog.saved = cJSON_IsTrue(cJSON_GetObjectItem(entry, "saved"));
        if (!catalog.url.empty()) catalogs.push_back(catalog);
    }
    Memory::released(root, cJSON_Delete);
    return catalogs;
}

// Written to a temporary file, then renamed, so a power cut leaves the old list or the new.
static void writeCatalogs(const std::vector<MenuHandler::Library> &catalogs)
{
    cJSON *root = cJSON_CreateArray();
    for (const auto &catalog : catalogs) {
        cJSON *entry = cJSON_CreateObject();
        cJSON_AddStringToObject(entry, "name", catalog.name.c_str());
        cJSON_AddStringToObject(entry, "url", catalog.url.c_str());
        cJSON_AddStringToObject(entry, "search", catalog.search.c_str());
        cJSON_AddStringToObject(entry, "user", catalog.user.c_str());
        cJSON_AddStringToObject(entry, "password", catalog.password.c_str());
        cJSON_AddStringToObject(entry, "scheme", catalog.scheme.c_str());
        if (!catalog.key.empty()) cJSON_AddStringToObject(entry, "key", catalog.key.c_str());
        cJSON_AddBoolToObject(entry, "saved", catalog.saved);
        cJSON_AddItemToArray(root, entry);
    }
    char *text = cJSON_Print(root);
    cJSON_Delete(root);
    if (!text) return;
    mkdir("/sdcard/book_data", 0777);
    std::string temp = std::string(CATALOGS) + ".tmp";
    FILE *f = fopen(temp.c_str(), "w");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    bool ok = f && fputs(text, f) >= 0;
    ok = f && Memory::released(f, fclose) == 0 && ok;
    cJSON_free(text);
    unlink(CATALOGS);
    if (!ok || rename(temp.c_str(), CATALOGS) != 0) {
        ESP_LOGE("MenuHandler", "Could not write %s", CATALOGS);
        unlink(temp.c_str());
    }
}

// Keep a catalog's record (an added catalog, or a login), replacing the one for its feed;
// a record with neither is dropped.
static void keepCatalog(const MenuHandler::Library &catalog)
{
    auto catalogs = readCatalogs();
    catalogs.erase(std::remove_if(catalogs.begin(), catalogs.end(),
                                  [&](const MenuHandler::Library &c) { return c.id() == catalog.id(); }), catalogs.end());
    if (catalog.saved || !catalog.user.empty() || !catalog.password.empty()) catalogs.push_back(catalog);
    writeCatalogs(catalogs);
}
static const char *const SEARCHED_SERVICES[][3] = {{"_calibre", "_tcp", "/opds"}, {"_opds", "_tcp", "/"}};
static const char *CALIBRE_SERVICE = "_calibre";
static const uint32_t LIBRARY_SEARCH_MS = 3000;

void MenuHandler::addLibraryItem(const Library &found)
{
    build();
    librariesMenu->addChild(libraryItem(found));
}

std::shared_ptr<UIElement> MenuHandler::libraryItem(const Library &found)
{
    build();
    // A catalog takes the login given for it before, kept by its key.
    Library entry = found;
    if (entry.user.empty() && entry.password.empty())
        for (const Library &kept : readCatalogs())
            if (kept.id() == entry.id()) {
                entry.user = kept.user;
                entry.password = kept.password;
                entry.scheme = kept.scheme;
            }
    return leading(std::make_shared<ActionElement>(renderer, entry.name, entry.detail, [this, entry]() {
        library = entry;
        catalogHistory.clear();
        catalogUrl.clear();
        catalogMenu->elementName = entry.name;
        openCatalog(entry.url, false);
        currentElement = catalogMenu;
        drawMenu();
    }));
}

void MenuHandler::openBluetooth()
{
    build();
    bluetoothMenu->selectedChildIndex = 0;
    bluetoothSeen = Bluetooth::changes();
    layoutBluetoothMenu();
}

void MenuHandler::layoutBluetoothMenu()
{
    build();
    std::string selected = bluetoothMenu->children.empty() ? "" : bluetoothMenu->children[bluetoothMenu->selectedChildIndex]->elementName;
    bluetoothMenu->children.clear();
    bluetoothMenu->selectedChildIndex = 0;
    Device &device = Device::getInstance();
    bool on = device.deviceSettings.bluetooth;
    // On but stopped after its idle time: its Status starts it again (as do opening a note
    // and the next boot).
    bool resting = on && !Bluetooth::running();
    auto onBox = std::make_shared<ValueElement>(renderer, N_("Bluetooth"),
        N_("For keyboards and page-turn remotes"), std::vector<int>{0, 1},
        std::vector<Label> {N_("Off"), N_("On")}, &device.deviceSettings.bluetooth);
    onBox->ReadValue(); // made anew with each layout
    bluetoothMenu->addChild(onBox);
    if (on) {
        auto idleBox = std::make_shared<ValueElement>(renderer, N_("Turn off when idle"),
            N_("Minutes without a key"),
            std::vector<int>{0, 5, 10, 15, 30}, std::vector<Label> {N_("Never"), "5", "10", "15", "30"},
            &device.deviceSettings.bluetoothIdle);
        idleBox->ReadValue();
        bluetoothMenu->addChild(idleBox);
    }
    if (resting)
        bluetoothMenu->addChild(std::make_shared<ActionElement>(renderer, N_("Status"),
            N_("Stopped when idle; choose to start"), [this]() {
            Bluetooth::start();
            layoutBluetoothMenu();
            drawMenu();
        }));
    if (on && !resting) {
        std::string connected = Bluetooth::connectedName();
        bluetoothMenu->addChild(std::make_shared<ActionElement>(renderer, N_("Status"),
            connected.empty() ? N_("Not connected: press a key") : Translation::format(_("Connected to %s"), {Renderer::isolated(connected)}),
            [this]() { drawMenu(); }));
        bluetoothMenu->addChild(leading(std::make_shared<ActionElement>(renderer, N_("Find keyboards and remotes"),
            std::string(Bluetooth::scanning() ? N_("Searching...") : N_("Set the keyboard to pairing mode")), [this]() {
            Bluetooth::scan(10);
            layoutBluetoothMenu();
            drawMenu();
        })));
        std::vector<Bluetooth::Paired> paired = Bluetooth::paired();
        std::vector<std::string> found = Bluetooth::foundNames();
        for (int i = 0; i < (int)found.size(); i++)
            bluetoothMenu->addChild(leading(std::make_shared<ActionElement>(renderer, found[i], N_("Choose to pair"), [this, i, found]() {
                Bluetooth::connectFound(i);
                Device::getInstance().notificationHandler->drawNotification(Translation::format(_("Connecting to %s..."), {Renderer::isolated(found[i])}));
            })));
        for (const Bluetooth::Paired &p : paired)
            bluetoothMenu->addChild(leading(std::make_shared<ActionElement>(renderer, p.name, N_("Paired: choose to forget it"), [this, p]() {
                choiceBar = std::make_unique<ChoiceBar>(renderer, leftPageFrameBuffer, Translation::format(_("Forget %s?"), {Renderer::isolated(p.name)}),
                                                        std::vector<std::string> {N_("Keep it"), N_("Forget it")}, 0);
                choiceDone = [this, p](int chosen) {
                    if (chosen == 1) Bluetooth::forget(p.address);
                    layoutBluetoothMenu();
                    drawMenu();
                };
                choiceBar->show();
            })));
    }
    for (int i = 0; i < (int)bluetoothMenu->children.size(); i++)
        if (bluetoothMenu->children[i]->elementName == selected) bluetoothMenu->selectedChildIndex = i;
}

void MenuHandler::pollBluetooth()
{
    build();
    uint32_t passkey;
    if (Bluetooth::takePasskey(passkey)) {
        char text[96];
        snprintf(text, sizeof text, "To pair, type %06u on the keyboard, then press Enter.", (unsigned)passkey);
        Device::getInstance().notificationHandler->drawNotification(text);
        passkeyNotice = true;
        bluetoothSeen = Bluetooth::changes();
    }
    if (Bluetooth::changes() == bluetoothSeen) return;
    bluetoothSeen = Bluetooth::changes();
    if (Device::getInstance().state != Device::State::Menu || textEntry || choiceBar) return;
    // The passkey's notice gives way once pairing ends, either way, whatever menu it covers:
    // pairing from the console left it over the library.
    if (passkeyNotice) {
        passkeyNotice = false;
        if (currentElement == bluetoothMenu) layoutBluetoothMenu();
        drawMenu();
        return;
    }
    if (currentElement != bluetoothMenu) return;
    layoutBluetoothMenu();
    drawMenu();
}

// A key of a Bluetooth keyboard, typed into the keyboard panel: characters, Backspace, the
// arrows, Enter for Done, and Escape for Cancel.
void MenuHandler::textKey(const Bluetooth::KeyEvent &e)
{
    build();
    if (!textEntry || !e.down || e.page != 7) return;
    switch (e.usage) {
    case 0x28: case 0x58: finishTextEntry(TextEntry::Outcome::Done); return;
    case 0x29: finishTextEntry(TextEntry::Outcome::Cancelled); return;
    case 0x2A: textEntry->erase(); return;
    case 0x50: textEntry->moveInsertion(-1); return;
    case 0x4F: textEntry->moveInsertion(1); return;
    }
    int c = Bluetooth::character(e);
    if (c && c < 0x80) textEntry->type(std::string(1, (char)c));
}

void MenuHandler::textCharacter(int character)
{
    build();
    if (!textEntry) return;
    std::string text;
    if (character < 0x80) text += (char)character;
    else if (character < 0x800) { text += (char)(0xC0 | character >> 6); text += (char)(0x80 | (character & 0x3F)); }
    else if (character < 0x10000) { text += (char)(0xE0 | character >> 12); text += (char)(0x80 | (character >> 6 & 0x3F)); text += (char)(0x80 | (character & 0x3F)); }
    else { text += (char)(0xF0 | character >> 18); text += (char)(0x80 | (character >> 12 & 0x3F)); text += (char)(0x80 | (character >> 6 & 0x3F)); text += (char)(0x80 | (character & 0x3F)); }
    textEntry->type(text);
}

void MenuHandler::openNotes()
{
#if BOARD_NOTES
    build();
    notesMenu->children.clear();
    notesMenu->selectedChildIndex = 0;
    notePaths.clear();
    notesMenu->addChild(leading(std::make_shared<ActionElement>(renderer, N_("New note"),
                                                                N_("Start a note"), []() { NoteEditor::instance().open(""); })));
    for (const std::string &path : Note::list()) {
        std::string title;
        if (!Note::isNote(path, &title)) continue;
        struct stat st;
        char when[32] = "";
        if (stat(path.c_str(), &st) == 0) {
            struct tm tm;
            Device::getInstance().localTime(st.st_mtime, tm);
            strftime(when, sizeof when, "%Y-%m-%d %H:%M", &tm);
        }
        notePaths.push_back(path);
        notesMenu->addChild(leading(std::make_shared<ActionElement>(renderer, title, std::string(when), [this, path, title]() {
            if (!NoteEditor::instance().open(path)) {
                Device::getInstance().notificationHandler->drawErrorNotification(title, _("This note could not be read."));
                vTaskDelay(500);
                drawMenu();
            }
        })));
    }
#endif
}

void MenuHandler::openCatalogLibrary()
{
    build();
    libraryMenu->children.clear();
    libraryMenu->selectedChildIndex = 0;
    Device &device = Device::getInstance();
    // The book left for the library is closed, saved first: its pages and caches took most
    // of the memory a book read for the catalog needs (the X3 ran out with one open).
    device.bookHandler->saveOwed();
    if (device.reader && device.reader->book) {
        device.bookHandler->saveBook(device.reader->book);
        device.reader->close();
    }
    // The card is walked only when it may have changed (LibraryCatalog::current); the notice
    // tells of the wait only then.
    if (!LibraryCatalog::current()) device.notificationHandler->drawNotification(N_("Reading the library"));
    int count = LibraryCatalog::update();
    if (count <= 0) {
        libraryMenu->addChild(std::make_shared<ActionElement>(renderer, N_("No books"),
                                                              N_("Books go anywhere on the card"), nullptr));
        return;
    }
    libraryMenu->addChild(librarySubMenuElement);
    CatalogStretch all{Catalog::AUTHOR, false, std::string(), std::string(), std::string()};
    if (catalogTopGeneration != LibraryCatalog::generation()) {
        makeStretch(*libraryMenu, all, catalogTop);
        catalogTopGeneration = LibraryCatalog::generation();
    }
    addEntries(*libraryMenu, all, catalogTop);
}

// The order an author's books are listed in, as chosen (BookOrder).
static Catalog::Order bookOrder()
{
    BookOrder chosen = Device::getInstance().deviceSettings.bookOrder;
    return chosen == BookOrder::Date ? Catalog::AUTHOR_DATE : chosen == BookOrder::Series ? Catalog::AUTHOR_SERIES : Catalog::AUTHOR;
}

// A range of an author's books labeled by what its order sorts by, from its first and last
// books' details (BookHandler::detail: "Hercule Poirot 3 · 1924"): by series, the series and
// its places ("Hercule Poirot 1–9") when both are of one series; by date, the years
// ("1920–1934"). Empty when neither serves, for the letters to label it.
static std::string bookRangeLabel(Catalog::Order order, const std::string &first, const std::string &last)
{
    auto split = [](const std::string &detail, std::string &series, std::string &place, std::string &year) {
        size_t dot = detail.rfind(" · ");
        std::string head = dot == std::string::npos ? detail : detail.substr(0, dot);
        year = dot == std::string::npos ? std::string() : detail.substr(dot + strlen(" · "));
        if (dot == std::string::npos && head.size() == 4 && isdigit((unsigned char)head[0])) year = head, head.clear();
        size_t space = head.rfind(' ');
        bool numbered = space != std::string::npos && space + 1 < head.size() && isdigit((unsigned char)head[space + 1]);
        series = numbered ? head.substr(0, space) : head;
        place = numbered ? head.substr(space + 1) : std::string();
    };
    std::string s1, p1, y1, s2, p2, y2;
    split(first, s1, p1, y1);
    split(last, s2, p2, y2);
    if (order == Catalog::AUTHOR_SERIES && !s1.empty() && s1 == s2) {
        if (p1.empty() || p2.empty()) return s1;
        return p1 == p2 ? s1 + " " + p1 : s1 + " " + p1 + "–" + p2;
    }
    if (order == Catalog::AUTHOR_DATE && !y1.empty() && !y2.empty()) return y1 == y2 ? y1 : y1 + "–" + y2;
    return std::string();
}

void MenuHandler::makeStretch(MenuElement &menu, const CatalogStretch &stretch, std::vector<CatalogEntry> &entries)
{
    std::vector<CatalogEntry>().swap(entries);
    // The stretch walked: each item's key (an author's part, a book's whole key), until each
    // returns false.
    std::string start = stretch.books && stretch.from.empty() ? stretch.part + '\0' : stretch.from;
    using Each = std::function<bool(const std::string &key, const std::string &name, int books, LibraryCatalog::Place place)>;
    auto walk = [&](const Each &each) {
        if (!stretch.books) {
            LibraryCatalog::forEachGroup(Catalog::AUTHOR, [&](const std::string &part, const std::string &name, int books) {
                return (stretch.to.empty() || part < stretch.to) && each(part, name, books, LibraryCatalog::Place());
            }, start);
            return;
        }
        std::string within = stretch.part + '\0';
        LibraryCatalog::forEachPlace(stretch.order, [&](const std::string &key, LibraryCatalog::Place place) {
            return key.compare(0, within.size(), within) == 0 && (stretch.to.empty() || key < stretch.to) &&
                   each(key, std::string(), 1, place);
        }, start);
    };
    // What a key is cut by: an author's whole part; a book's key past its author's part.
    size_t skip = stretch.books ? stretch.part.size() + 1 : 0;
    // As many entries as one spread of menu holds below what it already has, measured with
    // stand-ins of two lines, as an author (its name and count), a book (its title and
    // detail), or a range (its label and guide words) takes.
    static const int SPREAD_MOST = 64;
    size_t had = menu.children.size();
    int most = 0;
    while (menu.spreadsNeeded() <= 1 && most <= SPREAD_MOST) {
        menu.addChild(std::make_shared<LetterGroupElement>(renderer, "M", "M"));
        most++;
    }
    menu.children.resize(had);
    // One walk: each item's first three letters (letterPrefix), all the letter ranges are cut
    // by, 12 bytes an item (past PREFIXES_MOST items they are not kept, and the ranges are cut
    // evenly); and while they fit a spread, the entries themselves, an author's as it is
    // walked, a book's place, its book read after.
    static const size_t PREFIXES_MOST = 512;
    std::vector<LetterPrefix> prefixes;
    std::vector<LibraryCatalog::Place> places;
    int count = 0;
    walk([&](const std::string &key, const std::string &name, int books, LibraryCatalog::Place place) {
        if (count < most) {
            if (stretch.books) places.push_back(place);
            else entries.push_back({CatalogEntry::AUTHOR, name.empty() ? std::string("?") : name,
                                    Translation::format(Translation::ngettext("%s book", "%s books", books), {std::to_string(books)}),
                                    key, std::string()});
        } else if (count == most) {
            std::vector<CatalogEntry>().swap(entries);
            std::vector<LibraryCatalog::Place>().swap(places);
        }
        if (count++ < (int)PREFIXES_MOST) prefixes.push_back(letterPrefix(key.substr(std::min(skip, key.size()))));
        else std::vector<LetterPrefix>().swap(prefixes);
        return true;
    });
    if (count < most) {
        if (!stretch.books) return;
        // Each book read in the order the books are stored, into its place in the order.
        std::vector<uint32_t> byPlace(places.size());
        for (uint32_t i = 0; i < byPlace.size(); i++) byPlace[i] = i;
        std::sort(byPlace.begin(), byPlace.end(), [&](uint32_t a, uint32_t b) {
            return places[a].run != places[b].run ? places[a].run < places[b].run : places[a].number < places[b].number;
        });
        entries.resize(places.size());
        Catalog::Book book;
        for (uint32_t i : byPlace)
            if (LibraryCatalog::placedBook(places[i], book))
                entries[i] = {CatalogEntry::BOOK, book.title, book.detail, book.path, std::string()};
        entries.erase(std::remove_if(entries.begin(), entries.end(), [](const CatalogEntry &e) { return e.from.empty(); }),
                      entries.end());
        return;
    }
    // Else letter ranges ("A–C", "Sa–Sm") of about equal size: the ranges cut, then the
    // stretch walked again for the keys, names, and places at their ends.
    most = std::max(2, most - 1);
    int groups = std::min(most, std::max(2, count / 2));
    std::vector<LetterRange> ranges;
    if (!prefixes.empty()) ranges = letterRanges(prefixes, groups);
    else
        for (int g = 0; g < groups; g++) ranges.push_back({count * g / groups, count * (g + 1) / groups, std::string()});
    std::vector<LetterPrefix>().swap(prefixes);
    entries.resize(ranges.size());
    std::vector<std::string> lastKeys(ranges.size()), lastNames(ranges.size());
    std::vector<LibraryCatalog::Place> firstPlaces(ranges.size()), lastPlaces(ranges.size());
    size_t r = 0;
    int index = 0;
    walk([&](const std::string &key, const std::string &name, int, LibraryCatalog::Place place) {
        while (r < ranges.size() && index >= ranges[r].end) r++;
        if (r == ranges.size()) return false;
        if (index == ranges[r].first) entries[r].from = key, entries[r].description = name, firstPlaces[r] = place;
        if (index == ranges[r].end - 1) lastKeys[r] = key, lastNames[r] = name, lastPlaces[r] = place;
        index++;
        return true;
    });
    // A range runs from its first entry's key up to the next range's. A range of authors has
    // its first and last authors beneath it as guide words; a range of books, how many it
    // holds (its first and last titles, tried, made the screen's text, and its update, twice
    // as long), and it is labeled by what its order sorts by (bookRangeLabel), else by the
    // letters.
    for (size_t i = 0; i < ranges.size(); i++) {
        CatalogEntry &e = entries[i];
        e.kind = CatalogEntry::RANGE;
        std::string label;
        if (stretch.books) {
            Catalog::Book first, last;
            if (LibraryCatalog::placedBook(firstPlaces[i], first) && LibraryCatalog::placedBook(lastPlaces[i], last))
                label = bookRangeLabel(stretch.order, first.detail, last.detail);
            int books = ranges[i].end - ranges[i].first;
            e.description = Translation::format(Translation::ngettext("%s book", "%s books", books), {std::to_string(books)});
        } else
            e.description += " – " + lastNames[i];
        e.to = i + 1 < ranges.size() ? entries[i + 1].from : stretch.to;
        e.name = !label.empty() ? label
                 : !ranges[i].label.empty() ? ranges[i].label
                 : prefixLabelOf(e.from.substr(std::min(skip, e.from.size()))) + "–" +
                       prefixLabelOf(lastKeys[i].substr(std::min(skip, lastKeys[i].size())));
    }
}

void MenuHandler::addEntries(MenuElement &menu, const CatalogStretch &stretch, const std::vector<CatalogEntry> &entries)
{
    for (const CatalogEntry &e : entries) {
        std::string from = e.from, to = e.to;
        std::shared_ptr<UIElement> item;
        if (e.kind == CatalogEntry::BOOK) {
            item = std::make_shared<ActionElement>(renderer, e.name, e.description, [this, from]() { askChangeToBook(from); });
        } else {
            // Its own stretch: a range of the same kind, or an author's books, made as it is
            // entered and given up as it is left.
            CatalogStretch inner = e.kind == CatalogEntry::RANGE
                                       ? CatalogStretch{stretch.order, stretch.books, stretch.part, from, to}
                                       : CatalogStretch{bookOrder(), true, from, std::string(), std::string()};
            bool byChoice = e.kind == CatalogEntry::AUTHOR;
            auto entry = std::make_shared<CatalogMenuElement>(renderer, e.name, e.description, [this, inner, byChoice](MenuElement &into) {
                CatalogStretch s = inner;
                if (byChoice) s.order = bookOrder();   // as chosen when it is entered
                std::vector<CatalogEntry> made;
                makeStretch(into, s, made);
                addEntries(into, s, made);
            });
            if (e.kind == CatalogEntry::RANGE && !stretch.books) entry->subtitle = e.description;   // its guide words
            entry->inset = ENGRAVING_LIBRARY_INSET;
            item = entry;
        }
        menu.addChild(item);
    }
}

void MenuHandler::openBookAt(const std::string &path)
{
    // Without PSRAM, a change of mode, the menus' and any book's ended first, once the caller
    // (the console, holding path) has returned.
    if (!BOARD_PSRAM) {
        bookToReturnTo = nullptr;
        askChangeToBook(path);
        return;
    }
    build();   // the console opens books before the menus are first shown
    Device &device = Device::getInstance();
    BookHandler &handler = *device.bookHandler;
    if (device.state == Device::State::Reading && device.reader && device.reader->book) handler.saveBook(device.reader->book);
    Book *book = handler.findBookByPath(path);
    if (!book) book = handler.openBeforeListing(path);
    if (!book) {
        handler.addBook(path);
        book = handler.findBookByPath(path);
    }
    if (!book) {
        device.notificationHandler->drawErrorNotification(path, _("This book could not be read."));
        return;
    }
    // The library's items are made again when it is next entered.
    libraryMenu->children.clear();
    device.state = Device::State::Menu;
    openBook(book);
}

void MenuHandler::closeNotes()
{
    if (!BOARD_NOTES) return;
    build();
    currentElement = mainMenu;
    for (size_t i = 0; i < mainMenu->children.size(); i++)
        if (mainMenu->children[i] == notesMenu) mainMenu->selectedChildIndex = (int)i;
    renderer->epd.forceRefresh();
    drawMenu();
}

void MenuHandler::openLibraries()
{
    build();
    stopLibrarySearch();
    librariesMenu->children.clear();
    librariesMenu->selectedChildIndex = 0;
    discovered.clear();
    // The built-in catalogs, calibre's content server, then those added by address.
    for (const BuiltInLibrary &builtIn : BUILT_IN_LIBRARIES) {
        Library library;
        library.name = builtIn.name;
        library.url = builtIn.url;
        library.search = builtIn.search;
        library.detail = builtIn.detail;
        addLibraryItem(library);
    }
    calibreFound = false;
    calibreLibrary = std::make_shared<ActionElement>(renderer, N_("Calibre"),
                                                     N_("Looking for Calibre's content server"), nullptr);
    librariesMenu->addChild(calibreLibrary);
    for (Library &kept : readCatalogs())
        if (kept.saved) {
            kept.detail = kept.url;
            addLibraryItem(kept);
        }
    librariesMenu->addChild(leading(std::make_shared<ActionElement>(renderer, N_("Catalog by address"),
                                                            N_("Type the address of an OPDS catalog"), [this]() {
        textEntry = std::make_unique<TextEntry>(renderer, leftPageFrameBuffer, rightPageFrameBuffer, N_("Catalog by address"),
                                                N_("Type the address of the catalog's OPDS feed, then choose Done."), "https://");
        textEntryDone = [this](const std::string &url) {
            // The catalog is saved, under its feed's title, once its first feed is read.
            Library typed{url, url, "", ""};
            typed.adding = true;
            library = typed;
            catalogHistory.clear();
            catalogUrl.clear();
            catalogMenu->elementName = N_("Catalog");
            openCatalog(url, false);
            currentElement = catalogMenu;
            drawMenu();
        };
        textEntry->show();
    })));
    showProgress(0, -1);
    std::string ssid;
    size_t known = Wifi::knownNetworks().size();
    bool wasOnline = Wifi::online() && known;
    Wifi::Result joined = Wifi::join(20000, &ssid);
    if (joined != Wifi::Result::Connected) {
        // Without a network, only the libraries listed are offered, and the first item says why.
        std::string name = Renderer::isolated(ssid);
        std::string why = !wasOnline ? _("Connect to a network in Settings, Wi-Fi")
                        : joined == Wifi::Result::NotFound ? (known == 1 ? Translation::format(_("%s is out of range"), {name})
                                                                         : _("No saved network is in range"))
                        : joined == Wifi::Result::WrongPassword ? Translation::format(_("The password for %s was not accepted"), {name})
                        : Translation::format(_("Could not connect to %s"), {name});
        calibreLibrary->elementDescription = N_("Not searched for without a network");
        librariesMenu->addChild(std::make_shared<ActionElement>(renderer, N_("Not connected"), why, nullptr));
        std::rotate(librariesMenu->children.begin(), librariesMenu->children.end() - 1, librariesMenu->children.end());
        librariesMenu->selectedChildIndex = 1;
        updateWifiShortcut();
        return;
    }
    if (!Wifi::mdnsAcquire()) return;
    for (const auto &service : SEARCHED_SERVICES) {
        mdns_search_once_t *search = mdns_query_async_new(nullptr, service[0], service[1], MDNS_TYPE_PTR, LIBRARY_SEARCH_MS, 20, nullptr);
        if (search) librarySearches.push_back({search, service[2], strcmp(service[0], CALIBRE_SERVICE) == 0});
    }
    if (librarySearches.empty()) Wifi::mdnsRelease();
}

// Called by the main loop: libraries found are added to the menu, redrawn when shown.
void MenuHandler::pollLibrarySearch()
{
    build();
    bool added = false;
    for (auto it = librarySearches.begin(); it != librarySearches.end();) {
        mdns_result_t *results = nullptr;
        uint8_t count = 0;
        if (!mdns_query_async_get_results(it->search, 0, &results, &count)) { ++it; continue; }
        for (mdns_result_t *r = results; r; r = r->next) {
            const mdns_ip_addr_t *address = r->addr;
            while (address && address->addr.type != ESP_IPADDR_TYPE_V4) address = address->next;
            if (!address || !r->port) continue;
            std::string path = it->path;
            for (size_t i = 0; i < r->txt_count; i++)
                if (strcmp(r->txt[i].key, "path") == 0 && r->txt[i].value) path = r->txt[i].value;
            char host[48];
            snprintf(host, sizeof host, IPSTR ":%u", IP2STR(&address->addr.u_addr.ip4), r->port);
            std::string url = std::string("http://") + host + (path.empty() || path[0] != '/' ? "/" : "") + path;
            if (std::find(discovered.begin(), discovered.end(), url) != discovered.end()) continue;
            discovered.push_back(url);
            std::string name = r->instance_name ? r->instance_name : r->hostname ? r->hostname : host;
            // Its login is kept by its host name, port, and path, not its address.
            std::string key = r->hostname ? std::string(r->hostname) + ".local:" + std::to_string(r->port) +
                                                (path.empty() || path[0] != '/' ? "/" : "") + path
                                          : "";
            // The first calibre found takes calibre's place in the list.
            if (it->calibre && !calibreFound) {
                calibreFound = true;
                // TRANSLATORS: where a Calibre content server was found: its name and address.
                std::string where = r->hostname ? Translation::format(_("On %1$s, at %2$s"), {r->hostname, host})
                                                : Translation::format(_("At %s"), {host});
                Library calibre{"Calibre", url, "", where};
                calibre.key = key;
                auto found = libraryItem(calibre);
                std::replace(librariesMenu->children.begin(), librariesMenu->children.end(), calibreLibrary, found);
                found->setParent(librariesMenu);
                calibreLibrary = found;
            }
            else {
                Library other{name, url, "", Translation::format(_("On your network, at %s"), {host})};
                other.key = key;
                addLibraryItem(other);
            }
            added = true;
        }
        if (it->calibre && !calibreFound) {
            calibreLibrary->elementDescription = N_("None found: start Calibre's content server");
            std::static_pointer_cast<ActionElement>(calibreLibrary)->setAction([this]() {
                openLibraries();
                drawMenu();
            });
            added = true;
        }
        mdns_query_results_free(results);
        mdns_query_async_delete(it->search);
        it = librarySearches.erase(it);
        if (librarySearches.empty()) Wifi::mdnsRelease();
    }
    if (added && currentElement == librariesMenu && !textEntry && !choiceBar) drawMenu();
}

void MenuHandler::stopLibrarySearch()
{
    build();
    if (librarySearches.empty()) return;
    for (auto &search : librarySearches) mdns_query_async_delete(search.search);
    librarySearches.clear();
    Wifi::mdnsRelease();
}

// A catalog's feed shown as the catalog menu: feeds as items that open them, and each
// book's files as items that download them, then its related feeds. The items replaced
// are kept until the next feed, as the item chosen is still running.
// Feeds seen recently are kept, parsed, so going back, or opening one again soon, needs
// no network.
static const size_t CACHED_FEEDS = 16;
static const int64_t FEED_LIFETIME_US = 15 * 60 * 1000000LL;

void MenuHandler::openCatalog(const std::string &url, bool forward, int selected)
{
    build();
    if (forward && !catalogUrl.empty()) catalogHistory.push_back({catalogUrl, catalogMenu->selectedChildIndex});
    catalogUrl = url;
    NotificationHandler *notices = Device::getInstance().notificationHandler;
    std::string message;
    bool refused = false; // the catalog asks for a login, or refused the one given
    Opds::Feed feed;
    int64_t now = esp_timer_get_time();
    auto cached = std::find_if(catalogCache.begin(), catalogCache.end(), [&](const CachedFeed &c) {
        return c.url == url && now - c.fetchedAt < FEED_LIFETIME_US;
    });
    if (cached != catalogCache.end()) feed = cached->feed;
    else {
    showProgress(0, -1);
    if (Wifi::join() != Wifi::Result::Connected) message = _("Connect to a Wi-Fi network first.");
    else {
        Http::Credentials login{library.user, library.password, library.scheme};
        bool loggingIn = !library.user.empty() || !library.password.empty();
        // The feed is made as it arrives (Opds::read), so it is never held whole.
        Opds::Feed received;
        Http::Response response = Http::getPulled(url, [&](const Http::Read &read, const Http::Response &answered) {
            received = Opds::read(read, answered.url);
            return true;
        }, 30000, [this](int64_t received, int64_t length) {
            showProgress(received, length);
        }, loggingIn ? &login : nullptr);
        if (response.status == 401) {
            library.plainLogin = response.scheme == "Basic" && strncasecmp(response.url.c_str(), "http:", 5) == 0;
            std::string name = Renderer::isolated(library.name);
            message = Translation::format(!response.error.empty() ? _("%s now asks for the password unencrypted, so it was not sent.")
                                          : loggingIn ? _("The login for %s was not accepted.") : _("%s asks for a login."), {name});
            refused = true;
        }
        else if (!response.ok()) message = Translation::format(_("The catalog could not be loaded: %s"),
            {response.error.empty() ? Translation::format(_("status %s"), {std::to_string(response.status)}) : response.error});
        else {
            // The scheme a login was accepted by is kept, so a later request for it by
            // another may be refused.
            if (loggingIn && !response.scheme.empty() && response.scheme != library.scheme) {
                library.scheme = response.scheme;
                if (!library.adding) keepCatalog(library);
            }
            feed = std::move(received);
            message = feed.error;
            if (message.empty()) {
                catalogCache.erase(std::remove_if(catalogCache.begin(), catalogCache.end(),
                                                  [&](const CachedFeed &c) { return c.url == url; }), catalogCache.end());
                catalogCache.push_front({url, feed, now});
                if (catalogCache.size() > CACHED_FEEDS) catalogCache.pop_back();
            }
        }
    }
    }
    retiredCatalogItems = std::move(catalogMenu->children);
    catalogMenu->children.clear();
    catalogMenu->selectedChildIndex = 0;
    if (!message.empty()) {
        notices->drawNotification(message);
        vTaskDelay(pdMS_TO_TICKS(3000));
        if (refused)
            catalogMenu->addChild(leading(std::make_shared<ActionElement>(renderer, N_("Log in"),
                                                                          library.plainLogin ? N_("Sent unencrypted, readable on the network")
                                                                                             : N_("Type the user name and password it asks for"),
                                                                          [this, url]() { askForLogin(url); })));
        catalogMenu->addChild(std::make_shared<ActionElement>(renderer, N_("Try again"), url,
                                                              [this, url]() { openCatalog(url, false); drawMenu(); }));
        renderer->epd.forceRefresh();
        return;
    }
    // A catalog typed by address is saved, under its title, once its first feed is read.
    if (library.adding) {
        library.adding = false;
        library.saved = true;
        if (!feed.title.empty()) library.name = feed.title;
        catalogMenu->elementName = library.name;
        keepCatalog(library);
    }
    // A library's search is its own template, or the feed's: a template, or an OpenSearch
    // description to read it from.
    if (!library.search.empty() || !feed.search.empty()) {
        std::string described = feed.search;
        catalogMenu->addChild(leading(std::make_shared<ActionElement>(renderer, N_("Search"), N_("Find books by title, author, or subject"), [this, described]() {
            textEntry = std::make_unique<TextEntry>(renderer, leftPageFrameBuffer, rightPageFrameBuffer, Translation::format(_("Search %s"), {Renderer::isolated(library.name)}),
                                                    N_("Type words from a title, an author, or a subject, then choose Done."));
            textEntryDone = [this, described](const std::string &terms) {
                // A template, OpenSearch's or a URI template, is used as it is; any other
                // address is an OpenSearch description to read one from.
                if (library.search.empty() && described.find('{') != std::string::npos) library.search = described;
                if (library.search.empty()) {
                    std::string description;
                    Http::Credentials login{library.user, library.password, library.scheme};
                    bool loggingIn = !library.user.empty() || !library.password.empty();
                    // An OpenSearch description is a few hundred bytes.
                    Http::Response response = Http::getText(described, description, 64 * 1024, nullptr, loggingIn ? &login : nullptr);
                    if (response.ok()) library.search = Opds::searchTemplate(description.data(), description.size(), response.url);
                }
                if (library.search.empty()) {
                    Device::getInstance().notificationHandler->drawNotification(Translation::format(_("%s cannot be searched."), {Renderer::isolated(library.name)}));
                    vTaskDelay(pdMS_TO_TICKS(2500));
                    renderer->epd.forceRefresh();
                }
                else openCatalog(Opds::searchUrl(library.search, terms));
                drawMenu();
            };
            textEntry->show();
        })));
    }
    for (const Opds::Entry &entry : feed.entries) {
        if (!entry.isBook()) {
            std::string target = entry.feed;
            std::string detail = entry.author.empty() ? entry.summary : entry.author;
            catalogMenu->addChild(leading(std::make_shared<ActionElement>(renderer, entry.title, detail,
                                                                  [this, target]() { openCatalog(target); drawMenu(); })));
            continue;
        }
        for (const Opds::Link *file : entry.downloads()) {
            Opds::Link link = *file;
            std::string title = entry.title, detail = link.title.empty() ? link.type : link.title;
            if (link.length > 0)
                detail = Translation::format(_("%1$s, %2$s MB"), {detail, std::to_string((link.length + 51200) / 102400 / 10) + "." +
                                                                          std::to_string((link.length + 51200) / 102400 % 10)});
            auto item = std::make_shared<ActionElement>(renderer, Translation::format(_("Download %s"), {Renderer::isolated(title)}), detail, nullptr);
            std::weak_ptr<ActionElement> weak = item;
            item->setAction([this, link, title, weak]() { downloadBook(link, title, weak.lock()); });
            catalogMenu->addChild(item);
        }
        for (const Opds::Link &related : entry.related) {
            // A book offered as several entries, as Gutenberg offers it with and without
            // images, lists the same related feeds with each.
            bool seen = false;
            for (const Opds::Entry &earlier : feed.entries) {
                if (&earlier == &entry) break;
                for (const Opds::Link &other : earlier.related) seen |= other.href == related.href;
            }
            if (seen) continue;
            std::string target = related.href;
            catalogMenu->addChild(leading(std::make_shared<ActionElement>(renderer, related.title, std::string(),
                                                                  [this, target]() { openCatalog(target); drawMenu(); })));
        }
    }
    if (!feed.next.empty()) {
        std::string next = feed.next;
        catalogMenu->addChild(leading(std::make_shared<ActionElement>(renderer, N_("More"), N_("The next page"),
                                                              [this, next]() { openCatalog(next); drawMenu(); })));
    }
    // A catalog added by address can be removed from its first feed.
    if (library.saved && catalogHistory.empty()) {
        catalogMenu->addChild(std::make_shared<ActionElement>(renderer, N_("Remove from Network libraries"),
                                                              library.url, [this]() {
            Library removed = library;
            removed.saved = false;
            keepCatalog(removed);
            openLibraries();
            currentElement = librariesMenu;
            renderer->epd.forceRefresh();
            drawMenu();
        }));
    }
    if (selected > 0 && selected < (int)catalogMenu->children.size()) catalogMenu->selectedChildIndex = selected;
    renderer->epd.forceRefresh();
}

// Ask for the login a catalog wants, user name then password, keep it, and read the feed
// again with it.
void MenuHandler::askForLogin(const std::string &url)
{
    build();
    textEntry = std::make_unique<TextEntry>(renderer, leftPageFrameBuffer, rightPageFrameBuffer, _("User name"),
                                            Translation::format(_("Type the user name for %s, then choose Done."), {Renderer::isolated(library.name)}), library.user);
    textEntryDone = [this, url](const std::string &user) {
        library.user = user;
        // Basic over plain HTTP sends the password as it is typed, which anyone on the
        // network can read; HTTPS, or Digest, does not.
        std::string name = Renderer::isolated(library.name);
        textEntry = std::make_unique<TextEntry>(renderer, leftPageFrameBuffer, rightPageFrameBuffer, _("Password"),
            Translation::format(library.plainLogin ? _("Type the password for %s, then choose Done. It will be sent unencrypted, so anyone on the network could read it.")
                                                   : _("Type the password for %s, then choose Done."), {name}), library.password);
        textEntryDone = [this, url](const std::string &password) {
            // A login given again is accepted by whatever scheme the server asks for now.
            library.password = password;
            library.scheme.clear();
            if (!library.adding) keepCatalog(library);
            openCatalog(url, false);
            drawMenu();
        };
        textEntry->show();
    };
    textEntry->show();
}

// A loading bar on the page shown, between its title and its items, as a browser shows
// one: filled as far as the body has arrived, or, when its length is not known, a quarter
// of the width moving along as it arrives. It is updated about twice a second, with the
// fast partial waveform.
void MenuHandler::showProgress(int64_t received, int64_t length)
{
    build();
    int64_t now = esp_timer_get_time();
    bool done = length > 0 && received >= length;
    if (received > 0 && !done && now - progressShownAt < 1000000) return;   // once a second
    progressShownAt = now;
    MenuMetrics m = menuMetrics(renderer);
    const int side = boardPixels(8), height = boardPixels(4);
    int width = EPD_HEIGHT - 2 * side, y = EPD_WIDTH - m.statusTop - m.titleHeight - m.line / 2 - height / 2;
    renderer->framebuffer = leftPageFrameBuffer;
    renderer->drawUiRectangle(side, y, width, height, false);
    if (length > 0) renderer->drawUiRectangle(side, y, (int)(width * std::min<int64_t>(received, length) / length), height, true);
    else {
        int segment = width / 4, travel = width - segment;
        int at = (int)((received / 16384) * (travel / 8) % (2 * travel));
        renderer->drawUiRectangle(side + (at < travel ? at : 2 * travel - at), y, segment, height, true);
    }
    renderer->epd.deferFullRefresh = true;
    renderer->epd.DisplayPicturePartial(true, leftPageFrameBuffer, 0, 0, EPD_HEIGHT, EPD_WIDTH);
    renderer->epd.deferFullRefresh = false;
}

// Download a book into /sdcard/Downloads, named for its title, and add it to the library.
// The loading bar shows its progress; once it is in the library, its item says so.
void MenuHandler::downloadBook(const Opds::Link &link, const std::string &title, std::shared_ptr<ActionElement> item)
{
    build();
    NotificationHandler *notices = Device::getInstance().notificationHandler;
    std::string name;
    for (unsigned char c : title) name += (isalnum(c) || c >= 0x80 || strchr(" -_,.'()", c)) ? (char)c : '_';
    if (name.size() > 80) name.resize(80);
    const char *extension = link.type.find("epub") != std::string::npos ? ".epub"
                          : link.type.find("text/plain") != std::string::npos ? ".txt" : ".cbz";
    mkdir("/sdcard/Downloads", 0777);
    std::string path = "/sdcard/Downloads/" + name + extension, partial = path + ".part", downloaded;
    showProgress(0, -1);
    std::string message;
    if (Wifi::join() != Wifi::Result::Connected) message = _("Connect to a Wi-Fi network first.");
    else if (FILE *file = fopen(partial.c_str(), "wb")) {
        auto unwind_file = Memory::onUnwind([&] { if (file) fclose(file); });
        Http::Credentials login{library.user, library.password, library.scheme};
        bool loggingIn = !library.user.empty() || !library.password.empty();
        Http::Response response = Http::get(link.href, [&](const char *data, size_t length) {
            return fwrite(data, 1, length, file) == length;
        }, 60000, [this](int64_t received, int64_t length) { showProgress(received, length); }, loggingIn ? &login : nullptr);
        bool written = Memory::released(file, fclose) == 0;
        if (response.ok() && written) {
            remove(path.c_str());
            rename(partial.c_str(), path.c_str());
            BookHandler *books = Device::getInstance().bookHandler;
            books->addBook(path);
            books->organize();
            layoutLibraryMenu();
            if (item) item->elementDescription = N_("In the library, in Downloads");
            downloaded = path;
        }
        else {
            remove(partial.c_str());
            message = Translation::format(_("The download failed: %s"),
                {response.error.empty() ? Translation::format(_("status %s"), {std::to_string(response.status)}) : response.error});
        }
    }
    else message = _("Cannot write the book to the card.");
    if (!message.empty()) {
        notices->drawNotification(message);
        vTaskDelay(pdMS_TO_TICKS(2500));
        renderer->epd.forceRefresh();
    }
    drawMenu();
    // Once downloaded, the book can be opened at once, or the catalog browsed further.
    if (!downloaded.empty()) {
        choiceBar = std::make_unique<ChoiceBar>(renderer, leftPageFrameBuffer, Translation::format(_("Downloaded %s."), {Renderer::isolated(title)}),
                                                std::vector<std::string> {_("Back to the catalog"), _("Open book")}, 1);
        choiceDone = [this, downloaded](int chosen) {
            Book *book = chosen == 1 ? Device::getInstance().bookHandler->findBookByPath(downloaded) : nullptr;
            if (book) openBook(book);
            else drawMenu();
        };
        choiceBar->show();
    }
}

// The Wi-Fi status: the network the reader is connected to, though the radio is off
// until a feature needs it.
std::string MenuHandler::wifiStatus()
{
    std::string ssid, password;
    if (!Wifi::online() || !savedNetworkShown(ssid, password)) {
        std::string why = Wifi::failure();
        return why.empty() ? std::string(_("Not connected")) : why;
    }
    return Translation::format(_("Connected to %s"), {Renderer::isolated(ssid)});
}

// Settings offers the known networks directly, after the Wi-Fi menu: "Disconnect from" the
// one joined while online, else "Connect to" the strongest in range with its saved
// password. Without a known network it is left out.
void MenuHandler::updateWifiShortcut()
{
    // Its place is after the Wi-Fi menu, which a board without radios does not list.
    if (!BOARD_RADIOS) return;
    build();
    std::shared_ptr<UIElement> item;
    std::string ssid, password;
    size_t known = knownNetworksShown().size();
    if (known && savedNetworkShown(ssid, password)) {
        if (Wifi::online())
            item = std::make_shared<ActionElement>(renderer, Translation::format(_("Disconnect from %s"), {Renderer::isolated(ssid)}), wifiStatus(), [this]() {
                stopWebTransfer();
                stopCalibre();
                Wifi::setOnline(false);
                Wifi::clearFailure();
                Wifi::stop();
                updateWifiShortcut();
                drawMenu();
            });
        else if (known == 1)
            item = std::make_shared<ActionElement>(renderer, Translation::format(_("Connect to %s"), {Renderer::isolated(ssid)}), N_("With its saved password"),
                                                   [this]() { connectKnown(); });
        else
            item = std::make_shared<ActionElement>(renderer, N_("Connect to Wi-Fi"),
                                                   Translation::format(Translation::ngettext("The strongest in range of its %s saved network",
                                                                                "The strongest in range of its %s saved networks", known),
                                                       {std::to_string(known)}),
                                                   [this]() { connectKnown(); });
        item->setParent(settingsMenu);
    }
    // The item replaces the one before it in place, so the selection stays on it.
    auto &items = settingsMenu->children;
    int index = std::find(items.begin(), items.end(), wifiMenu) - items.begin() + 1;
    if (wifiShortcut && item) items[index] = item;
    else if (wifiShortcut) {
        items.erase(items.begin() + index);
        if (settingsMenu->selectedChildIndex >= index) settingsMenu->selectedChildIndex = std::max(0, settingsMenu->selectedChildIndex - 1);
    }
    else if (item) {
        items.insert(items.begin() + index, item);
        if (settingsMenu->selectedChildIndex >= index) settingsMenu->selectedChildIndex++;
    }
    wifiShortcut = item;
}

// The main menu's item for the web server, after Transfer files: what starts it, or, while it runs, where to find it.
void MenuHandler::updateWebTransferItem()
{
    build();
    if (WebServer::running()) {
        // What the server last did takes the address's line, so a transfer from a browser or
        // the diptyx tool shows on the device as it goes.
        webTransferItem->elementName = N_("Stop transferring files over Wi-Fi");
        webTransferItem->elementDescription = Translation::format(_("Browse to %s"), {"http://" + Wifi::hostname() + ".local/"});
        webTransferItem->elementExtraDescription = !webActivity.empty() ? webActivity
                                                                        : Translation::format(_("or %s"), {"http://" + Wifi::address() + "/"});
    }
    else {
        webTransferItem->elementName = N_("Transfer files over Wi-Fi");
        webTransferItem->elementDescription = N_("Move files with a web browser on your network");
        webTransferItem->elementExtraDescription = "";
    }
}

// Start the web server, rejoining the network, or stop it. It runs while the device is
// used, until stopped here, by standby, or after WEB_IDLE_US without a request.
void MenuHandler::toggleWebTransfer()
{
    build();
    NotificationHandler *notices = Device::getInstance().notificationHandler;
    if (WebServer::running()) stopWebTransfer();
    else {
        std::string ssid, password, message;
        if (!Wifi::online() || !Wifi::savedNetwork(ssid, password))
            message = _("Connect to a Wi-Fi network first.");
        else {
            notices->drawNotification(_("Connecting to Wi-Fi"));
            Wifi::Result joined = Wifi::join(20000, &ssid);
            if (joined == Wifi::Result::NotFound) message = _("No saved network is in range.");
            else if (joined != Wifi::Result::Connected) message = Translation::format(_("Could not connect to %s."), {Renderer::isolated(ssid)});
            else if (!WebServer::start()) message = _("The web server could not be started.");
            else WebServer::publishLibrary(libraryJson());
        }
        if (!message.empty()) {
            releaseRadio();
            notices->drawNotification(message);
            vTaskDelay(pdMS_TO_TICKS(3000));
        }
        updateWebTransferItem();
    }
    renderer->epd.forceRefresh();
    drawMenu();
}

void MenuHandler::stopWebTransfer()
{
    build();
    if (!WebServer::running()) return;
    WebServer::stop();
    releaseRadio();
    updateWebTransferItem();
}

// The main menu's item for calibre's wireless connection, after the web server's: what
// starts it, or, while it runs, where calibre is or what it is sending; after a session,
// why it ended.
void MenuHandler::updateCalibreItem()
{
    build();
    std::string status = Calibre::status();
    calibreItem->elementName = Calibre::running() ? N_("Disconnect from Calibre") : N_("Connect to Calibre");
    calibreItem->elementDescription = status.empty() ? N_("Calibre's wireless connection") : status;
}

// Rejoin the network and look for calibre, or disconnect from it. The session runs until
// calibre disconnects, until stopped here, or by standby.
void MenuHandler::toggleCalibre()
{
    build();
    NotificationHandler *notices = Device::getInstance().notificationHandler;
    if (Calibre::running()) stopCalibre();
    else {
        std::string ssid, password, message;
        if (!Wifi::online() || !Wifi::savedNetwork(ssid, password))
            message = _("Connect to a Wi-Fi network first.");
        else {
            notices->drawNotification(_("Connecting to Wi-Fi"));
            Wifi::Result joined = Wifi::join(20000, &ssid);
            if (joined == Wifi::Result::NotFound) message = _("No saved network is in range.");
            else if (joined != Wifi::Result::Connected) message = Translation::format(_("Could not connect to %s."), {Renderer::isolated(ssid)});
            else if (publishCardToCalibre(), !Calibre::start()) message = _("The Calibre connection could not be started.");
        }
        if (!message.empty()) {
            releaseRadio();
            notices->drawNotification(message);
            vTaskDelay(pdMS_TO_TICKS(3000));
        }
    }
    updateCalibreItem();
    renderer->epd.forceRefresh();
    drawMenu();
}

// Calibre is told of every book in the library, to fetch or delete.
void MenuHandler::publishCardToCalibre()
{
    build();
    std::vector<Calibre::CardBook> card;
    for (Book *book : Device::getInstance().bookHandler->bookList)
        // A book that could not be read has no author, only the library's label for it.
        if (book) card.push_back({book->path, book->title, book->badParse ? std::string() : book->author,
                                  book->badParse ? std::string() : book->sortAuthor});
    Calibre::publishCard(std::move(card));
}

// When calibre ends the session, the radio stops, unless something else uses it.
void MenuHandler::calibreEnded()
{
    build();
    if (currentElement != librariesMenu && currentElement != catalogMenu) releaseRadio();
}

void MenuHandler::stopCalibre()
{
    build();
    if (!Calibre::running()) return;
    Calibre::stop();
    releaseRadio();
    updateCalibreItem();
}

// Connect and save the network, then report it.
void MenuHandler::connectTo(const std::string &ssid, const std::string &password, int channel)
{
    Device::getInstance().notificationHandler->drawNotification(Translation::format(_("Connecting to %s"), {Renderer::isolated(ssid)}));
    Wifi::Result result = Wifi::connect(ssid, password, channel);
    if (result == Wifi::Result::Connected) Wifi::saveNetwork(ssid, password);
    if (result == Wifi::Result::WrongPassword) refusedPasswords[ssid] = password;
    else if (result == Wifi::Result::Connected) refusedPasswords.erase(ssid);
    reportConnection(result, ssid);
}

// Join the strongest known network in range, then report it.
void MenuHandler::connectKnown()
{
    Device::getInstance().notificationHandler->drawNotification(_("Connecting to Wi-Fi"));
    std::string ssid;
    Wifi::Result result = Wifi::joinKnown(ssid);
    reportConnection(result, ssid);
}

// Set the clock and say how joining went. The reader is then online, but nothing uses the
// network yet, so the radio is stopped again.
void MenuHandler::reportConnection(Wifi::Result result, const std::string &ssid)
{
    NotificationHandler *notices = Device::getInstance().notificationHandler;
    std::string message;
    switch (result)
    {
    case Wifi::Result::Connected:
    {
        Wifi::setOnline(true);
        std::string server;
        bool clock = Wifi::setClock(15000, server);
        std::string address = Wifi::address();
        // TRANSLATORS: the network joined, the device's address, and the time.
        std::string name = Renderer::isolated(ssid);
        std::string now = clock ? Device::getInstance().clockText() : "";
        if (clock) wifiTimeServer = server;
        message = !clock ? Translation::format(_("Connected to %1$s as %2$s. No time server answered."), {name, address})
                : now.empty() ? Translation::format(_("Connected to %1$s as %2$s."), {name, address})
                : Translation::format(_("Connected to %1$s as %2$s. The time is %3$s."), {name, address, now});
        break;
    }
    case Wifi::Result::WrongPassword:
        message = Translation::format(_("The password for %s was not accepted."), {Renderer::isolated(ssid)});
        break;
    case Wifi::Result::NotFound:
        message = ssid.empty() ? std::string(_("No saved network is in range.")) : Translation::format(_("%s is out of range."), {Renderer::isolated(ssid)});
        break;
    default:
        message = Translation::format(_("Could not connect to %s."), {Renderer::isolated(ssid)});
        break;
    }
    releaseRadio();
    updateWifiShortcut();
    // The menu shows the status, and the network joined as saved.
    if (!wifiMenu->children.empty()) layoutWifiMenu();
    notices->drawNotification(message);
    vTaskDelay(pdMS_TO_TICKS(4000));
    renderer->epd.forceRefresh();
    drawMenu();
}

void MenuHandler::leftButtonAction()
{
    build();
    if (auto menu = std::static_pointer_cast<MenuElement>(currentElement)) {
        if(menu->children.size()>0 && menu->children[menu->selectedChildIndex]->getType()==UIElementType::HorizontalMenu)
        {
            if(auto horizontalMenu = std::static_pointer_cast<HorizontalMenuElement>(menu->children[menu->selectedChildIndex]))
            {
                if(horizontalMenu->children.size()>0 && horizontalMenu->children[horizontalMenu->selectedChildIndex]->getType()==UIElementType::DropdownSub)
                {
                    auto dropDownElement = std::static_pointer_cast<DropdownElement>(horizontalMenu->children[horizontalMenu->selectedChildIndex]);
                    if(dropDownElement->selected)
                    {
                        dropDownElement->selected = false;
                        dropDownElement->ReadValue();
                        drawMenu();
                        return;
                    }
                }
            }
        }
        if(auto picker = openPicker(menu)) // cancels
        {
            picker->selected = false;
            picker->ReadValue();
            renderer->epd.forceRefresh();
            drawMenu();
        }
        else if(menu->children.size()>0 && menu->children[menu->selectedChildIndex]->getType()==UIElementType::Value &&
        std::static_pointer_cast<ValueElement>(menu->children[menu->selectedChildIndex])->selected)
        {
            //if(!this->buzzDisabled) Device::buzz();
            auto valueElement = std::static_pointer_cast<ValueElement>(menu->children[menu->selectedChildIndex]);
            if(valueElement->selectedValueIndex>0 || valueElement->infinitescrolling==true) valueElement->selectedValueIndex--;
            if(valueElement->selectedValueIndex<0) valueElement->selectedValueIndex += valueElement->values.size();
            drawValuePartial();
            //if(!this->buzzDisabled) Device::buzz();
        }
        else if(menu->children.size()>0 && menu->children[menu->selectedChildIndex]->getType()==UIElementType::HorizontalMenu && std::static_pointer_cast<HorizontalMenuElement>(menu->children[menu->selectedChildIndex])->selectedChildIndex>0)
        {
            //if(!this->buzzDisabled) Device::buzz();
            auto element = std::static_pointer_cast<HorizontalMenuElement>(menu->children[menu->selectedChildIndex]);
            if(element->selectedChildIndex > 0) element->selectedChildIndex--;
            drawMenu();
        }
        else if (bookToReturnTo && currentElement==readSettingsMenu) {
            Book *book = bookToReturnTo;
            bookToReturnTo = nullptr;
            currentElement = elementBeforeBookSettings;
            openBook(book);
        }
        else if (auto parent = menu->getParent()) {
            // parent is always a MenuElement
            auto parentMenu = std::static_pointer_cast<MenuElement>(parent);

            // Find this menu inside parent's children
            for (int i = 0; i < parentMenu->children.size(); i++) {
                if (parentMenu->children[i] == currentElement) {
                    parentMenu->selectedChildIndex = i;
                    break;
                }
            }

            //if(!this->buzzDisabled) Device::buzz();
            this->currentElement = parent;
            menu->left();
            //Device::getInstance().bookHandler->refreshFavorites();
            renderer->epd.forceRefresh();
            drawMenu();
            //if(!this->buzzDisabled) Device::buzz();
        }
    }
}

void MenuHandler::layoutLibraryMenu()
{
    build();
    libraryMenu->children.clear();

    favoriteBooksFolder->initChildren();
    libraryMenu->addChild(librarySubMenuElement);
    libraryMenu->addChild(favoriteBooksFolder);


    // Select the library groups based on the current sorting method
    std::vector<Folder>* selectedFolders  = nullptr;

    switch (Device::getInstance().deviceSettings.bookSortingMethod)
    {
        case BookSortingMethod::Author:
            selectedFolders  = &Device::getInstance().bookHandler->authorList;
            break;

        case BookSortingMethod::Folder:
            selectedFolders  = &Device::getInstance().bookHandler->folderList;
            break;

        case BookSortingMethod::Alphabetical:
            selectedFolders  = &Device::getInstance().bookHandler->alphabeticList;
            break;

        default:
            return;
    }

    // Create an alphabetically sorted copy. Authors sort as their books give them, surname
    // first.
    std::vector<Folder> sortedFolders = *selectedFolders;

    std::sort(sortedFolders.begin(), sortedFolders.end(),
        [](const Folder& a, const Folder& b) {
            const std::string &an = a.sortName.empty() ? a.name : a.sortName;
            const std::string &bn = b.sortName.empty() ? b.name : b.sortName;
            return strcasecmp(an.c_str(), bn.c_str()) < 0;
        });

    // Populate the menu
    for (auto& folder : sortedFolders)
    {
        auto folderElement = std::make_shared<FolderElement>(renderer, &folder);
        folderElement->initChildren();
        libraryMenu->addChild(folderElement);
    }
    if (libraryMenu->spreadsNeeded() <= 1) return;

    // A library too long for one spread is shown as letter ranges ("A–C", "Sa–Sm") of about
    // equal size, as many as one spread holds, each with its first and last entries beneath
    // it as guide words: ranges of authors or folders, or, sorted by title, of the books
    // themselves, in place of the title view's fixed first letters. Books that could not be
    // read keep their own folder, first.
    std::vector<std::shared_ptr<UIElement>> folders(libraryMenu->children.begin() + 2, libraryMenu->children.end());
    libraryMenu->children.resize(2);
    bool byTitle = Device::getInstance().deviceSettings.bookSortingMethod == BookSortingMethod::Alphabetical;
    std::vector<std::shared_ptr<UIElement>> apart; // the unreadable books' folder
    std::vector<std::string> keys, names;
    std::vector<Book*> books;
    if (byTitle) {
        for (size_t i = 0; i < sortedFolders.size(); i++) {
            if (sortedFolders[i].sortName == "\x01") apart.push_back(folders[i]);
            else books.insert(books.end(), sortedFolders[i].bookList.begin(), sortedFolders[i].bookList.end());
        }
        books = sortedByTitle(books);
        for (Book *book : books) {
            keys.push_back(sortTitle(book));
            names.push_back(book->title);
        }
    } else {
        for (size_t i = 0; i < sortedFolders.size(); i++) {
            if (sortedFolders[i].sortName == "\x01") {
                apart.push_back(folders[i]);
                continue;
            }
            // Guide words as the list sorts: an author's sort name ("Christie, Agatha").
            keys.push_back(sortedFolders[i].sortName.empty() ? folders[i]->shownName() : sortedFolders[i].sortName);
            names.push_back(keys.back());
        }
        folders.erase(std::remove_if(folders.begin(), folders.end(),
                                     [&](const std::shared_ptr<UIElement> &f) { return std::find(apart.begin(), apart.end(), f) != apart.end(); }),
                      folders.end());
    }
    auto guide = [&](const LetterRange &range) { return names[range.first] + " – " + names[range.end - 1]; };
    // As many ranges as the library's one spread holds, filling both its pages, so each is as
    // short as can be, but of at least two entries: a range takes two lines (its label and its
    // guide words), so stand-ins of two lines measure them.
    auto standIn = [&]() { return std::make_shared<LetterGroupElement>(renderer, "M", "M"); };
    std::vector<LetterRange> ranges;
    int most = 2;
    libraryMenu->children.resize(2);
    for (const auto &f : apart) libraryMenu->children.push_back(f);
    while (libraryMenu->spreadsNeeded() <= 1) {
        libraryMenu->children.push_back(standIn());
        most++;
    }
    most = std::max(2, most - 3); // the stand-ins that fit, the last having overflowed
    int groups = std::min(most, std::max(2, (int)keys.size() / 2));
    ranges = letterRanges(keys, groups);
    libraryMenu->children.resize(2);
    for (const auto &f : apart) libraryMenu->addChild(f);
    for (const LetterRange &range : ranges) {
        if (byTitle) {
            Folder folder(range.label);
            folder.bookList.assign(books.begin() + range.first, books.begin() + range.end);
            auto group = std::make_shared<FolderElement>(renderer, &folder);
            group->initChildren();
            group->elementDescription = guide(range);
            group->subtitle = guide(range);  // under its title when open
            libraryMenu->addChild(group);
        } else {
            auto group = std::make_shared<LetterGroupElement>(renderer, range.label, guide(range));
            group->subtitle = guide(range);
            group->inset = ENGRAVING_LIBRARY_INSET;
            for (int i = range.first; i < range.end; i++) group->addChild(folders[i]);
            libraryMenu->addChild(group);
        }
    }
}

void MenuHandler::SetBookElementActive(Book* book)
{
    build();
    if (book == nullptr)
        return;

    // The book's folder, found through the letter ranges a long library is shown in, each
    // level's entry selected on the way, so going back retraces the path. Favorite Books,
    // which holds the same books again, is passed over.
    std::function<bool(const std::shared_ptr<MenuElement> &)> find = [&](const std::shared_ptr<MenuElement> &menu) {
        for (size_t i = 0; i < menu->children.size(); i++) {
            const auto &child = menu->children[i];
            if (child == favoriteBooksFolder) continue;
            if (child->getType() == UIElementType::Book && std::static_pointer_cast<BookElement>(child)->book == book) {
                currentElement = menu;
                menu->selectedChildIndex = i;
                return true;
            }
            if ((child->getType() == UIElementType::Folder || child->getType() == UIElementType::Menu) &&
                find(std::static_pointer_cast<MenuElement>(child))) {
                menu->selectedChildIndex = i;
                return true;
            }
        }
        return false;
    };
    find(libraryMenu);
}


void MenuHandler::updateSettingsValues() {
    build();
    // Only values read settings: a menu's actions (such as Device settings' Check card and library)
    // are no ValueElements, and casting one to read it fails at every start.
    for (const auto &menu : {readSettingsMenu, deviceSettingsMenu, einkSettingsMenu})
        for (const auto &child : menu->children)
            if (child->getType() == UIElementType::Value)
                std::static_pointer_cast<ValueElement>(child)->ReadValue();
    for (const auto &child : librarySubMenuElement->children)
        if (child->getType() == UIElementType::DropdownSub) std::static_pointer_cast<DropdownElement>(child)->ReadValue();
}

// Returns a picker of the font families, as the menus list them, that stores a family
// index. The book font and menu font settings both use it.
std::shared_ptr<ValueElement> MenuHandler::familyPicker(const std::string &name, const std::string &description, int *setting)
{
    build();
    auto picker = std::make_shared<ValueElement>(renderer, name, description, std::vector<int>(), std::vector<std::string>(), setting);
    fillFamilyPicker(*picker);
    picker->infinitescrolling = true;
    picker->picker = true;
    return picker;
}

void MenuHandler::fillFamilyPicker(ValueElement &picker)
{
    build();
    picker.values.clear();
    picker.valueDescriptions.clear();
    for(int i=0;i<(int)renderer->fontHandler.families.size();i++)
    {
        picker.valueDescriptions.push_back(renderer->fontHandler.families[i].label);
        picker.values.push_back(i);
    }
    picker.selectedValueIndex = 0;
    picker.ReadValue();
}

void MenuHandler::refillFontPickers()
{
    build();
    fillFamilyPicker(*fontSelectBox);
    fillFamilyPicker(*menuFontBox);
    updateFontSize();
    updateMenuSize();
}

bool MenuHandler::showingFontPickers() const
{
    if (!built) return false;   // nothing shown yet
    return currentElement == readSettingsMenu || currentElement == deviceSettingsMenu;
}

bool MenuHandler::steppingValue() const
{
    if (!built || !currentElement || currentElement->getType() != UIElementType::Menu) return false;
    auto menu = std::static_pointer_cast<MenuElement>(currentElement);
    if (menu->children.empty() || menu->children[menu->selectedChildIndex]->getType() != UIElementType::Value) return false;
    auto value = std::static_pointer_cast<ValueElement>(menu->children[menu->selectedChildIndex]);
    return value->selected && !value->picker;
}

void MenuHandler::cancelSteppingValue()
{
    if (!steppingValue()) return;
    auto menu = std::static_pointer_cast<MenuElement>(currentElement);
    auto value = std::static_pointer_cast<ValueElement>(menu->children[menu->selectedChildIndex]);
    value->selected = false;
    value->ReadValue();
    drawMenu();
}

void MenuHandler::layoutFontSelect()
{
    build();
    fontSelectBox = familyPicker(N_("Font"), N_("Font used for text in books"), &(Device::getInstance().renderSettings.fontFamily));
    readSettingsMenu->addChild(fontSelectBox);
}

void MenuHandler::updateFontSelect()
{
    build();
    for(int i=0;i<fontSelectBox->valueDescriptions.size();i++)
    {
        if(renderer->fontHandler.families[fontSelectBox->values[i]].name==renderer->fontHandler.currentFont.family) fontSelectBox->selectedValueIndex=i;

    }
}

// Offer a family's sizes in a size picker, selecting the one nearest pixels, and return it.
int MenuHandler::fillSizePicker(ValueElement &picker, int family, int pixels)
{
    build();
    auto &families = renderer->fontHandler.families;
    picker.values.clear();
    picker.valueDescriptions.clear();
    picker.selectedValueIndex = 0;
    if (family < 0 || family >= (int)families.size()) return pixels;
    for (auto [offered, decipoints] : families[family].sizes())
    {
        if (abs(offered - pixels) < abs(picker.values.empty() ? INT_MAX : picker.values[picker.selectedValueIndex] - pixels))
            picker.selectedValueIndex = picker.values.size();
        picker.values.push_back(offered);
        picker.valueDescriptions.push_back(FontHandler::sizeName(decipoints));
    }
    return picker.values.empty() ? pixels : picker.values[picker.selectedValueIndex];
}

void MenuHandler::updateFontSize()
{
    build();
    // The font picker shows display names, and its values are family indexes.
    fillSizePicker(*fontSizeBox, fontSelectBox->values[fontSelectBox->selectedValueIndex], Device::getInstance().renderSettings.fontPoints);
}

// Offer the menu font's sizes in the menu text size picker, and move the setting to the
// nearest one.
void MenuHandler::updateMenuSize()
{
    if (!built) return;   // the size picker is filled as the menus are made (build)
    Device &device = Device::getInstance();
    device.deviceSettings.menuPixels = fillSizePicker(*menuSizeBox, device.deviceSettings.menuFont, device.deviceSettings.menuPixels);
}

void MenuHandler::updateFont()
{
    build();
    int family = fontSelectBox->values[fontSelectBox->selectedValueIndex];
    int fontSize = fontSizeBox->values[fontSizeBox->selectedValueIndex];
    renderer->fontHandler.loadFont(family, fontSize);
    Device::getInstance().renderSettings.fontPoints = renderer->fontHandler.currentFont.pixels;
    // The menus follow the book's family where they have none of their own (board.h).
    if (!BOARD_MENU_FONT && Device::getInstance().deviceSettings.menuFont != family) {
        Device::getInstance().renderSettings.fontFamily = family;
        Device::getInstance().applyMenuFont();
        updateMenuSize();
    }
}

// Menus spread their items across both pages, except Book settings, which shows a book
// page on the right.
bool MenuHandler::spread() const
{
    if (!built) return false;   // nothing shown yet
    return BOARD_PAGES > 1 && currentElement != readSettingsMenu;
}

// Draw the current menu into the page buffers. When the menu is spread across both pages,
// the battery is drawn on the right page.
void MenuHandler::renderMenu()
{
    build();
    renderer->framebuffer = this->leftPageFrameBuffer;
    std::static_pointer_cast<MenuElement>(currentElement)->renderElement(spread() ? rightPageFrameBuffer : nullptr);
    // The battery is on the spread's second page, which ↩ leaves free: the left one, when
    // the menus are mirrored.
    if (spread()) renderer->drawBattery(renderer->mirroring() ? leftPageFrameBuffer : rightPageFrameBuffer,
                                        Device::getInstance().getBatteryPercentage(), false);
    // A board of one page has the battery on it, beside ↩.
    else if (BOARD_PAGES == 1) renderer->drawBattery(leftPageFrameBuffer, Device::getInstance().getBatteryPercentage(), false);
    renderer->framebuffer = this->leftPageFrameBuffer;
    // Names the font picker drew for the first time are kept for its next showing.
    renderer->fontHandler.saveNamePictures();
}

// Moves (the selection's, a value's, a picker's) are drawn as drafts, in black and white,
// which take a third of a gray turn's time; the main loop finishes them in gray a second after
// the last. Sunlight mode asks for full updates in the interface instead.
bool MenuHandler::drafting() const
{
    return !Device::getInstance().deviceSettings.sunlightMode;
}

void MenuHandler::drawMenu() {
    build();
    // The library from the catalog, made when it is shown without being entered (leaving a
    // book returns to it).
    if (!BOARD_PSRAM && currentElement == libraryMenu && libraryMenu->children.empty()) openCatalogLibrary();
    owe(Owed::Menu);
}
void MenuHandler::drawMenuSelection() {
    build(); owe(Owed::Selection); }
void MenuHandler::drawValuePartial() {
    build(); owe(Owed::Value); }
void MenuHandler::drawEntry() {
    build(); owe(Owed::Selection); }

// Record what the screen owes, keeping the most asked for since it was last drawn: a value's
// redraw is part of the selection's, and both of the whole menu's. Unless the main loop is
// acting on input, it is drawn at once.
void MenuHandler::owe(Owed what)
{
    build();
    owed = std::max(owed, what);
    if (Device::getInstance().deferDraws) Device::getInstance().drawOwed = true;
    else drawOwed();
}

void MenuHandler::drawOwed()
{
    build();
    Owed what = owed;
    owed = Owed::None;
    switch (what) {
    case Owed::Menu: showMenu(); break;
    case Owed::Selection: showSelection(); break;
    case Owed::Value: showValue(); break;
    case Owed::None: break;
    }
}

void MenuHandler::showMenu()
{
    build();   ESP_LOGD("MenuHandler", "Draw menu called");
    // While the keyboard is open, it is what the menu shows; redraws (a change in USB
    // power, say) draw it again rather than the menu under it.
    if(textEntry) { textEntry->show(); return; }
    if(choiceBar) { choiceBar->show(); return; }
    Device::getInstance().clearButtonLatches();
    Device::getInstance().setLatchTimeOut(100000);
    // Going into a menu or out of one, or opening or closing a picker, takes the full update
    // the steps before it have made due, clearing their residue at a change of screen. A
    // change made while the screen is still catching up with the presses before it (an update
    // in flight, drafts or grays not yet finished) is drafted instead, as moves are, and the
    // full update waits for a change made at rest, or the book: 0.3 s where it took 1.6, and
    // each press after it waiting as long, when moving quickly through the library.
    bool hurried = drafting() && renderer->epd.hurried();
    {
        bool picker = openPicker(std::static_pointer_cast<MenuElement>(currentElement)) != nullptr;
        if ((currentElement.get() != shownElement || picker != shownPicker) && !hurried) renderer->epd.takeDueRefresh();
        shownElement = currentElement.get();
        shownPicker = picker;
    }
    //this->displayIdleCallbackReturn = nullptr;
    renderMenu();
    // An open picker is redrawn partially, however often. Closing it refreshes fully.
    renderer->epd.deferFullRefresh = openPicker(std::static_pointer_cast<MenuElement>(currentElement)) != nullptr;

    //renderer->epd.DisplayPicture(true, renderer->framebuffer);

    // Book settings shows a book page on the right. Opened from a book, it is the book's right
    // page. While the settings still match the book's, the page is copied as it was; after a
    // change, it is laid out again from its first word with the new settings. Otherwise it
    // is a sample page. A board of one page has no right page for it.
    bool bookPage = false;
    if(BOARD_PAGES > 1 && currentElement==readSettingsMenu)
    {
        renderer->clearScreenBuffer(rightPageFrameBuffer);
        Reader *reader = Device::getInstance().reader;
        bool shown = false;
        if(bookToReturnTo && reader)
        {
            if(bookToReturnTo->matchesRenderSettings(bookToReturnTo->getCurrentRenderSettings()))
            {
                memcpy(rightPageFrameBuffer, reader->rightPageFrameBuffer, FRAME_BYTES);
                shown = bookPage = true;
            }
            else
            {
                shown = reader->previewRightPage(rightPageFrameBuffer);
                if(!shown) renderer->clearScreenBuffer(rightPageFrameBuffer);
            }
        }
        if(!shown)
        {
            std::string page = showcasePage();
            HtmlParser *parser = nullptr;
            parser = new HtmlParser(page.data(), page.size(), "",0,nullptr,rightPageFrameBuffer,Device::getInstance().reader->leftPageFrameBuffer); //dump the right page into the readers framebuffer
            parser->parse();
            delete parser;
        }
    }
    if(BOARD_PAGES > 1 && !spread() && !bookPage) this->renderer->drawBattery(rightPageFrameBuffer,Device::getInstance().getBatteryPercentage(),true);
    if(hurried)
    {
        renderer->epd.draftPicture(true, leftPageFrameBuffer);
        renderer->epd.draftPicture(false, rightPageFrameBuffer);
    }
    else renderer->epd.DisplayPictureBoth(leftPageFrameBuffer,rightPageFrameBuffer);
    sentPages();

}

// The example page beside Book settings, its table filled with the settings' values as the
// menu shows them: each {Name} is the value of the setting of that name, and {Margins} the
// horizontal and vertical margins, one value when they are equal.
std::string MenuHandler::showcasePage()
{
    build();
    std::string page(pageShowcase.getPage(), pageShowcase.size());
    auto escaped = [](const std::string &text) {
        std::string out;
        for (char c : text) out += c == '&' ? "&amp;" : c == '<' ? "&lt;" : std::string(1, c);
        return out;
    };
    for (size_t open = page.find('{'); open != std::string::npos; open = page.find('{', open + 1)) {
        size_t close = page.find('}', open);
        if (close == std::string::npos) break;
        std::string name = page.substr(open + 1, close - open - 1);
        if (name.empty() || name.find_first_of("{};:\n") != std::string::npos) continue; // CSS, not a name
        std::string value;
        if (name == "Margins") {
            std::string across = valueByName("Horizontal margin"), down = valueByName("Vertical margin");
            value = across == down ? across : across + " and " + down;
        } else {
            value = valueByName(name);
        }
        value = escaped(value);
        page.replace(open, close - open + 1, value);
        open += value.size() ? value.size() - 1 : 0;
    }
    return page;
}

// Moving the selection changes only the menu's pages, so redraw them as a turn. A spread's
// two pages update together.
void MenuHandler::showSelection()
{
    build();
    // An open text box or choice bar is what the menu shows, and draws its own changes.
    if (textEntry) { textEntry->drawChange(drafting()); return; }
    if (choiceBar) { choiceBar->draw(drafting()); return; }
    Device::getInstance().clearButtonLatches();
    Device::getInstance().setLatchTimeOut(100000);
    auto menu = std::static_pointer_cast<MenuElement>(currentElement);
    int pageBefore = menu->pageStart;
    // Within the page shown, and with the pages as the menu last sent them (no other screen
    // sent since, which would have drawn over them), only the two rows the move changes are
    // drawn again.
    bool rowsOnly = menuSent == renderer->epd.updates && sentMenu == menu.get() &&
                    menu->renderSelection(leftPageFrameBuffer, spread() ? rightPageFrameBuffer : nullptr);
    if (!rowsOnly) renderMenu();
    bool newPage = menu->pageStart != pageBefore;
    if (drafting()) {
        // The selection moves in drafts, finished in gray after a pause.
        renderer->epd.draftPicture(true, leftPageFrameBuffer);
        if (spread()) renderer->epd.draftPicture(false, rightPageFrameBuffer);
        sentPages();
        if (newPage) Device::getInstance().restartRepeatTiming();
        return;
    }
    renderer->epd.deferFullRefresh = !renderer->epd.forcedFullRefresh;
    if (spread()) renderer->epd.DisplayPictureBoth(leftPageFrameBuffer, rightPageFrameBuffer);
    else renderer->epd.DisplayPicturePartial(true, leftPageFrameBuffer, 0, 0, EPD_HEIGHT, EPD_WIDTH);
    renderer->epd.deferFullRefresh = false;
    sentPages();
    if (newPage) Device::getInstance().restartRepeatTiming();

}

void MenuHandler::showValue()
{
    build();ESP_LOGI("MenuHandler", "Draw value called");
    if (textEntry || choiceBar) { showSelection(); return; }
    Device::getInstance().clearButtonLatches();
    Device::getInstance().setLatchTimeOut(200000);
  
    // An open picker is redrawn alone, over the menu already drawn, and partially, however
    // often. Closing it refreshes fully.
    auto menu = std::static_pointer_cast<MenuElement>(currentElement);
    auto activeValueElement = std::static_pointer_cast<ValueElement>(menu->children[menu->selectedChildIndex]);
    unsigned char *page = activeValueElement->onRight ? rightPageFrameBuffer : leftPageFrameBuffer;
    auto picker = openPicker(menu);
    if (picker && picker->pickerWidth > 0) {
        renderer->framebuffer = page;
        picker->renderPicker();
        renderer->framebuffer = leftPageFrameBuffer;
    }
    else renderMenu();
    renderer->epd.deferFullRefresh = picker != nullptr;

    int x = activeValueElement->drawValueXPos;
    int y = activeValueElement->drawValueYPos;
    int width = EPD_HEIGHT - x; // to the page edge, covering the widest value
    int height = activeValueElement->drawValueHeight;
    if(activeValueElement->picker)
    {
        x = activeValueElement->pickerX;
        y = activeValueElement->pickerY;
        width = activeValueElement->pickerWidth;
        height = activeValueElement->pickerHeight;
    }


    if (drafting()) renderer->epd.draftPicture(!activeValueElement->onRight, page);
    else renderer->epd.DisplayPicturePartial(!activeValueElement->onRight, page,
                                x,y,x+width,y+height);
    sentPages();


}
// The menu shown, for a host navigating it without looking: {"mode":"menu","title":...,
// "selected":N,"shown":[first,end],"items":[{"kind":..., "name":..., "description":...,
// "extra":..., "value":..., "open":true}, ...]}. Kinds are menu, value, book, folder, action,
// and choice (a row of choices, such as the library's Sort by, listed as "choices"). An open
// text box over the menu adds "entry":{"title":...,"prompt":...,"text":...}.
std::string MenuHandler::screenJson()
{
    build();
    static const char *const kinds[] = {"menu", "value", "book", "folder", "action", "choice", "action", "choice", "other"};
    auto menu = std::static_pointer_cast<MenuElement>(currentElement);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "mode", "menu");
    cJSON_AddStringToObject(root, "title", menu->elementName.c_str());
    // The menus from the main menu down to this one, and the last press acted on
    cJSON *path = cJSON_AddArrayToObject(root, "path");
    std::vector<std::string> names;
    for (std::shared_ptr<UIElement> element = currentElement; element; element = element->getParent())
        names.push_back(element->elementName);
    for (auto name = names.rbegin(); name != names.rend(); ++name) cJSON_AddItemToArray(path, cJSON_CreateString(name->c_str()));
    cJSON_AddNumberToObject(root, "press", Device::getInstance().lastPress);
    cJSON_AddNumberToObject(root, "selected", menu->selectedChildIndex);
    cJSON *shown = cJSON_AddArrayToObject(root, "shown");
    cJSON_AddItemToArray(shown, cJSON_CreateNumber(menu->pageStart));
    cJSON_AddItemToArray(shown, cJSON_CreateNumber(menu->pageEnd));
    if (textEntry) {
        cJSON *entry = cJSON_AddObjectToObject(root, "entry");
        cJSON_AddStringToObject(entry, "title", textEntry->heading().c_str());
        cJSON_AddStringToObject(entry, "prompt", textEntry->question().c_str());
        cJSON_AddStringToObject(entry, "text", textEntry->text().c_str());
    }
    cJSON *items = cJSON_AddArrayToObject(root, "items");
    for (auto &child : menu->children) {
        cJSON *item = cJSON_CreateObject();
        UIElementType type = child->getType();
        cJSON_AddStringToObject(item, "kind", kinds[std::min((int)type, 8)]);
        cJSON_AddStringToObject(item, "name", child->elementName.c_str());
        if (!child->elementDescription.empty()) cJSON_AddStringToObject(item, "description", child->elementDescription.c_str());
        if (!child->elementExtraDescription.empty()) cJSON_AddStringToObject(item, "extra", child->elementExtraDescription.c_str());
        if (type == UIElementType::Value) {
            auto value = std::static_pointer_cast<ValueElement>(child);
            if (value->selectedValueIndex >= 0 && value->selectedValueIndex < (int)value->valueDescriptions.size())
                cJSON_AddStringToObject(item, "value", value->valueDescriptions[value->selectedValueIndex].c_str());
            if (value->selected) {
                // An open picker lists its choices, so a host can move straight to one.
                cJSON_AddBoolToObject(item, "open", true);
                cJSON *choices = cJSON_AddArrayToObject(item, "choices");
                for (auto &choice : value->valueDescriptions) cJSON_AddItemToArray(choices, cJSON_CreateString(choice.c_str()));
                cJSON_AddNumberToObject(item, "choice", value->selectedValueIndex);
            }
        }
        else if (type == UIElementType::HorizontalMenu) {
            auto row = std::static_pointer_cast<HorizontalMenuElement>(child);
            cJSON *choices = cJSON_AddArrayToObject(item, "choices");
            for (auto &choice : row->children) {
                std::string text = choice->elementName;
                if (choice->getType() == UIElementType::DropdownSub) {
                    auto dropdown = std::static_pointer_cast<DropdownElement>(choice);
                    for (size_t i = 0; i < dropdown->values.size(); i++)
                        if (dropdown->valueAdress && dropdown->values[i] == *dropdown->valueAdress && i < dropdown->valueDescriptions.size())
                            text += ": " + dropdown->valueDescriptions[i];
                }
                cJSON_AddItemToArray(choices, cJSON_CreateString(text.c_str()));
            }
        }
        cJSON_AddItemToArray(items, item);
    }
    char *text = cJSON_PrintUnformatted(root);
    std::string json = text ? text : "{}";
    cJSON_free(text);
    cJSON_Delete(root);
    return json;
}
