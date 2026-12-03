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
        void drawManualFileTransfer(bool disconnect);
        void drawIndexingNotification(std::string bookTitle);
        void drawIndexingNotification(std::string bookTitle,int percent);
        void drawBookOpeningNotification(std::string bookTitle);
        void drawNotification(std::string notificationText);
        // A book that cannot be read; reason says why, when the reader knows.
        void drawErrorNotification(std::string bookTitle, const std::string &reason = "");
        void drawSDcardErrorNotification();
        void drawStorageAccessNotication();
        Renderer *renderer;
        
    private:
        // The indexing notice on the left page. Later calls update its progress bar alone.
        std::string indexingTitle;
        int indexingBarY = -1;

};