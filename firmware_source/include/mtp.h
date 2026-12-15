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
// phones and players (and libmtp elsewhere), on the interface beside the console. The same
// interface carries 9P for Linux with the host package, whose relay claims it and passes
// the kernel's 9P messages through: each exchange is MTP or 9P by its first bytes (an MTP
// command container's type, 1, at byte 4, where a 9P request's type, never 1, is), and 9P
// messages go to the 9P server (Ninep::serveSession). The device so has one configuration,
// as Windows and macOS need to see its functions, and the four IN endpoints the ESP32-S3
// has beside EP0 suffice: two for the console, two for this interface.
//
// MTP is PTP (ISO 15740) over USB, as the Still Image class: each transaction is a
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
    // Whether a computer is using the card: it has a session open, as Windows does from
    // seeing the device until it is unplugged (Ninep::inUse is a 9P mount's).
    bool inUse();
    // When the last request arrived, in esp_timer microseconds.
    int64_t lastRequest();
    // The interface's bulk transfers, which the 9P server shares (ninep.cpp): receive one
    // transfer of at most want bytes (a multiple of 64), returning the bytes received, or -1
    // when the connection was reset (or the host cancelled); send one transfer of at most
    // 4096 bytes (0 sends a zero-length packet). gen is the connection the caller serves,
    // from generation(), which changes at each reset and configuration.
    int32_t receive(uint8_t *dst, uint32_t want, uint32_t gen);
    bool send(const uint8_t *src, uint32_t n, uint32_t gen);
    // The same, apart: arm the next receive's transfer ahead of it; start a send, and wait
    // for it (the next sendStart waits for the one before).
    bool arm(uint32_t want, uint32_t gen);
    bool sendStart(const uint8_t *src, uint32_t n, uint32_t gen);
    bool sendWait(uint32_t gen);
    uint32_t generation();
}
