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
    // A key going down or up: its usage page and usage (page 7 for keyboards, 12 for
    // consumer controls), and the modifier keys held, as the keyboard report's bits.
    struct KeyEvent {
        uint16_t page, usage;
        uint8_t modifiers;
        bool down;
    };
    static const uint8_t CTRL = 0x11, SHIFT = 0x22, ALT = 0x44, GUI = 0x88;  // left and right
    // Gestures on a remote that reports itself as a touch screen (page-turn remotes made for
    // phones), handed on as usages of a page of our own, as keys are.
    static const uint16_t GESTURE_PAGE = 0xFF00;
    enum Gesture : uint16_t { SWIPE_LEFT = 1, SWIPE_RIGHT, SWIPE_UP, SWIPE_DOWN, TAP };
    // The device's buttons, as keys of a keyboard or remote stand for them.
    // PageUp and PageDown, the keys of those names, turn pages in books and jump a page in
    // menus and lists.
    enum class Key { PageLeft, PageRight, Up, Down, Left, Right, Middle, Back, PageUp, PageDown };
    // The button a key stands for, where nothing takes it as a key; false if none.
    bool keyFor(const KeyEvent &event, Key &key);
    // Called, from Bluetooth's task, for every key that goes down or up, modifier keys
    // included, in the order they did: it queues them with the buttons (Device::queueKey).
    void setEventHandler(void (*handler)(const KeyEvent &event));
    // Hand a key to that handler as if a keyboard had sent it (the console's "type" and "key").
    void deliver(const KeyEvent &event);
    // When a key last went down (esp_timer time), or Bluetooth last started.
    int64_t lastKey();
    // Called from the main loop: wait for the bonded device again if nothing is connected
    // and nothing is waiting.
    void maintain();
    // When maintain next has something to do (esp_timer time), or INT64_MAX: slowing the
    // link after a pause in typing, or, with nothing connected, looking again for the bonded
    // device. The main loop waits until then, or until a change wakes it (setWakeHook).
    int64_t nextDue();
    // Called, from Bluetooth's task, whenever something the main loop shows or acts on
    // changes (a connection, a scan's results, a passkey to show), so it need not look.
    void setWakeHook(void (*hook)());
    // Print the last few disconnections (when, and the reason the controller gave) and link
    // changes, for the console's "status": they happen on battery, away from the console.
    void printHistory();
    // The character a key types on a US keyboard, given the modifiers, or 0.
    int character(const KeyEvent &event);
    // Start the radio and the host, or stop them, releasing their memory.
    bool start();
    void stop();
    bool running();
    // Whether a keyboard is connected and ready: a device whose reports hold keyboard keys.
    bool keyboardConnected();
    // Whether the connected device is a media remote, its track keys turning pages.
    bool mediaRemote();
    // Whether the connected device's latest reports hold this keyboard-page key down: what a
    // held key's repeat checks, so a release lost on the way stops it anyway.
    bool keyHeld(uint16_t page, uint16_t usage);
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
