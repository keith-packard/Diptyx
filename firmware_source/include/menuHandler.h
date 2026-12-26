#pragma once
#include "bluetooth.h"
#include "catalog.h"
#include <string>
#include "opds.h"
#include "choiceBar.h"
#include "wifi.h"
#include <deque>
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

#include "cardFs.h"

class MenuHandler
{
    public:
        MenuHandler(Renderer *renderer);
        // Make the menus' items, once: at once on a board with PSRAM, else when first used.
        void build();
        bool built = false;
        // Without PSRAM, let the menus' items go while a book is read with no menu shown
        // (about 12 KB of what lasts on the X3); every way into the menus builds them again,
        // as after starting. Where each menu's selection stood is not kept.
        void release();
        // Without PSRAM, the changes between the menus and a book, each a mode of its own
        // (Memory::enterMode): asked for here, and made by the main loop's changeOwed once the
        // press that asked has returned, as the item whose action asked is freed by the change.
        // To the book at path, saving and closing any open first; and back to the menus, at
        // the place they were left for a book. On a board with PSRAM, at once, as before.
        void askChangeToBook(const std::string &path);
        void askChangeToMenus();
        void changeOwed();
        // The change to the book at path, made at once (at startup, from the console, from
        // the main loop); whether it opened.
        bool changeToBook(const char *path);
        void changeToMenus();
        // The menus' mode begun, with nothing made or drawn yet (after running out of memory,
        // a notice is drawn instead).
        void enterMenusMode();

        void middleButtonAction();
        void rightButtonAction();
        void leftButtonAction();
        void upButtonAction();
        void downButtonAction();
        void rightPageAction();
        void leftPageAction();
        void doubleTapDownAction(bool pageKey = false);
        void doubleTapUpAction(bool pageKey = false);

        void SetBookElementActive(Book* book);
        void layoutLibraryMenu();
        void updateSettingsValues();
        void layoutFontSelect();
        std::shared_ptr<ValueElement> familyPicker(const std::string &name, const std::string &description, int *setting);
        void fillFamilyPicker(ValueElement &picker);
        void updateFontSize();
        void updateFontSelect();
        // The menu shown, as one line of JSON for the console's "screen": its title, which
        // item is selected and which are drawn, and each item's text and value.
        std::string screenJson();
        // Apply a value item's value as confirming it in the menu does.
        void applyValue(const std::shared_ptr<ValueElement> &value);
        // The font picker: a family picker's families as a menu filling both pages, grouped
        // by what they are for, each name set in its own face (FontEntryElement).
        void openFontPicker(const std::shared_ptr<ValueElement> &value);
        std::shared_ptr<MenuElement> fontPicker; // the picker last opened, held while it is in use
        // The console's "set NAME=VALUE": find the value item of that name anywhere in the
        // menus and give it the value whose label (or number) is VALUE. Returns what was done.
        std::string setByName(const std::string &name, const std::string &value);
        // The console's "set NAME": the value that item shows.
        std::string valueByName(const std::string &name);
        // The first value item of that name, depth first from the main menu, or null.
        std::shared_ptr<ValueElement> findValue(const std::string &name);
        std::shared_ptr<ValueElement> findSetting(const std::string &name);
        int selectByName(const std::string &name);
        // What the web server last did, shown under its menu item.
        std::string webActivity;
        // Offer the families again, after the fonts were indexed anew.
        void refillFontPickers();
        // Whether a menu holding the font pickers is open, so the fonts must not change.
        bool showingFontPickers() const;
        // Whether the selected item is a value marked for changing in place, which the page
        // buttons step (rightButtonAction, leftButtonAction); a picker, opened, is moved
        // through with up and down instead.
        bool steppingValue() const;
        // Leave that value as it was before it was marked.
        void cancelSteppingValue();
        void updateFont();
        
        bool spread() const;
        void renderMenu();
        // Draw the whole menu, the selection's move, or the selected value; while the main
        // loop acts on input (Device::deferDraws), each is recorded, the most it asks for
        // kept, and drawn by drawOwed once no input waits.
        void drawMenu();
        void drawValuePartial();
        void drawMenuSelection();
        // A change in the open text box or choice bar, drawn as the selection's move is.
        void drawEntry();
        enum class Owed { None, Value, Selection, Menu };
        Owed owed = Owed::None;
        void drawOwed();
        void openBook(Book *book);
        void openBookSettings(Book *book);
        bool buzzDisabled = false;
        std::function<void()> displayIdleCallbackReturn;

        Renderer *renderer;
    private:
        void owe(Owed what);
        bool drafting() const;
        void showMenu();
        void showValue();
        void showSelection();
        // The menu whose pages were last sent, and the panels' update count just after: while
        // nothing else has been sent, the pages are still the menu's (showSelection).
        void sentPages() { sentMenu = currentElement.get(); menuSent = renderer->epd.updates; }
        const UIElement *sentMenu = nullptr;
        unsigned menuSent = ~0u;
        // The menu last shown, and whether a picker was open in it, for a change of screen to
        // take the full update owed (showMenu); by address, as holding it held the menu, and
        // its items, after the menus were let go (release).
        const UIElement *shownElement = nullptr;
        bool shownPicker = false;
        std::string showcasePage();
    public:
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
        // The interface's language: the card's translations (Translation::languages), by
        // index, English first.
        std::shared_ptr<ValueElement> languageBox;
        int languageChoice = 0;
        std::shared_ptr<ValueElement> menuSizeBox; 
        int fillSizePicker(ValueElement &picker, int family, int pixels);
        void updateMenuSize();
        std::shared_ptr<FavoritesFolderElement> favoriteBooksFolder; 

        unsigned char* leftPageFrameBuffer;
        unsigned char* rightPageFrameBuffer;
        // Settings' Wi-Fi menu: the networks in range, from a scan each time it is opened.
        std::shared_ptr<MenuElement> wifiMenu;
        void refreshWifiMenu();
        // An OPDS catalog: its name, its first feed, its search template when known, and a
        // line about it; the login it asks for, if any, and the scheme it accepted the login
        // by; and whether it was added by address, and saved, or is being added. Its record
        // is kept by its key: a server found on the network by its host name, port, and
        // path, which stay the same when its address changes; any other by its first feed.
        struct Library {
            std::string name{}, url{}, search{}, detail{};
            std::string user{}, password{}, scheme{};
            bool saved = false, adding = false;
            std::string key{};
            const std::string &id() const { return key.empty() ? url : key; }
            bool plainLogin = false; // it asked for its login by Basic over plain HTTP, readable on the network
        };
        void askForLogin(const std::string &url);
        void pollLibrarySearch();
        void pollWifiScan();
        // Settings' Bluetooth: turning it on and off, the device connected, finding and pairing
        // keyboards and remotes, and forgetting them. The main loop polls it, to show a
        // passkey to type and to redraw the menu as devices come and go.
        std::shared_ptr<MenuElement> bluetoothMenu;
        void openBluetooth();
        void layoutBluetoothMenu();
        void pollBluetooth();
        uint32_t bluetoothSeen = 0;
        bool passkeyNotice = false;  // a pairing's passkey is shown over the menu
        // The password last refused for each network, offered again to correct (not saved).
        std::map<std::string, std::string> refusedPasswords;
        // Whether the keyboard panel is open, and a key of a Bluetooth keyboard typed into it.
        bool typingText() const { return textEntry != nullptr; }
        void textKey(const Bluetooth::KeyEvent &event);
        // A character typed on the soft keyboard, into the open text box.
        void textCharacter(int character);
        bool wifiScanning = false, wifiScanWasConnected = false;
        std::vector<Wifi::Network> wifiNetworks;
        void layoutWifiMenu();
        std::shared_ptr<MenuElement> librariesMenu;
        // Notes: a new one, then those on the card, most recently changed first.
        std::shared_ptr<MenuElement> notesMenu;
        std::vector<std::string> notePaths; // each note listed, in the notes menu's order after New note
        void openNotes();
        // Without PSRAM, the library from the catalog on the card (libraryCatalog.h): brought
        // up to date, then its authors listed, or letter ranges of them when they do not fit
        // one spread. Made as it is entered; a range's authors and an author's books are
        // made as each is entered (CatalogMenuElement), and given up as it is left.
        void openCatalogLibrary();
        // A stretch of the catalog one menu lists: the authors from from up to to (their
        // parts, to empty for the end), or one author's books (part) in an order, from from up
        // to to (whole keys, empty for the author's first and last).
        struct CatalogStretch {
            Catalog::Order order;
            bool books;
            std::string part, from, to;
        };
        // An entry of such a menu: an author (from its part), a letter range of the stretch
        // (from, to), or a book (from its path).
        struct CatalogEntry {
            enum Kind : uint8_t { AUTHOR, RANGE, BOOK } kind;
            std::string name, description, from, to;
        };
        // A stretch's entries: its authors or books when they fit a spread of menu, else letter
        // ranges of them, a spread's at most, each made in turn as it is entered. So no menu
        // holds more than a spread's entries, however many books an author has.
        void makeStretch(MenuElement &menu, const CatalogStretch &stretch, std::vector<CatalogEntry> &entries);
        void addEntries(MenuElement &menu, const CatalogStretch &stretch, const std::vector<CatalogEntry> &entries);
        // The library's top level as last made, kept for the next visit while the catalog stays
        // as it was (LibraryCatalog::generation).
        std::vector<CatalogEntry> catalogTop;
        uint32_t catalogTopGeneration = UINT32_MAX;
        // Open the book at path: from its record, else read as the library reads it.
        void openBookAt(const std::string &path);
        // Show the main menu, Notes selected, as a note closes.
        void closeNotes();
        Library library; // the one browsed
        struct LibrarySearch {
            struct mdns_search_once_s *search;
            const char *path; // the feed's path when the TXT record gives none
            bool calibre;     // a search for calibre's content server
        };
        // The libraries always list calibre's content server: where the search found one,
        // that the search goes on, or that it found none.
        std::shared_ptr<UIElement> calibreLibrary;
        bool calibreFound = false;
        std::shared_ptr<UIElement> libraryItem(const Library &found);
        std::vector<LibrarySearch> librarySearches;
        std::vector<std::string> discovered; // the feeds of the libraries found
        void openLibraries();
        void addLibraryItem(const Library &found);
        void stopLibrarySearch();
        std::string catalogUrl;                  // the feed shown
        // The feeds before it, for the back button, with the item that was selected in each.
        std::vector<std::pair<std::string, int>> catalogHistory;
        struct CachedFeed {
            std::string url;
            Opds::Feed feed;
            int64_t fetchedAt;
        };
        std::deque<CachedFeed> catalogCache; // most recent first
        std::shared_ptr<MenuElement> catalogMenu;
        std::vector<std::shared_ptr<UIElement>> retiredCatalogItems;
        void openCatalog(const std::string &url, bool forward = true, int selected = 0);
        void downloadBook(const Opds::Link &link, const std::string &title, std::shared_ptr<ActionElement> item);
        int64_t progressShownAt = 0;
        std::unique_ptr<ChoiceBar> choiceBar; // a choice offered over the page, such as after a download
        std::function<void(int)> choiceDone;
        void showProgress(int64_t received, int64_t length);
        std::shared_ptr<UIElement> wifiShortcut; // Settings' connect or disconnect item
        void updateWifiShortcut();
        void showExampleNetworks(bool on);
        std::shared_ptr<UIElement> webTransferItem;
        void updateWebTransferItem();
        void toggleWebTransfer();
        void stopWebTransfer();
        std::shared_ptr<UIElement> calibreItem;
        void updateCalibreItem();
        void toggleCalibre();
        void stopCalibre();
        void calibreEnded();
        void publishCardToCalibre();
        // Whether the menu shows the library or a folder in it, whose items the library's
        // changes would replace.
        bool inLibrary();
        // Where the reader is in the library, recorded before books are added or removed and
        // the library made again (layoutLibraryMenu), and found again in the new one: the
        // menus from the library down to the one shown, the selected entry and its neighbors
        // nearest first (a removed book's place goes to one of them), and what the menu shows,
        // to redraw it only when that changed. Entries are named by libraryKey, which reads
        // their books, so the place is recorded while they are all still there.
        struct LibraryPlace {
            bool inLibrary = false;
            std::vector<std::string> path, candidates;
            int selected = 0;
            std::string shown;
        };
        LibraryPlace libraryPlace();
        // Returns whether the menu shown is to be drawn again.
        bool restoreLibraryPlace(const LibraryPlace &place);
        std::string libraryJson();
        bool tickClock();
        // Draw the right page again for a change in its status line.
        void refreshStatus();
        // One line saying what a card check found, for its menu item and notices; ok is false,
        // with why, when the card could not be checked.
        static std::string cardCheckSummary(bool ok, const CardCheck::Report &report, const std::string &why);
        // Show what a card check found: as a third line of Device settings' check item, and, when
        // the card is damaged, as an error notice (only if the menu is shown, when notice).
        void showCardCheck(bool ok, const CardCheck::Report &report, const std::string &why, bool notice);
        std::shared_ptr<ActionElement> cardCheckItem;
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