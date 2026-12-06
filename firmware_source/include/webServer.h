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
