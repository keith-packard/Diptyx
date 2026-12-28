#pragma once
#include <string>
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

class NotificationHandler
{
    public:
        NotificationHandler(Renderer *renderer);

        
        void drawSplash();
        // Draw the splash's progress bar while the splash is shown. It is redrawn at most
        // once a second, without waiting for the panel, so it costs the loading almost nothing.
        void drawSplashProgress(int percent);
        // The splash waits, so a start that loads quickly goes
        // straight to its book or menu: it is drawn only once loading has run until
        // splashDueAt (0: not wanted), from the progress calls and startup's steps.
        void splashWhenSlow();
        int64_t splashDueAt = 0;
        bool splashShown = false;
        int splashBarY = 0;
        int64_t splashBarAt = 0;
        void drawIndexingNotification(const std::string &bookTitle);
        void drawIndexingNotification(const std::string &bookTitle,int percent,bool atOnce=false);
        // Opening a book, with room below its title for a progress bar, which bookProgress
        // draws once laying out the book's first page has taken a second. Over its engraving
        // when the book is to be paginated, which takes a while; otherwise only the band,
        // over what the left page shows (the library, or a notice's engraving), as decoding
        // and drawing the two engravings took 0.6 s of every opening.
        void drawBookOpeningNotification(const std::string &bookTitle, bool engraved = true);
        void bookProgress(const std::string &bookTitle, int percent);
        void drawNotification(std::string notificationText);
        // A book that cannot be read; reason says why, when the reader knows.
        void drawErrorNotification(const std::string &bookTitle, const std::string &reason = "");
        void drawSDcardErrorNotification();
        void drawStorageAccessNotication();
        void drawFileTransferNotification(bool cabled = true);
        void drawPowerOffNotification();
        // Memory ran out and what was being done was given up, the open book closed if there
        // was one; Close, above the Page Left button, goes on.
        void drawMemoryNotice(bool bookClosed);
        // Without engravings (left null), the band is drawn over what the left page shows,
        // and only the left page is updated.
        int drawSplashNotice(const Engraving *left, const Engraving *right,
                             const std::vector<std::pair<std::string, bool>> &lines, int below,
                             bool bandRight = false, bool centered = false);
        void showSplashNotice(bool full = false);
        // Note that indexing is over, so its progress bar is gone from the screen.
        void endIndexing();
        // Whether the panels still show a notice: no display update has come since one was
        // shown. The menus' clock and the status line's marks are not redrawn over it, as
        // drawing the menu's right page would replace half of it.
        bool onPanels() const;
        Renderer *renderer;
        
    private:
        // The indexing notice on the left page. Later calls update its progress bar alone.
        std::string indexingTitle;
        int indexingBarY = -1;
        int64_t indexingBarAt = 0;   // when its bar was last drawn
        // The page buffers the last engraving notice was drawn into.
        unsigned char *noticeLeft = nullptr, *noticeRight = nullptr;
        // The engraving last shown and the display update count after it, so a notice over
        // the same engraving redraws only its band. shownBandTop is the top of that band, and
        // redrawTop the top of the area to redraw.
        const Engraving *shownArt = nullptr;
        unsigned shownUpdates = 0;
        // The display update count after the last notice of any kind was shown.
        unsigned noticeUpdates = 0;
        bool noticeEver = false;
        void noticeShown();
        int shownBandTop = 0, redrawTop = 0;
        bool bandOnly = false;
        // The left page's engraving without its band, kept as the engraving is drawn, for a
        // band drawn later over it: where the new band is smaller, the engraving shows again.
        unsigned char *artLeft = nullptr;

};