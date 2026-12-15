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
#include <string>
#include <vector>

// A check of a FAT16 or FAT32 volume's allocation: every directory is walked from the root,
// each file's and directory's clusters are marked in a bitmap as their chains are followed,
// and the FAT is then compared with the marks. Clusters the FAT holds that nothing reaches
// are lost (a write cut short by a crash leaves them: FatFS allocates clusters as it writes
// and names them in the directory entry only when the file is closed); they are freed when
// repairing, and only when nothing else is wrong, as a damaged directory or a broken chain
// would leave a file's clusters unreached too. Everything else is reported for a computer's
// checker to repair. Platform free: the device and the host test give it sector access.
namespace CardCheck {

// The sectors of a volume, numbered from its start (sector 0 is its boot sector).
struct Disk {
    virtual ~Disk() = default;
    virtual bool read(uint32_t sector, uint32_t count, uint8_t *buffer) = 0;
    virtual bool write(uint32_t sector, uint32_t count, const uint8_t *buffer) = 0;
};

// Where things are, read from the boot sector, in sectors.
struct Layout {
    bool fat32 = false;
    uint32_t sectorSize = 512;
    uint32_t clusterSectors = 0;
    uint32_t fatStart = 0, fatSectors = 0, fats = 0;
    uint32_t rootStart = 0, rootSectors = 0;   // FAT16's fixed root directory
    uint32_t rootCluster = 0;                  // FAT32's root directory
    uint32_t dataStart = 0;
    uint32_t entries = 0;                      // clusters plus the two reserved entries
    uint32_t fsInfo = 0;                       // FAT32's FSInfo sector, or 0
};

// Read the layout from the boot sector; false (with why) when it is not FAT16 or FAT32.
bool readLayout(Disk &disk, Layout &layout, std::string &why);

struct Report {
    uint32_t files = 0, folders = 0;
    uint32_t used = 0;          // clusters the tree reaches
    uint32_t free = 0;          // free clusters, after any repair
    uint32_t lost = 0;          // allocated clusters nothing reaches
    uint32_t freed = 0;         // lost clusters freed
    uint32_t shared = 0;        // files or folders reaching a cluster already reached
    uint32_t mismatched = 0;    // files whose chain disagrees with their size
    uint32_t broken = 0;        // chains through a free, bad, or impossible cluster
    uint32_t badEntries = 0;    // directory entries that cannot be right
    uint32_t clusterBytes = 0;
    bool ioError = false;
    bool aborted = false;       // stopped by the caller
    std::vector<std::string> problems;   // the first few, as "path: what"
    // Whether anything is wrong beyond lost clusters, for a computer to repair.
    bool damaged() const { return shared || mismatched || broken || badEntries || ioError; }
};

struct Options {
    bool repair = false;
    size_t maxProblems = 20;
    // Called now and then; returning false stops the check, which then changes nothing.
    bool (*keepGoing)(void *context) = nullptr;
    void *context = nullptr;
};

Report check(Disk &disk, const Layout &layout, const Options &options);

}
