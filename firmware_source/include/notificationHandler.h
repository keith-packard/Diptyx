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

        
        void drawUSBQuery();
        void drawSplash();
        // Draw the splash's progress bar while the splash is shown. It is redrawn at most
        // once a second, without waiting for the panel, so it costs the loading almost nothing.
        void drawSplashProgress(int percent);
        bool splashShown = false;
        int splashBarY = 0;
        int64_t splashBarAt = 0;
        void drawIndexingNotification(std::string bookTitle);
        void drawIndexingNotification(std::string bookTitle,int percent);
        void drawBookOpeningNotification(std::string bookTitle);
        void drawNotification(std::string notificationText);
        // A book that cannot be read; reason says why, when the reader knows.
        void drawErrorNotification(std::string bookTitle, const std::string &reason = "");
        void drawSDcardErrorNotification();
        void drawStorageAccessNotication();
        void drawFileTransferNotification(bool cabled = true);
        void drawPowerOffNotification();
        int drawSplashNotice(const uint8_t *left, const uint8_t *right,
                             const std::vector<std::pair<std::string, bool>> &lines, int below,
                             bool bandRight = false, bool centered = false);
        void showSplashNotice(bool full = false);
        // Note that indexing is over, so its progress bar is gone from the screen.
        void endIndexing() { indexingBarY = -1; }
        Renderer *renderer;
        
    private:
        // The indexing notice on the left page. Later calls update its progress bar alone.
        std::string indexingTitle;
        int indexingBarY = -1;
        // The page buffers the last engraving notice was drawn into.
        unsigned char *noticeLeft = nullptr, *noticeRight = nullptr;
        // The engraving last shown and the display update count after it, so a notice over
        // the same engraving redraws only its band. shownBandTop is the top of that band, and
        // redrawTop the top of the area to redraw.
        const uint8_t *shownArt = nullptr;
        unsigned shownUpdates = 0;
        int shownBandTop = 0, redrawTop = 0;
        bool bandOnly = false;

};