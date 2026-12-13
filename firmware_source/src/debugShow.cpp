/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of this
 * software and associated documentation files (the "Software"), to deal in the Software
 * without restriction, including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
 * to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or
 * substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
 * PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
 * FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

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
    else if (name == "splash") {
        notices->drawSplash();
        notices->splashShown = false; // nothing is loading
    }
    else if (name == "transfer") notices->drawFileTransferNotification(true);
    else if (name == "transfer-uncabled") notices->drawFileTransferNotification(false);
    else if (name == "loading-book") notices->drawIndexingNotification(title);
    else if (name == "indexing") notices->drawIndexingNotification(title, 40, true);
    else if (name == "opening") notices->drawBookOpeningNotification(title);
    else if (name == "opening-band") notices->drawBookOpeningNotification(title, false);
    else if (name == "error") notices->drawErrorNotification(title);
    else if (name == "sd-error") notices->drawSDcardErrorNotification();
    else if (name == "storage") notices->drawStorageAccessNotication();
    else if (name == "power-off") notices->drawPowerOffNotification();
    else if (name == "notice") notices->drawNotification("Opening userManual.epub");
    else if (name == "standby") device.displayOffScreen("Standby");
    else if (name == "back") {
        device.renderer->epd.forceRefresh();
        if (device.state == Device::State::Reading && device.reader->book) device.reader->openPage();
        else device.menuHandler->drawMenu();
    }
    else return false;
    return true;
}
