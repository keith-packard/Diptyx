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

#pragma once
#include <stdint.h>
#include <string>
#include <vector>

// A web server for moving files between a computer and the SD card over Wi-Fi, running in
// its own task while the device is used. Its page lists the card's folders and uploads,
// downloads, and deletes files; the firmware's own data (book_data) is out of reach, as is
// the book last read. The server only records which books it changed; the main loop takes
// those changes and updates the library.
namespace WebServer {
    struct Change {
        std::string path; // under /sdcard
        bool removed;
    };

    // Start the server, and announce it by mDNS (Wifi::hostname); the radio must be connected.
    bool start();
    void stop();
    bool running();
    // When the last request arrived, in esp_timer microseconds, or when the server started.
    int64_t lastRequest();
    // The book files changed since the last call.
    std::vector<Change> takeChanges();
    // Whether fonts were added to or deleted from the card's fonts folder since the last call.
    bool takeFontsChanged();
    // What the server last did or is doing ("Receiving NAME", "Sent NAME", ...), when that
    // changed since the last call; empty once the server has stopped.
    bool takeActivity(std::string &activity);
    // The library, as JSON, for the page; the main loop gives it whenever it changes.
    void publishLibrary(std::string json);
    // The book that may not be replaced or deleted, as it is open, or last read.
    void protect(const std::string &path);
}
