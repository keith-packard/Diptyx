#pragma once
#include <string>
#include "wifi.h"
#include <list>
#include <vector>
#include <string.h>
#include "htmlParser.h"
#include <Epub.h>
#include <dirent.h>
#include "esp_log.h"
#include "renderer.h"
#include <map>
#include <memory>
#include "UIElements.h"
#include "textEntry.h"

class MenuHandler
{
    public:
        MenuHandler(Renderer *renderer);

        void middleButtonAction();
        void rightButtonAction();
        void leftButtonAction();
        void upButtonAction();
        void downButtonAction();
        void rightPageAction();
        void leftPageAction();
        void doubleTapDownAction();
        void doubleTapUpAction();

        void SetBookElementActive(Book* book);
        void layoutLibraryMenu();
        void updateSettingsValues();
        void layoutFontSelect();
        std::shared_ptr<ValueElement> familyPicker(const std::string &name, const std::string &description, int *setting);
        void updateFontSize();
        void updateFontSelect();
        void updateFont();
        
        bool spread() const;
        void renderMenu();
        void drawMenu();
        void drawValuePartial();
        void redrawAfterRepeat();
        void drawMenuSelection();
        void openBook(Book *book);
        void openBookSettings(Book *book);
        bool buzzDisabled = false;
        std::function<void()> displayIdleCallbackReturn;

        Renderer *renderer;
        std::shared_ptr<UIElement> currentElement;
        std::shared_ptr<MenuElement> mainMenu;
        std::shared_ptr<MenuElement> settingsMenu;
        std::shared_ptr<MenuElement> deviceSettingsMenu;
        std::shared_ptr<MenuElement> readSettingsMenu;
        std::shared_ptr<MenuElement> einkSettingsMenu;
        std::shared_ptr<MenuElement> libraryMenu; 
        std::shared_ptr<HorizontalMenuElement> librarySubMenuElement; 
        std::shared_ptr<ValueElement> fontSelectBox; 
        std::shared_ptr<ValueElement> fontSizeBox; 
        std::shared_ptr<ValueElement> menuFontBox; 
        std::shared_ptr<ValueElement> menuSizeBox; 
        int fillSizePicker(ValueElement &picker, int family, int pixels);
        void updateMenuSize();
        std::shared_ptr<FavoritesFolderElement> favoriteBooksFolder; 

        unsigned char* leftPageFrameBuffer;
        unsigned char* rightPageFrameBuffer;
        // Settings' Wi-Fi menu: the networks in range, from a scan each time it is opened.
        std::shared_ptr<MenuElement> wifiMenu;
        void refreshWifiMenu();
        void pollWifiScan();
        bool wifiScanning = false, wifiScanWasConnected = false;
        std::vector<Wifi::Network> wifiNetworks;
        void layoutWifiMenu();
        std::shared_ptr<UIElement> wifiShortcut; // Settings' connect or disconnect item
        void updateWifiShortcut();
        std::shared_ptr<UIElement> webTransferItem;
        void updateWebTransferItem();
        void toggleWebTransfer();
        void stopWebTransfer();
        // Whether the menu shows the library or a folder in it, whose items the library's
        // changes would replace.
        bool inLibrary();
        std::string libraryJson();
        bool tickClock();
    private:
        void joinNetwork(const std::string &ssid, bool open, int channel);
        void connectTo(const std::string &ssid, const std::string &password, int channel);
        void connectKnown();
        void reportConnection(Wifi::Result result, const std::string &ssid);
        std::string wifiStatus();
        std::string wifiTimeServer; // the server that last set the clock
        std::string clockLine();
        std::string shownClock; // the time the menu last showed, to redraw when it changes
        // The keyboard, while text is being typed; input goes to it, and when it is done its
        // text goes to textEntryDone.
        std::unique_ptr<TextEntry> textEntry;
        std::function<void(const std::string &)> textEntryDone;
        void finishTextEntry(TextEntry::Outcome outcome);
        Book *bookToReturnTo = nullptr; // set while Book settings were opened from the reader
        std::shared_ptr<UIElement> elementBeforeBookSettings;
};