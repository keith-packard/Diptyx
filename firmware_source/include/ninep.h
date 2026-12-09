#pragma once
#include <stdint.h>
#include <string>
#include <vector>

// The card served over the second USB serial port as 9P2000.L, so a computer can mount it
// (Linux: mount -t 9p -o trans=fd) and copy books and fonts while the Diptyx is in use,
// rather than handing the whole card over in drive mode. The firmware stays the card's only
// writer. book_data (which holds Wi-Fi passwords and catalog logins), hidden files, and
// Windows' System Volume Information are out of reach, and the book open on the device may
// be read but not replaced, renamed, or deleted. Like the web server, it only records which
// books and fonts changed; the main loop takes those and updates the library.
namespace Ninep {
    struct Change {
        std::string path; // under /sdcard
        bool removed;
    };

    // Serve the second CDC function (interfaces 2 and 3) in a task of its own, through a
    // TinyUSB class driver of its own; call once USB is up.
    void start();
    // Whether a computer has attached during this USB connection.
    bool attached();
    // Whether a computer is using the card: its session holds files open, as a mount does
    // until it is unmounted.
    bool inUse();
    // When the last request arrived, in esp_timer microseconds.
    int64_t lastRequest();
    // The book files changed since the last call.
    std::vector<Change> takeChanges();
    // Whether fonts were added to or deleted from the card's fonts folder since the last call.
    bool takeFontsChanged();
    // The book that may not be replaced or deleted, as it is open.
    void protect(const std::string &path);
}
