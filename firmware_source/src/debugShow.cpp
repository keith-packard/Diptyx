#include "debugDump.h"
#include "device.h"
#include "notificationHandler.h"
#include "menuHandler.h"
#include "reader.h"

bool showNotice(const std::string &name)
{
    Device &device = Device::getInstance();
    NotificationHandler *notices = device.notificationHandler;
    std::string title = device.reader && device.reader->book ? device.reader->book->title : "Moby Dick";
    if (name == "usb-question") {
        // Draw the question as first asked, with neither choice made.
        Device::usbState state = device.usb_state;
        device.usb_state = Device::usbState::Query;
        notices->drawUSBQuery();
        device.usb_state = state;
    }
    else if (name == "transfer") notices->drawManualFileTransfer(false);
    else if (name == "loading-book") notices->drawIndexingNotification(title);
    else if (name == "indexing") notices->drawIndexingNotification(title, 40);
    else if (name == "opening") notices->drawBookOpeningNotification(title);
    else if (name == "error") notices->drawErrorNotification(title);
    else if (name == "sd-error") notices->drawSDcardErrorNotification();
    else if (name == "storage") notices->drawStorageAccessNotication();
    else if (name == "power-off") device.displayOffScreen("POWER OFF");
    else if (name == "standby") device.displayOffScreen("STANDBY");
    else if (name == "back") {
        device.renderer->epd.forceRefresh();
        if (device.state == Device::State::Reading && device.reader->book) device.reader->openPage();
        else device.menuHandler->drawMenu();
    }
    else return false;
    return true;
}
