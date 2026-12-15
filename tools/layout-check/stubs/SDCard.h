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

// Host stand-in for the SD card driver: the card is a directory (layout-check's --fonts and
// --work), so there is nothing to mount. device.h relies on this header for the GPIO and
// FreeRTOS calls it makes inline, and for esp_restart.
#pragma once
#include "driver/gpio.h"
#include "freertos/task.h"
#include <cstdint>
#include <ctime>
#include <string>
#include <vector>
void esp_restart(void) __attribute__((noreturn));
// Reading a directory through FatFS is not done here: callers fall back to the C library.
class SDCard {
public:
    struct DirectoryEntry {
        std::string name;
        bool directory;
        uint64_t size;
        time_t modified;
    };
    bool readDirectory(const std::string &, uint32_t &, std::vector<DirectoryEntry> &) { return false; }
};
