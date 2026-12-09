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

// Bluetooth Low Energy, for keyboards and page-turn remotes: the controller and NimBLE's host,
// started only while wanted, and a HID over GATT client of our own.
namespace Bluetooth {
    // The device's buttons, as keys of a keyboard or remote stand for them.
    // PageUp and PageDown, the keys of those names, turn pages in books and jump a page in
    // menus and lists.
    enum class Key { PageLeft, PageRight, Up, Down, Left, Right, Middle, Back, PageUp, PageDown };
    // Called, from Bluetooth's task, as each key that stands for a button goes down, and up.
    void setKeyHandler(void (*handler)(Key key, bool down));

    // A key going down or up: its usage page and usage (page 7 for keyboards, 12 for
    // consumer controls), and the modifier keys held, as the keyboard report's bits.
    struct KeyEvent {
        uint16_t page, usage;
        uint8_t modifiers;
        bool down;
    };
    static const uint8_t CTRL = 0x11, SHIFT = 0x22, ALT = 0x44, GUI = 0x88;  // left and right
    // Called, from Bluetooth's task, for every key that goes down or up, before the key is
    // taken as a button; it returns true when it takes the key itself.
    void setEventHandler(bool (*handler)(const KeyEvent &event));
    // The character a key types on a US keyboard, given the modifiers, or 0.
    int character(const KeyEvent &event);
    // Start the radio and the host, or stop them, releasing their memory.
    bool start();
    void stop();
    bool running();
    // Whether a keyboard is connected and ready: a device whose reports hold keyboard keys.
    bool keyboardConnected();
    // The connected device's name, or empty.
    std::string connectedName();
    // Counts changes a menu shows: connections made and lost, scans ending, devices found.
    uint32_t changes();
    // Whether a scan is running, and what scans found: devices offering keys, by name.
    bool scanning();
    std::vector<std::string> foundNames();
    // Connect to the nth device found, pairing with it if it is new.
    void connectFound(int n);
    // The devices paired with, and forgetting one by its address.
    struct Paired {
        std::string address, name;
    };
    std::vector<Paired> paired();
    void forget(const std::string &address);
    // A passkey to show while a device pairs, for the reader to type on it; true once for each.
    bool takePasskey(uint32_t &passkey);
    // Look for keyboards and other HID devices for this many seconds, logging each found.
    void scan(int seconds);
    // Run a console command: "start", "stop", "scan", "connect N", "reconnect", "dump",
    // "forget", or "memory".
    void console(const char *command);
}
