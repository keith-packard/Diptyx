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

// calibre's wireless device connection (calibre's "Connect to a wireless device", the
// protocol of its smart device driver, which KOReader also speaks): the device finds calibre
// by broadcast and connects to it, and calibre sends books to /sdcard/calibre, and lists,
// fetches, and deletes any book on the card. The session runs in its own task; like the web
// server's, it only records which books it changed, and the main loop updates the library.
namespace Calibre {
    struct Change {
        std::string path; // under /sdcard
        bool removed;
    };

    // A book in the device's library, as calibre is told of it.
    struct CardBook {
        std::string path; // under /sdcard
        std::string title, author, sortAuthor;
    };
    // The books in the device's library, given by the main loop as the session starts and
    // whenever the library changes; the session lists them to calibre with its own.
    void publishCard(std::vector<CardBook> books);

    // Find calibre on the network and connect to it, in the session's task; the radio must
    // be connected. The session ends when calibre disconnects, or by stop().
    bool start();
    void stop();
    // Looking for calibre, or connected to it.
    bool running();
    bool connected();
    // A line about the session: where calibre is, what it is sending, or why it ended.
    std::string status();
    // Whether the status changed since the last call, for the menu.
    bool statusChanged();
    // The book files changed since the last call.
    std::vector<Change> takeChanges();
    // When calibre last asked for something other than a keepalive, in esp_timer
    // microseconds, or when the session started.
    int64_t lastActivity();
    // The book that may not be replaced or deleted, as it is open.
    void protect(const std::string &path);
}
