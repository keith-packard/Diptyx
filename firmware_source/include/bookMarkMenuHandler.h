#pragma once
#include "board.h"
#include <string>
#include <list>
#include <vector>
#include <string.h>
#include <Epub.h>
#include <dirent.h>
#include "esp_log.h"
#include "driver/gpio.h"
#include "renderer.h"
#include <map>
#include "bookHandler.h"
#include <memory>
#include <Epub.h>

class BookMarkMenuHandler
{
    public:
        BookMarkMenuHandler(Book *book, Renderer *renderer,FileParser *fileParser,unsigned char* leftPageFrameBuffer,unsigned char* rightPageFrameBuffer);
        ~BookMarkMenuHandler();


        enum class MenuElementID {
            Return,
            BookSettings,
            NextChapt,
            PrevChapt,
            AddMark,
            GotoMark,
            GotoChapter
        };

        struct MenuElement 
        {
            MenuElementID ID;
            std::string text;
        };

        // ✕ (selected as the bar opens) returns to the book; \uE000 is the dog-ear a bookmarked
        // page shows. The chapters are a double press of a page button away, so
        // they are not here. Contents is a press to the right of ✕, and Settings, at the far
        // end, a press to the left, as the bar wraps around; Add is last of the bookmark pair,
        // as Down adds a bookmark while reading. Each label is its icon and word (label()), the icon alone when
        // the bar is too narrow for them all; text holds the full label, for the console.
        std::vector<MenuElement> menuElements = {
            MenuElement(MenuElementID::Return,"✕"),
            MenuElement(MenuElementID::GotoChapter,"\uE8DE Contents"),
            MenuElement(MenuElementID::GotoMark,"\uE000 Go to"),
            MenuElement(MenuElementID::AddMark,"\uE000 Add"),
            MenuElement(MenuElementID::BookSettings,"⚙ Settings"),
        };
        std::string label(int index, bool brief) const;

        int currentTocIndex = 0;
        int currentMenuElementIndex = 0;
        int currentVerticalElementIndex = 0;
        // Whether the item's list (Contents, Go to) is shown and moved through. On the Diptyx it
        // always is, Up and Down moving in it; on a board whose front buttons alone work the
        // menu (the X3's), it opens with Confirm and closes with Back.
        bool listOpen = BOARD_PAGES > 1;
        // The display list's mark where the page under the menu ends (DisplayList::mark), or -1.
        int pageMark = -1;
        int maxVerticalElements = 0;
        bool bookMarkOnPage = false;


        void drawMenu();
        // Move through the chapter or bookmark list, which reads downward to the bar below
        // it: direction 1 is down, to later items and then the bar, -1 up; it wraps around.
        // A press moves one item, a held button more, and a double press a tenth of the list.
        void moveVertical(int direction, gpio_num_t pin);
        // The first item the list shows, kept as the selection moves; -1 until it is drawn,
        // when it is centered on the selection.
        int listFirst = -1;
        MenuElementID listShown = MenuElementID::Return;

        Renderer *renderer;
        Book *book;
        FileParser *fileParser;
        int selectedBookMarkIndex = -1;

        unsigned char* preservedFramebuffer;

        int drawnTop = 0; // the top of the area the menu last drew, refreshed with the next update
        unsigned char* leftPageFrameBuffer;
        unsigned char* rightPageFrameBuffer;
    private:

};