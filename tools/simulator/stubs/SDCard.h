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

// The simulator's SD card: a folder, so there is nothing to mount. device.h relies on this header for the GPIO and
// FreeRTOS calls it makes inline, and for esp_restart.
#pragma once
#include "driver/gpio.h"
#include "freertos/task.h"
#include <algorithm>
#include <cstdint>
#include <ctime>
#include <string>
#include <vector>
void esp_restart(void) __attribute__((noreturn));
// The simulator's card is a folder (host/card.cpp reads it).
class SDCard {
public:
    struct DirectoryEntry {
        std::string name;
        bool directory;
        uint64_t size;
        time_t modified;
    };
    // A folder's entries, with their sizes and times; cluster is the folder's inode, which
    // the firmware uses to notice a folder met twice.
    bool readDirectory(const std::string &path, uint32_t &cluster, std::vector<DirectoryEntry> &entries);
    // A window of a folder: of the entries whose names come after after, the first most, in
    // byte order (as the device's, lib/sd_card/src/SDCard.h).
    bool readDirectory(const std::string &path, uint32_t &cluster, const std::string &after, size_t most,
                       std::vector<DirectoryEntry> &entries);
    static void keepInWindow(std::vector<DirectoryEntry> &window, size_t most, DirectoryEntry &&entry)
    {
        if (window.size() >= most && !(entry.name < window.back().name)) return;
        auto at = std::lower_bound(window.begin(), window.end(), entry.name,
                                   [](const DirectoryEntry &e, const std::string &name) { return e.name < name; });
        if (at != window.end() && at->name == entry.name) return;
        window.insert(at, std::move(entry));
        if (window.size() > most) window.pop_back();
    }
    bool mountedSuccesfully = true;
};
