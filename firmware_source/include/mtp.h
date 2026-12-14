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

// The card served over MTP (Media Transfer Protocol), the standard Windows uses for
// phones and players (and libmtp elsewhere), in the first USB configuration, which a
// computer takes unless told otherwise; the second serves 9P to Linux with the host
// package. MTP is PTP (ISO 15740) over USB, as the Still Image class: each transaction is a
// command container on the bulk OUT endpoint, data in one direction or none, and a response
// on the bulk IN endpoint. Objects are the card's files and folders, numbered (handles) as
// they are listed and remembered by path for the session. The same rules as 9P's apply:
// book_data, System Volume Information, and the open book's replacement are as Ninep's, and
// books and fonts changed are recorded for the main loop through Ninep's changes.
namespace Mtp {
    // The MTP interface's number in the first configuration.
    static constexpr uint8_t INTERFACE = 2;
    // Serve the MTP interface in a task of its own; call once USB is up.
    void start();
    // Whether a computer has opened an MTP session during this USB connection.
    bool attached();
    // When the last request arrived, in esp_timer microseconds.
    int64_t lastRequest();
    // The class driver, for TinyUSB's application drivers (ninep.cpp gives both).
    const void *classDriver();
}
