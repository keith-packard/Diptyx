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

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "sd_protocol_types.h"

// The card's sectors as FatFS reads and writes them: our own disk layer in place of
// ESP-IDF's, over the same SD driver, so the card's traffic can be counted, and cached.
namespace CardDisk {

// What went to the card since the last reset: commands and sectors, read and written, the
// reads of the FAT (the allocation tables) apart, the reads into memory the SD host cannot
// reach by DMA (which ESP-IDF's driver reads a sector a command), and the time in each.
struct Counts {
    uint32_t reads = 0, readSectors = 0, fatSectors = 0, nonDmaReads = 0, nonDmaSectors = 0;
    uint32_t writes = 0, writeSectors = 0;
    uint32_t errors = 0;    // transfers the card failed (each tried again once at 20 MHz)
    int64_t readUs = 0, writeUs = 0;
};

// The card's clock now, in kHz: 40000 once it is switched to high speed, 20000 when it has
// none, or after an error at 40 MHz, which is remembered for the card (by its CID) in NVS.
int clockKhz();
// For testing the fallback: the next read fails as a CRC error would; and the record of a
// card kept at 20 MHz is erased, so it starts at 40 again at the next mount.
void fault();
void forgetSlow();

// Take over the drive FatFS mounted the card on.
void attach(int drive, sdmmc_card_t *card);
Counts counts();
void reset();
std::string describe(const Counts &c);

// Time the card's slow operations, a line each, given to print: stat and open by name in a
// large folder, and, for each file named, seeks backward through it and a sequential read.
void bench(const std::string &folder, const std::vector<std::string> &files,
           const std::function<void(const std::string &)> &print);

}
