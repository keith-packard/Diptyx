#pragma once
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
            ToggleNightMode,
            ToggleSunlightMode,
            pageDisplay,
            GotoChapter
        };

        struct MenuElement 
        {
            MenuElementID ID;
            std::string text;
        };

        std::vector<MenuElement> menuElements = {
            MenuElement(MenuElementID::Return,"Return to book"),
            MenuElement(MenuElementID::BookSettings,"Book settings"),
            MenuElement(MenuElementID::NextChapt,"Next chapter"),
            MenuElement(MenuElementID::GotoChapter,"Go to chapter"),
            MenuElement(MenuElementID::PrevChapt,"Previous chapter"),
            MenuElement(MenuElementID::ToggleNightMode,"Toggle Dark mode"),
            MenuElement(MenuElementID::ToggleSunlightMode,"Sunlight mode"),
            MenuElement(MenuElementID::pageDisplay,"Display pagecount"),
            MenuElement(MenuElementID::AddMark,"Add bookmark"),
            MenuElement(MenuElementID::GotoMark,"Go to bookmark"),
            
        };

        int currentTocIndex = 0;
        int currentMenuElementIndex = 0;
        int currentVerticalElementIndex = 0;
        int maxVerticalElements = 0;
        bool bookMarkOnPage = false;


        void drawMenu();
        // Move through the chapter or bookmark list, wrapping around at either end. A press
        // moves one item, a held button more, and a double press a tenth of the list.
        void moveVertical(int direction, gpio_num_t pin);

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