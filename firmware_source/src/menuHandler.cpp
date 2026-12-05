#include "esp_app_desc.h"
#include <climits>
#include <strings.h>
#include "menuHandler.h"
#include "wifi.h"
#include "webServer.h"
#include <time.h>
#include "htmlParser.h"
#include "pageShowcase.h"
#include "device.h"
#include "esp_log.h"
#include "usbMassStorage.h"
#include "driver/adc.h"
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"
#include "tinyusb_console.h"
#include "tinyusb_default_config.h"

PageShowcase pageShowcase;

// An action that leads somewhere, such as to the manual, marked ❭.
static std::shared_ptr<ActionElement> leading(std::shared_ptr<ActionElement> item)
{
    item->leadsTo = true;
    return item;
}


MenuHandler::MenuHandler(Renderer *renderer)
{
    this->renderer = renderer;
    this->leftPageFrameBuffer = (unsigned char*)calloc(EPD_WIDTH * EPD_HEIGHT / 8,sizeof(unsigned char));
    this->rightPageFrameBuffer = (unsigned char*)calloc(EPD_WIDTH * EPD_HEIGHT / 8,sizeof(unsigned char));
    mainMenu = std::make_shared<MenuElement>(renderer, std::string("Diptyx E-reader"),std::string(""));
    libraryMenu = std::make_shared<MenuElement>(renderer, std::string("Library"),std::string("Open & read books"));
    settingsMenu = std::make_shared<MenuElement>(renderer, std::string("Settings"),std::string("Edit main settings, render settings, etc."));
    deviceSettingsMenu = std::make_shared<MenuElement>(renderer, std::string("Device settings"),std::string("Edit device behaviour"));
    readSettingsMenu = std::make_shared<MenuElement>(renderer, std::string("Book settings"),std::string("Edit the reading experience"));
    einkSettingsMenu = std::make_shared<MenuElement>(renderer, std::string("E-ink settings"),std::string("Edit E-ink display behaviour"));
    // A menu short enough for the left page shows an inset on the right: the readers beside
    // the main menu, the compositor beside the library, and the pressman beside the settings.
    libraryMenu->inset = ENGRAVING_LIBRARY_INSET;
    for (auto menu : {settingsMenu, deviceSettingsMenu, einkSettingsMenu}) menu->inset = ENGRAVING_SETTINGS_INSET;


    auto horizontalMarginBox = std::make_shared<ValueElement>(renderer, std::string("Horizontal margin"),std::string("Distance between text & display edge"),
    std::vector<int> {0,4*SPACING_ONE,8*SPACING_ONE,12*SPACING_ONE,16*SPACING_ONE}, std::vector<std::string> {std::string("None"),std::string("4 pt"),std::string("8 pt"),std::string("12 pt"),std::string("16 pt")},&(Device::getInstance().renderSettings.marginsHorizontal) );

    auto verticalMarginBox = std::make_shared<ValueElement>(renderer, std::string("Vertical margin"),std::string("Distance between text & display edge"),
    std::vector<int> {0,4*SPACING_ONE,8*SPACING_ONE,12*SPACING_ONE,16*SPACING_ONE}, std::vector<std::string> {std::string("None"),std::string("4 pt"),std::string("8 pt"),std::string("12 pt"),std::string("16 pt")},&(Device::getInstance().renderSettings.marginsVertical));

    auto batteryVoltageBox = std::make_shared<ValueElement>(renderer, std::string("Battery indicator"),std::string("Show or hide battery indicator"),
    std::vector<int> {0,1}, std::vector<std::string> {std::string("Hidden"),std::string("Shown")},&(Device::getInstance().deviceSettings.displayBattery));

    auto lineSpaceBox = std::make_shared<ValueElement>(renderer, std::string("Line spacing"),std::string("additional spacing between lines"),
    std::vector<int> {0,SPACING_ONE/16,SPACING_ONE/8,SPACING_ONE/4,SPACING_ONE/2,SPACING_ONE}, std::vector<std::string> {std::string("None"),std::string("1/16 line"),std::string("1/8 line"),std::string("1/4 line"),std::string("1/2 line"),std::string("1 line")},&(Device::getInstance().renderSettings.lineSpacing));

    auto paragraphSpacingBox = std::make_shared<ValueElement>(renderer, std::string("Paragraph spacing"),std::string("additional spacing between paragraphs"),
    std::vector<int> {0,SPACING_ONE/4,SPACING_ONE/2,3*SPACING_ONE/4,SPACING_ONE}, std::vector<std::string> {std::string("None"),std::string("1/4 line"),std::string("1/2 line"),std::string("3/4 line"),std::string("1 line")},&(Device::getInstance().renderSettings.paragraphSpacing));

    auto paragraphIndentBox = std::make_shared<ValueElement>(renderer, std::string("Paragraph indent"),std::string("indent of each paragraph's first line"),
    std::vector<int> {-1,0,SPACING_ONE,2*SPACING_ONE,3*SPACING_ONE}, std::vector<std::string> {std::string("As book"),std::string("None"),std::string("1em"),std::string("2em"),std::string("3em")},&(Device::getInstance().renderSettings.paragraphIndent));

    auto textBoldBox = std::make_shared<ValueElement>(renderer, std::string("Default font weight"),std::string("Default boldness of text in books"),
    std::vector<int> {0,1}, std::vector<std::string> {std::string("Auto"),std::string("Bold")},&(Device::getInstance().renderSettings.fontBold));

    auto fontUsageBox = std::make_shared<ValueElement>(renderer, std::string("User specified font used for"),std::string("Text in your font rather than the book's"),
    std::vector<int> {0,1,2}, std::vector<std::string> {std::string("All"),std::string("Body"),std::string("None")},&(Device::getInstance().renderSettings.fontUsage));

    auto showPagePercentageBox = std::make_shared<ValueElement>(renderer, std::string("Reading progress percentage/pages"),std::string("Show current page as a number or percentage"),
    std::vector<int> {1,0}, std::vector<std::string> {std::string("Percentage"),std::string("Number")},&(Device::getInstance().deviceSettings.showPagePercentage));

    auto displayRefreshBox = std::make_shared<ValueElement>(renderer, std::string("Full refresh interval"),std::string("Fully refresh displays after x pages"),
    std::vector<int> {0,1,2,3,4,5}, std::vector<std::string> {std::string("0"),std::string("1"),std::string("2"),std::string("3"),std::string("4"),std::string("5")},&(Device::getInstance().deviceSettings.displayRefresh));

    auto buzzerBox = std::make_shared<ValueElement>(renderer, std::string("Haptic buzzer"),std::string("Enable or disable buzzer"),
    std::vector<int> {1,0}, std::vector<std::string> {std::string("Enable"),std::string("Disable")},&(Device::getInstance().deviceSettings.buzzerEnabled));

    auto buzzerIntensityBox = std::make_shared<ValueElement>(renderer, std::string("Buzzer intensity"),std::string("Strength of buzzes"),
    std::vector<int> {1,2,3,4,5,6,7,8,9}, std::vector<std::string> {std::string("1"),std::string("2"),std::string("3"),std::string("4"),std::string("5"),std::string("6"),std::string("7"),std::string("8"),std::string("9")},&(Device::getInstance().deviceSettings.buzzerIntensity));

    auto nightModeBox = std::make_shared<ValueElement>(renderer, std::string("Dark mode"),std::string("Invert all colors"),
    std::vector<int> {1,0}, std::vector<std::string> {std::string("Enable"),std::string("Disable")},&(Device::getInstance().deviceSettings.nightMode));

    auto sunlightModeBox = std::make_shared<ValueElement>(renderer, std::string("Sunlight mode"),std::string("Reduce artefacts in sunlight, increases latency"),
    std::vector<int> {1,0}, std::vector<std::string> {std::string("Enable"),std::string("Disable")},&(Device::getInstance().deviceSettings.sunlightMode));

    auto standbyTimeoutBox = std::make_shared<ValueElement>(renderer, std::string("Standby timeout"),std::string("Time in minutes before entering deep sleep"),
    std::vector<int> {2,5,10,20}, std::vector<std::string> {std::string("2"),std::string("5"),std::string("10"),std::string("20")},&(Device::getInstance().deviceSettings.standbyTimeout));

    auto standbyScreenBox = std::make_shared<ValueElement>(renderer, std::string("Standby screen"),std::string("What to display during deep sleep"),
    std::vector<int> {0,1,2}, std::vector<std::string> {std::string("None"),std::string("Current book"),std::string("Custom")},&(Device::getInstance().deviceSettings.standbyScreen));

    auto storeDataOnSDBox = std::make_shared<ValueElement>(renderer, std::string("Data storage location"),std::string("Location to store book data files"),
    std::vector<int> {0,1}, std::vector<std::string> {std::string("Internal"),std::string("SD")},&(Device::getInstance().deviceSettings.storeDataOnSD));

    auto smartImageDetectBox = std::make_shared<ValueElement>(renderer, std::string("Smart image updates"),std::string("Limit full screen updates to large images"),
    std::vector<int> {0,1}, std::vector<std::string> {std::string("disabled"),std::string("enabled")},&(Device::getInstance().deviceSettings.smartImageDetect));

     auto sunlightFullRefreshBox = std::make_shared<ValueElement>(renderer, std::string("Sunlight mode full refresh"),std::string("Force full refresh in sunlight mode"),
    std::vector<int> {0,1}, std::vector<std::string> {std::string("disabled"),std::string("enabled")},&(Device::getInstance().deviceSettings.sunlightFullRefresh));

    auto doubleTapBox = std::make_shared<ValueElement>(renderer, std::string("Double press in menus"),std::string("Double press up or down in menus to quickly navigate"),
    std::vector<int> {0,1}, std::vector<std::string> {std::string("disabled"),std::string("enabled")},&(Device::getInstance().deviceSettings.doubleTapActive));

    auto standbyShutdownBox = std::make_shared<ValueElement>(renderer, std::string("Shutdown timer"),std::string("Shutdown after long standby"),
    std::vector<int> {0,1,2,3,7,14,21,28}, std::vector<std::string> {std::string("disabled"),std::string("1 day"),std::string("2 days"),std::string("3 days"),std::string("1 week"),std::string("2 weeks"),std::string("3 weeks"),std::string("4 weeks")},&(Device::getInstance().deviceSettings.standbyShutdown));


    
    //generate a list for the vcom voltages
    std::vector<int> vcomValues = {}; 
    std::vector<std::string> vcomNames = {};
    for(int i=0;i<80;i++)
    {
        vcomValues.push_back(i);
        std::string valueName = std::to_string(10000 + i*5 + 10) + "V";
        valueName[0] = 45;
        valueName[1] = valueName[2];
        valueName[2] = 46;
        vcomNames.push_back(valueName);
    }

    auto vcomLeftBox = std::make_shared<ValueElement>(renderer, std::string("Vcom voltage left"),std::string("Don't edit, refer to the web-docs"),
    vcomValues, vcomNames,&(Device::getInstance().deviceSettings.vcomLeft));

    auto vcomRightBox = std::make_shared<ValueElement>(renderer, std::string("Vcom voltage right"),std::string("Don't edit, refer to the web-docs"),
    vcomValues, vcomNames,&(Device::getInstance().deviceSettings.vcomRight));

    fontSizeBox = std::make_shared<ValueElement>(renderer, std::string("Font size"),std::string("Size of the text in books"),
    std::vector<int> {1}, std::vector<std::string> {"placeholder"},&(Device::getInstance().renderSettings.fontPoints));
    fontSizeBox->picker = true;

    auto manualButton = leading(std::make_shared<ActionElement>(
    renderer,
    "Device Manual",
    "Review the Diptyx manual",
    []() {
        Device::getInstance().state = Device::State::simpleReader;
        Device::getInstance().activeBookPath = "userManual.epub";
        Device::getInstance().simpleReader->init("userManual.epub",Device::getInstance().renderer);
        Device::getInstance().saveAppState();
    }
));

    // The version is shown in the item itself, which does nothing when chosen, with where
    // to find its source.
    auto versionButton = std::make_shared<ActionElement>(
    renderer,
    "Firmware version",
    esp_app_get_description()->version,
    nullptr,
    "github.com/keith-packard/Diptyx"
);

    auto restoreBookSettingsButton = std::make_shared<ActionElement>(
    renderer,
    "Restore book settings",
    "Restore the default book settings",
    []() {
        Device::getInstance().renderSettings.fontBold = false;
        Device::getInstance().renderSettings.lineSpacing = 0;
        Device::getInstance().renderSettings.paragraphSpacing = 0;
        Device::getInstance().renderSettings.paragraphIndent = -1;
        Device::getInstance().renderSettings.fontUsage = 1;
        Device::getInstance().renderSettings.marginsVertical = 4 * SPACING_ONE;
        Device::getInstance().renderSettings.marginsHorizontal = 4 * SPACING_ONE;
        Device::getInstance().renderSettings.fontPoints = 16;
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
    "Transfer files over USB",
    "Enter USB mass storage mode",
    []() {
        // Enter the main loop's file transfer mode, as the USB question does. It waits for a
        // cable.
        Device::getInstance().usb_state = Device::usbState::FileTransfer;
        Device::getInstance().state = Device::State::USB_FileTransfer;
    }
));


    
    auto dropDownTestBox = std::make_shared<DropdownElement>(renderer, std::string("Sort by"),
    std::vector<int> {1,0,2}, std::vector<std::string> {std::string("Folder"),std::string("Author"),std::string("Title")},reinterpret_cast<int*>(&(Device::getInstance().deviceSettings.bookSortingMethod)),    []() {Device::getInstance().menuHandler->layoutLibraryMenu();});
    
    //dropdown item for book sorting: author, folder, alphabetic
    //auto librarySettingsBox = std::make_shared<HorizontalActionElement>(renderer, std::string("Settings"), []() {});

    librarySubMenuElement = std::make_shared<HorizontalMenuElement>(renderer, std::string("SubMenu"),std::string(""));

    auto recentBookElement = std::make_shared<RecentBookElement>(renderer);
    favoriteBooksFolder = std::make_shared<FavoritesFolderElement>(renderer);

    currentElement = libraryMenu;
    mainMenu->addChild(recentBookElement);

    librarySubMenuElement->addChild(dropDownTestBox);
    //librarySubMenuElement->addChild(librarySettingsBox);

    mainMenu->addChild(libraryMenu);
    mainMenu->addChild(settingsMenu);
    mainMenu->addChild(fileTransferButton);
    webTransferItem = std::make_shared<ActionElement>(renderer, std::string(), std::string(), [this]() { toggleWebTransfer(); });
    mainMenu->addChild(webTransferItem);
    updateWebTransferItem();
    mainMenu->addChild(manualButton);
    mainMenu->addChild(versionButton);
    settingsMenu->addChild(readSettingsMenu);
    settingsMenu->addChild(deviceSettingsMenu);
    settingsMenu->addChild(einkSettingsMenu);
    wifiMenu = std::make_shared<MenuElement>(renderer, std::string("Wi-Fi"), std::string("Join a network"));
    settingsMenu->addChild(wifiMenu);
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
    menuFontBox = familyPicker("Menu font", "Typeface of the text in menus", &(Device::getInstance().deviceSettings.menuFont));
    deviceSettingsMenu->addChild(menuFontBox);
    menuSizeBox = std::make_shared<ValueElement>(renderer, std::string("Menu text size"),std::string("Size of the text in menus"),
    std::vector<int> {15}, std::vector<std::string> {"8 pt"}, &(Device::getInstance().deviceSettings.menuPixels));
    menuSizeBox->picker = true;
    deviceSettingsMenu->addChild(menuSizeBox);
    auto repeatDelayBox = std::make_shared<ValueElement>(renderer, std::string("Key repeat delay"),std::string("Hold time before a button repeats"),
    std::vector<int> {0,300,500,750,1000}, std::vector<std::string> {"Off","0.3 s","0.5 s","0.75 s","1 s"},&(Device::getInstance().deviceSettings.repeatDelay));
    deviceSettingsMenu->addChild(repeatDelayBox);
    auto repeatIntervalBox = std::make_shared<ValueElement>(renderer, std::string("Key repeat interval"),std::string("Time between repeats while held"),
    std::vector<int> {100,200,300,500}, std::vector<std::string> {"0.1 s","0.2 s","0.3 s","0.5 s"},&(Device::getInstance().deviceSettings.repeatInterval));
    deviceSettingsMenu->addChild(repeatIntervalBox);
    deviceSettingsMenu->addChild(batteryVoltageBox);
    readSettingsMenu->addChild(textBoldBox);
    readSettingsMenu->addChild(fontUsageBox);
    readSettingsMenu->addChild(showPagePercentageBox);
    readSettingsMenu->addChild(restoreBookSettingsButton);
    deviceSettingsMenu->addChild(buzzerBox);
    deviceSettingsMenu->addChild(buzzerIntensityBox);
    deviceSettingsMenu->addChild(doubleTapBox);
    deviceSettingsMenu->addChild(nightModeBox);
    deviceSettingsMenu->addChild(sunlightModeBox);
    deviceSettingsMenu->addChild(standbyTimeoutBox);
    deviceSettingsMenu->addChild(standbyScreenBox);
    deviceSettingsMenu->addChild(standbyShutdownBox);
    std::vector<int> zones;
    std::vector<std::string> zoneNames;
    for (int i = 0; i < TIME_ZONE_COUNT; i++) {
        zones.push_back(i);
        zoneNames.push_back(TIME_ZONES[i].name);
    }
    deviceSettingsMenu->addChild(std::make_shared<ValueElement>(renderer, std::string("Time zone"), std::string("For the clock, which Wi-Fi sets; Automatic uses the network's"),
                                                                zones, zoneNames, &(Device::getInstance().deviceSettings.timeZone)));
    deviceSettingsMenu->addChild(storeDataOnSDBox);

    einkSettingsMenu->addChild(displayRefreshBox);
    einkSettingsMenu->addChild(smartImageDetectBox);
    einkSettingsMenu->addChild(sunlightFullRefreshBox);
    einkSettingsMenu->addChild(vcomLeftBox);
    einkSettingsMenu->addChild(vcomRightBox);
    //drawMenu();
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
    if(textEntry) { finishTextEntry(textEntry->up()); return; }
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
            Device::getInstance().clearDoubleTap();
            doubleTapUpAction();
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
            menu->selectedChildIndex = index;
            Device::getInstance().monitorDoubleTap(ARROW_UP_BUTTON);
            drawMenuSelection();
            //if(!this->buzzDisabled) Device::buzz();
        }

    }
}

void MenuHandler::downButtonAction()
{
    if(textEntry) { finishTextEntry(textEntry->down()); return; }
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
            Device::getInstance().clearDoubleTap();
            doubleTapDownAction();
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
            menu->selectedChildIndex = index;
            Device::getInstance().monitorDoubleTap(ARROW_DOWN_BUTTON);
            drawMenuSelection();
            //if(!this->buzzDisabled) Device::buzz();
        }
    }
}

void MenuHandler::doubleTapDownAction()
{
    auto menu = std::static_pointer_cast<MenuElement>(currentElement);
    menu->nextPage();
    drawMenuSelection();
}

void MenuHandler::doubleTapUpAction()
{
    auto menu = std::static_pointer_cast<MenuElement>(currentElement);
    menu->prevPage();
    drawMenuSelection();
}

void MenuHandler::middleButtonAction()
{
    if(textEntry) { finishTextEntry(textEntry->press()); return; }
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
                auto bookElement = std::static_pointer_cast<BookElement>(menu->children[menu->selectedChildIndex]);
                bookElement->book->favorite = !bookElement->book->favorite;
                //bookElement->elementExtraDescription = (bookElement->book->favorite?std::string("❤"):std::string("")); //book descriptions auto update
                Device::getInstance().bookHandler->saveBook(bookElement->book); //store the updated book
                
                
                //if(!libraryMenu->selectedChildIndex==0) Device::getInstance().bookHandler->refreshFavorites(); //update the favorites vector
                // auto favoriteListElement = std::static_pointer_cast<FavoritesFolderElement>(libraryMenu->children[0]);
                // favoriteListElement->initChildren(); //and update the UI element
                // if(favoriteListElement->selectedChildIndex>=favoriteListElement->children.size()) favoriteListElement->selectedChildIndex = favoriteListElement->children.size()-1;
                
                favoriteBooksFolder->initChildren();
                drawMenu();
            }
            else if(menu->children[menu->selectedChildIndex]->getType()==UIElementType::Value)
            {
                //if(!this->buzzDisabled) Device::buzz();
                auto valueElement = std::static_pointer_cast<ValueElement>(menu->children[menu->selectedChildIndex]);
                if(valueElement->selected) 
                {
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
                    updateFontSize();
                    updateFont();
                    Device::getInstance().saveSettings();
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

void MenuHandler::rightButtonAction()
{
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
            //if(!this->buzzDisabled) Device::buzz();
            auto bookElement = std::static_pointer_cast<BookElement>(menu->children[menu->selectedChildIndex]);
            Book *book = bookElement->book;
            if(!book) return; //this only happens when there is no recent book, which only happens on a fresh boot

            openBook(book);
            //if(!this->buzzDisabled) Device::buzz();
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

// Open a book in the reader, reindexing it first if the render settings changed.
void MenuHandler::openBook(Book *book)
{
    if(book->badParse)
    {
        Device::getInstance().notificationHandler->drawErrorNotification(book->title, book->parseError);
        vTaskDelay(500);
        drawMenu();
        return;
    }
    // A book with no page counts was paginated while its chapters could not be read;
    // paginate it again in case they can be read now.
    if(!book->matchesRenderSettings(book->getCurrentRenderSettings()) || book->chapterPageCounts.empty())
    {
        Device::getInstance().notificationHandler->drawIndexingNotification(book->title,0);
        Device::getInstance().bookHandler->reindexBook(book);
    }
    Reader *reader = Device::getInstance().reader;
    if(book->badParse || !reader->init(book,renderer))
    {
        Device::getInstance().notificationHandler->drawErrorNotification(book->title, book->parseError);
        vTaskDelay(500);
        drawMenu();
        return;
    }
    Device::getInstance().notificationHandler->drawBookOpeningNotification(book->title);

    renderer->epd.forceRefresh();
    Device::getInstance().state=Device::State::Reading;
    Device::getInstance().activeBookPath = book->path;
    Device::getInstance().recentBookPath = book->path;
    Device::getInstance().saveAppState();
    reader->openPage();
}

// Open Book settings from the reader. Leaving them returns to the book, and the menu that
// was open stays where it was.
void MenuHandler::openBookSettings(Book *book)
{
    bookToReturnTo = book;
    elementBeforeBookSettings = currentElement;
    currentElement = readSettingsMenu;
    renderer->epd.forceRefresh();
    drawMenu();
}

void MenuHandler::rightPageAction()
{
    if(textEntry) { finishTextEntry(textEntry->right()); return; }
    rightButtonAction();
}

void MenuHandler::leftPageAction()
{
    if(textEntry) { finishTextEntry(textEntry->left()); return; }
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
    if (!Device::getInstance().clockSet()) return "The clock is not set";
    return wifiTimeServer.empty() ? "" : "Time set by " + wifiTimeServer;
}

// While a menu spread across both pages shows the time, redraw the right page as the
// minute changes. This returns whether a menu shows the time, for the main loop to wake
// for the next minute.
bool MenuHandler::tickClock()
{
    if (!spread() || textEntry) return false;
    std::string now = Device::getInstance().clockText();
    if (now.empty()) return false;
    if (now != shownClock) {
        bool first = shownClock.empty();
        shownClock = now;
        if (!first) {
            // The time changes only a few pixels, so its update leaves no full refresh owed;
            // otherwise the pages would be cleared and redrawn when the panels power down
            // after each minute.
            bool owed = renderer->epd.idleRefreshPending;
            renderMenu();
            renderer->epd.deferFullRefresh = true;
            renderer->epd.DisplayPicturePartial(false, rightPageFrameBuffer, 0, 0, EPD_HEIGHT, EPD_WIDTH);
            renderer->epd.deferFullRefresh = false;
            renderer->epd.idleRefreshPending = owed;
        }
    }
    return true;
}

// A network's signal, in words a reader knows, with its strength.
static std::string signalWords(int rssi)
{
    static const char *const WORDS[] = {"Weak", "Fair", "Good", "Strong"};
    const char *words = WORDS[Wifi::signalLevel(rssi)];
    return std::string(words) + " signal (" + std::to_string(rssi) + " dBm)";
}

// The Wi-Fi menu opens at once with its status and the saved network, and lists the
// networks a scan finds when it answers (MenuHandler::pollWifiScan).
void MenuHandler::refreshWifiMenu()
{
    wifiScanWasConnected = Wifi::connected();
    wifiScanning = Wifi::startScan();
    wifiNetworks.clear();
    layoutWifiMenu();
}

void MenuHandler::pollWifiScan()
{
    if (!wifiScanning || !Wifi::scanResults(wifiNetworks)) return;
    wifiScanning = false;
    if (!wifiScanWasConnected) Wifi::stop();
    layoutWifiMenu();
    if (currentElement == wifiMenu && !textEntry) drawMenu();
}

void MenuHandler::layoutWifiMenu()
{
    std::string selected = wifiMenu->children.empty() ? "" : wifiMenu->children[wifiMenu->selectedChildIndex]->elementName;
    std::vector<Wifi::KnownNetwork> known = Wifi::knownNetworks();
    wifiMenu->children.clear();
    wifiMenu->selectedChildIndex = 0;
    wifiMenu->addChild(std::make_shared<ActionElement>(renderer, std::string("Status"), wifiStatus(), [this]() { drawMenu(); }, clockLine()));
    for (const auto &network : wifiNetworks)
    {
        if (network.ssid.empty()) continue; // a hidden network
        std::string description = signalWords(network.rssi) + (network.open ? ", open" : ", secured");
        if (std::any_of(known.begin(), known.end(), [&](const Wifi::KnownNetwork &k) { return k.ssid == network.ssid; }))
            description += ", saved";
        std::string ssid = network.ssid;
        bool open = network.open;
        int channel = network.channel;
        // A secured network leads to the keyboard for its password; an open one is joined at once.
        auto item = std::make_shared<ActionElement>(renderer, ssid, description, [this, ssid, open, channel]() { joinNetwork(ssid, open, channel); });
        item->leadsTo = !open;
        wifiMenu->addChild(item);
    }
    if (wifiScanning)
        wifiMenu->addChild(std::make_shared<ActionElement>(renderer, std::string("Looking for networks…"), std::string(), nullptr));
    else if (wifiNetworks.empty())
        wifiMenu->addChild(std::make_shared<ActionElement>(renderer, std::string("No networks found"), std::string("Look again"),
                                                           [this]() { refreshWifiMenu(); drawMenu(); }));
    // The networks joined before, most recent first, each forgotten by choosing it.
    if (!known.empty())
    {
        auto savedMenu = std::make_shared<MenuElement>(renderer, std::string("Saved networks"),
                                                       std::to_string(known.size()) + (known.size() == 1 ? " network" : " networks") +
                                                           "; choose one to forget it");
        for (size_t i = 0; i < known.size(); i++)
        {
            std::string ssid = known[i].ssid;
            bool last = i == 0;
            savedMenu->addChild(std::make_shared<ActionElement>(renderer, ssid,
                                                                last ? "Joined last; forget it and its password" : "Forget it and its password",
                                                                [this, ssid, last]() {
                // Forgetting the network last joined leaves it, too.
                if (last)
                {
                    stopWebTransfer();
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
        textEntry = std::make_unique<TextEntry>(renderer, leftPageFrameBuffer, rightPageFrameBuffer, "Wi-Fi password",
                                                saved ? "The saved password for " + ssid + " is below. Choose Done to use it, or edit it first."
                                                      : "Type the password for " + ssid + ", then choose Done.",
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
            out += "{\"title\":" + jsonString(book->title) + ",\"author\":" + jsonString(book->author) +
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

// The Wi-Fi status: the network the reader is connected to, though the radio is off
// until a feature needs it.
std::string MenuHandler::wifiStatus()
{
    std::string ssid, password;
    if (!Wifi::online() || !Wifi::savedNetwork(ssid, password)) return "Not connected";
    return "Connected to " + ssid;
}

// Settings offers the known networks directly, after the Wi-Fi menu: "Disconnect from" the
// one joined while online, else "Connect to" the strongest in range with its saved
// password. Without a known network it is left out.
void MenuHandler::updateWifiShortcut()
{
    std::shared_ptr<UIElement> item;
    std::string ssid, password;
    size_t known = Wifi::knownNetworks().size();
    if (known && Wifi::savedNetwork(ssid, password)) {
        if (Wifi::online())
            item = std::make_shared<ActionElement>(renderer, "Disconnect from " + ssid, wifiStatus(), [this]() {
                stopWebTransfer();
                Wifi::setOnline(false);
                Wifi::stop();
                updateWifiShortcut();
                drawMenu();
            });
        else if (known == 1)
            item = std::make_shared<ActionElement>(renderer, "Connect to " + ssid, std::string("With its saved password"),
                                                   [this]() { connectKnown(); });
        else
            item = std::make_shared<ActionElement>(renderer, std::string("Connect to Wi-Fi"),
                                                   "The strongest in range of its " + std::to_string(known) + " saved networks",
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
    if (WebServer::running()) {
        webTransferItem->elementName = "Stop transferring files over Wi-Fi";
        webTransferItem->elementDescription = "Browse to http://diptyx.local/";
        webTransferItem->elementExtraDescription = "or http://" + Wifi::address() + "/";
    }
    else {
        webTransferItem->elementName = "Transfer files over Wi-Fi";
        webTransferItem->elementDescription = "Move files with a web browser on your network";
        webTransferItem->elementExtraDescription = "";
    }
}

// Start the web server, rejoining the network, or stop it. It runs while the device is
// used, until stopped here, by standby, or after WEB_IDLE_US without a request.
void MenuHandler::toggleWebTransfer()
{
    NotificationHandler *notices = Device::getInstance().notificationHandler;
    if (WebServer::running()) stopWebTransfer();
    else {
        std::string ssid, password, message;
        if (!Wifi::online() || !Wifi::savedNetwork(ssid, password))
            message = "Connect to a Wi-Fi network first.";
        else {
            notices->drawNotification("Connecting to Wi-Fi");
            Wifi::Result joined = Wifi::join(20000, &ssid);
            if (joined == Wifi::Result::NotFound) message = "No saved network is in range.";
            else if (joined != Wifi::Result::Connected) message = "Could not connect to " + ssid + ".";
            else if (!WebServer::start()) message = "The web server could not be started.";
            else WebServer::publishLibrary(libraryJson());
        }
        if (!message.empty()) {
            Wifi::stop();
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
    if (!WebServer::running()) return;
    WebServer::stop();
    Wifi::stop();
    updateWebTransferItem();
}

// Connect and save the network, then report it.
void MenuHandler::connectTo(const std::string &ssid, const std::string &password, int channel)
{
    Device::getInstance().notificationHandler->drawNotification("Connecting to " + ssid);
    Wifi::Result result = Wifi::connect(ssid, password, channel);
    if (result == Wifi::Result::Connected) Wifi::saveNetwork(ssid, password);
    reportConnection(result, ssid);
}

// Join the strongest known network in range, then report it.
void MenuHandler::connectKnown()
{
    Device::getInstance().notificationHandler->drawNotification("Connecting to Wi-Fi");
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
        message = "Connected to " + ssid + " as " + address + ".";
        if (clock)
        {
            wifiTimeServer = server;
            std::string now = Device::getInstance().clockText();
            if (!now.empty()) message += " The time is " + now + ".";
        }
        else message += " No time server answered.";
        break;
    }
    case Wifi::Result::WrongPassword:
        message = "The password for " + ssid + " was not accepted.";
        break;
    case Wifi::Result::NotFound:
        message = ssid.empty() ? "No saved network is in range." : ssid + " is out of range.";
        break;
    default:
        message = "Could not connect to " + ssid + ".";
        break;
    }
    Wifi::stop();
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
            //Device::getInstance().bookHandler->refreshFavorites();
            renderer->epd.forceRefresh();
            drawMenu();
            //if(!this->buzzDisabled) Device::buzz();
        }
    }
}

void MenuHandler::layoutLibraryMenu()
{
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
}

void MenuHandler::SetBookElementActive(Book* book)
{
    if (book == nullptr)
        return;

    // Skip the first element, which contains Favorites
    for (size_t i = 1; i < libraryMenu->children.size(); i++)
    {
        if (libraryMenu->children[i]->getType() != UIElementType::Folder)
            continue;

        auto folderElement = std::static_pointer_cast<FolderElement>(
            libraryMenu->children[i]);

        for (size_t j = 0; j < folderElement->children.size(); j++)
        {
            if (folderElement->children[j]->getType() != UIElementType::Book)
                continue;

            auto bookElement = std::static_pointer_cast<BookElement>(
                folderElement->children[j]);

            if (bookElement->book == book)
            {
                currentElement = folderElement;
                folderElement->selectedChildIndex = j;
                return;
            }
        }
    }
}


void MenuHandler::updateSettingsValues() {
    for(int i=0;i<readSettingsMenu->children.size();i++) //and update the values in the settings
    {
        if(readSettingsMenu->children[i]->getType()==UIElementType::Value)
        {
            std::static_pointer_cast<ValueElement>(readSettingsMenu->children[i])->ReadValue();
        }
    }
    for(int i=0;i<deviceSettingsMenu->children.size();i++) //and update the values in the settings
    {
        std::static_pointer_cast<ValueElement>(deviceSettingsMenu->children[i])->ReadValue();
    }
    for(int i=0;i<einkSettingsMenu->children.size();i++) //and update the values in the settings
    {
        std::static_pointer_cast<ValueElement>(einkSettingsMenu->children[i])->ReadValue();
    }
    std::static_pointer_cast<DropdownElement>(librarySubMenuElement->children[0])->ReadValue();
}

// Returns a picker of the font families, as the menus list them, that stores a family
// index. The book font and menu font settings both use it.
std::shared_ptr<ValueElement> MenuHandler::familyPicker(const std::string &name, const std::string &description, int *setting)
{
    std::vector<std::string> fontNames;
    std::vector<int> fontIDs;
    for(int i=0;i<(int)renderer->fontHandler.families.size();i++)
    {
        fontNames.push_back(renderer->fontHandler.families[i].label);
        fontIDs.push_back(i);
    }
    auto picker = std::make_shared<ValueElement>(renderer, name, description, fontIDs, fontNames, setting);
    picker->infinitescrolling = true;
    picker->picker = true;
    return picker;
}

void MenuHandler::layoutFontSelect()
{
    fontSelectBox = familyPicker("Active font", "Font used for text in books", &(Device::getInstance().renderSettings.fontFamily));
    readSettingsMenu->addChild(fontSelectBox);
}

void MenuHandler::updateFontSelect()
{
    for(int i=0;i<fontSelectBox->valueDescriptions.size();i++)
    {
        if(renderer->fontHandler.families[fontSelectBox->values[i]].name==renderer->fontHandler.currentFont.family) fontSelectBox->selectedValueIndex=i;

    }
}

// Offer a family's sizes in a size picker, selecting the one nearest pixels, and return it.
int MenuHandler::fillSizePicker(ValueElement &picker, int family, int pixels)
{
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
    // The font picker shows display names, and its values are family indexes.
    fillSizePicker(*fontSizeBox, fontSelectBox->values[fontSelectBox->selectedValueIndex], Device::getInstance().renderSettings.fontPoints);
}

// Offer the menu font's sizes in the menu text size picker, and move the setting to the
// nearest one.
void MenuHandler::updateMenuSize()
{
    Device &device = Device::getInstance();
    device.deviceSettings.menuPixels = fillSizePicker(*menuSizeBox, device.deviceSettings.menuFont, device.deviceSettings.menuPixels);
}

void MenuHandler::updateFont()
{
    int family = fontSelectBox->values[fontSelectBox->selectedValueIndex];
    int fontSize = fontSizeBox->values[fontSizeBox->selectedValueIndex];
    renderer->fontHandler.loadFont(family, fontSize);
    Device::getInstance().renderSettings.fontPoints = renderer->fontHandler.currentFont.pixels;
}

// Menus spread their items across both pages, except Book settings, which shows a book
// page on the right.
bool MenuHandler::spread() const
{
    return currentElement != readSettingsMenu;
}

// Draw the current menu into the page buffers. When the menu is spread across both pages,
// the battery is drawn on the right page.
void MenuHandler::renderMenu()
{
    renderer->framebuffer = this->leftPageFrameBuffer;
    std::static_pointer_cast<MenuElement>(currentElement)->renderElement(spread() ? rightPageFrameBuffer : nullptr);
    if (spread()) renderer->drawBattery(rightPageFrameBuffer, Device::getInstance().getBatteryPercentage(), false);
    renderer->framebuffer = this->leftPageFrameBuffer;
}

void MenuHandler::drawMenu()
{   ESP_LOGI("MenuHandler", "Draw menu called");
    // While the keyboard is open, it is what the menu shows; redraws (a change in USB
    // power, say) draw it again rather than the menu under it.
    if(textEntry) { textEntry->show(); return; }
    Device::getInstance().clearButtonLatches();
    Device::getInstance().setLatchTimeOut(100000);
    //this->displayIdleCallbackReturn = nullptr;
    renderMenu();
    // An open picker is redrawn partially, however often. Closing it refreshes fully.
    renderer->epd.deferFullRefresh = openPicker(std::static_pointer_cast<MenuElement>(currentElement)) != nullptr;

    //renderer->epd.DisplayPicture(true, renderer->framebuffer);

    // Book settings shows a book page on the right. Opened from a book, it is the book's right
    // page. While the settings still match the book's, the page is copied as it was; after a
    // change, it is laid out again from its first word with the new settings. Otherwise it
    // is a sample page.
    bool bookPage = false;
    if(currentElement==readSettingsMenu)
    {
        renderer->clearScreenBuffer(rightPageFrameBuffer);
        Reader *reader = Device::getInstance().reader;
        bool shown = false;
        if(bookToReturnTo && reader)
        {
            if(bookToReturnTo->matchesRenderSettings(bookToReturnTo->getCurrentRenderSettings()))
            {
                memcpy(rightPageFrameBuffer, reader->rightPageFrameBuffer, EPD_WIDTH * EPD_HEIGHT / 8);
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
            const char *html = pageShowcase.getPage();
            HtmlParser *parser = nullptr;
            parser = new HtmlParser(html, pageShowcase.size(), "",0,nullptr,rightPageFrameBuffer,Device::getInstance().reader->leftPageFrameBuffer); //dump the right page into the readers framebuffer
            parser->parse();
            delete parser;
        }
    }
    if(!spread() && !bookPage) this->renderer->drawBattery(rightPageFrameBuffer,Device::getInstance().getBatteryPercentage(),true);
    renderer->epd.DisplayPictureBoth(leftPageFrameBuffer,rightPageFrameBuffer);

    if(Device::getInstance().buttonLatchedStates[MIDDLE_BUTTON]) {middleButtonAction(); return;}
    if(Device::getInstance().buttonLatchedStates[PAGE_RIGHT_BUTTON]) {rightPageAction(); return;}
    if(Device::getInstance().buttonLatchedStates[PAGE_LEFT_BUTTON]) {leftPageAction(); return;}
    if(Device::getInstance().buttonLatchedStates[ARROW_DOWN_BUTTON]) {downButtonAction(); return;}
    if(Device::getInstance().buttonLatchedStates[ARROW_UP_BUTTON]) {upButtonAction(); return;}
}

// Moving the selection changes only the menu's pages, so redraw them partially, which lets
// repeats use the fast waveform. A spread's two pages update together. A new page of
// items is drawn with the cleanup table at normal speed, even while repeating, leaving a
// clean screen for the next page.
void MenuHandler::drawMenuSelection()
{
    Device::getInstance().clearButtonLatches();
    Device::getInstance().setLatchTimeOut(100000);
    auto menu = std::static_pointer_cast<MenuElement>(currentElement);
    int pageBefore = menu->pageStart;
    renderMenu();
    bool newPage = menu->pageStart != pageBefore;
    renderer->epd.deferFullRefresh = !renderer->epd.forcedFullRefresh;
    renderer->epd.cleanupPartial = newPage;
    if (spread()) renderer->epd.DisplayPictureBoth(leftPageFrameBuffer, rightPageFrameBuffer);
    else renderer->epd.DisplayPicturePartial(true, leftPageFrameBuffer, 0, 0, EPD_HEIGHT, EPD_WIDTH);
    renderer->epd.cleanupPartial = false;
    renderer->epd.deferFullRefresh = false;
    if (newPage) Device::getInstance().restartRepeatTiming();

    if(Device::getInstance().buttonLatchedStates[MIDDLE_BUTTON]) {middleButtonAction(); return;}
    if(Device::getInstance().buttonLatchedStates[PAGE_RIGHT_BUTTON]) {rightPageAction(); return;}
    if(Device::getInstance().buttonLatchedStates[PAGE_LEFT_BUTTON]) {leftPageAction(); return;}
    if(Device::getInstance().buttonLatchedStates[ARROW_DOWN_BUTTON]) {downButtonAction(); return;}
    if(Device::getInstance().buttonLatchedStates[ARROW_UP_BUTTON]) {upButtonAction(); return;}
}

// Redraw what a repeating button moved through with fast, faint updates, re-driving
// every pixel so the faint ones are restored.
void MenuHandler::redrawAfterRepeat()
{
    if (textEntry) { textEntry->cleanup(); return; }
    renderer->epd.cleanupPartial = true;
    if (openPicker(std::static_pointer_cast<MenuElement>(currentElement))) drawValuePartial();
    else drawMenu();
    renderer->epd.cleanupPartial = false;
}

void MenuHandler::drawValuePartial()
{ESP_LOGI("MenuHandler", "Draw value called");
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


    renderer->epd.DisplayPicturePartial(!activeValueElement->onRight, page,
                                x,y,x+width,y+height);


    if(Device::getInstance().buttonLatchedStates[MIDDLE_BUTTON]) {middleButtonAction(); return;}
    if(Device::getInstance().buttonLatchedStates[PAGE_RIGHT_BUTTON]) {rightPageAction(); return;}
    if(Device::getInstance().buttonLatchedStates[PAGE_LEFT_BUTTON]) {leftPageAction(); return;}
    if(Device::getInstance().buttonLatchedStates[ARROW_DOWN_BUTTON]) {downButtonAction(); return;}
    if(Device::getInstance().buttonLatchedStates[ARROW_UP_BUTTON]) {upButtonAction(); return;}
}