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
#include <ctime>
#include <string>
#include <stdint.h>
#include <string>
#include <vector>

// The card served as 9P2000.L over the MTP interface (mtp.cpp), through the host package's
// relay, so a computer can mount it (Linux: mount -t 9p -o trans=fd) and copy books and
// fonts while the Diptyx is in use,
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

    // Start the card worker; call once USB is up. The MTP interface (mtp.cpp) carries 9P
    // too, and hands each session here.
    void start();
    // Serve 9P on the MTP interface, beginning with the n bytes the MTP task received,
    // until the connection resets (gen is no longer Mtp::generation()) or an MTP command
    // comes, whose bytes are copied into rest (at most restSize) and their count returned.
    uint32_t serveSession(const uint8_t *first, uint32_t n, uint32_t gen, uint8_t *rest, uint32_t restSize);
    // The X3 (no USB OTG, so no second port): serve one session on the console's own port,
    // lent by the console's "9p" command, until the host sends "~9p end\n" in place of a
    // message, leaves the bus, or is silent for 30 s holding no files (a kernel mount holds
    // its root until unmounted). Messages are at most 8 KB. Returns how it ended, for the
    // console: "ended" when the host ended it.
    const char *serveConsole();
    // The USB connection was reset, pulled, or configured again, or the host closed the
    // port: the session is over (connectionReset, from the USB task), and endSession, from
    // the MTP task, closes its files.
    void connectionReset();
    void endSession();
    // Whether a computer has attached during this USB connection.
    bool attached();
    // What the mounting computer told the device in the attach's aname, a list of key=value
    // pairs separated by ";", values percent-encoded, unknown keys ignored (mount.duodecimo
    // sends time, seconds since 1970, and tz, its POSIX time zone rule, and with a umask,
    // uid, gid, dmode, and fmode, the owner and modes every file is shown with). takeClock gives the
    // time and zone once, for the main loop to set the clock with; false when none came.
    bool takeClock(time_t &seconds, std::string &zone);
    // Whether a computer is using the card: its session holds files open, as a mount does
    // until it is unmounted.
    bool inUse();
    // When the last request arrived, in esp_timer microseconds.
    int64_t lastRequest();
    // The book files changed since the last call.
    std::vector<Change> takeChanges();
    // Whether fonts were added to or deleted from the card's fonts folder since the last call.
    bool takeFontsChanged();
    // Print the requests served by type, and the bytes read and written, for "status".
    void printStats();
    // When the card was last written (data written, or a file made, renamed, or removed),
    // as esp_timer_get_time() counts.
    int64_t lastWrite();
    // The book that is open: it may not be deleted or renamed, and a write over it moves it
    // aside first (replaced).
    void protect(const std::string &path);
    // The open book, written over by a host: it was moved to REPLACED_COPY, where the reader
    // goes on reading it, until the main loop reopens the book from its new file and calls
    // replacedDone, which deletes the copy. Empty when none is.
    std::string replaced();
    void replacedDone();
    // Shared with the MTP server (mtp.cpp), which serves the card by the same rules:
    // whether a name in a folder may be seen; record a changed file, or every file under a
    // changed folder, for the main loop (takeChanges, takeFontsChanged, lastWrite); whether
    // a path is the open book; and move the open book aside before it is written over.
    bool visible(const std::string &dir, const char *name);
    void noteChange(const std::string &path, bool removed, bool isDir);
    bool isProtected(const std::string &path);
    bool moveAside(const std::string &path);
    extern const char *const REPLACED_COPY;
}
