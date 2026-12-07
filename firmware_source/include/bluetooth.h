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
