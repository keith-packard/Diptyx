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

// The one place that reaches below the VFS layer into FatFS; see SDCard.h

#include "SDCard.h"
#include "ff.h"
#include "diskio_sdmmc.h"

// A FAT date and time (bits 15-9 the year from 1980, 8-5 the month, 4-0 the day; bits 15-11
// the hour, 10-5 the minute, 4-0 the second halved) as local time, as the VFS layer's stat
// gives it, so the two agree: FAT keeps no time zone or daylight saving time.
static time_t fatTime(uint16_t date, uint16_t time)
{
    struct tm tm = {};
    tm.tm_year = (date >> 9) + 80;
    tm.tm_mon = ((date >> 5) & 15) - 1;
    tm.tm_mday = date & 31;
    tm.tm_hour = time >> 11;
    tm.tm_min = (time >> 5) & 63;
    tm.tm_sec = (time & 31) * 2;
    tm.tm_isdst = -1;
    return mktime(&tm);
}

bool SDCard::readDirectory(const std::string &path, uint32_t &cluster, std::vector<DirectoryEntry> &entries)
{
    entries.clear();
    cluster = 0;
    if (!mountedSuccesfully || path.compare(0, m_mount_point.size(), m_mount_point) != 0) return false;
    // FatFS names volumes by drive number rather than by the VFS mount point
    std::string fatPath = std::to_string(ff_diskio_get_pdrv_card(m_card)) + ":" + path.substr(m_mount_point.size());
    if (fatPath.back() == ':') fatPath += "/";
    FF_DIR dir;
    if (f_opendir(&dir, fatPath.c_str()) != FR_OK) return false;
    // obj.sclust is declared in ff.h but is not part of the documented FatFS API
    cluster = dir.obj.sclust;
    FILINFO info;
    while (f_readdir(&dir, &info) == FR_OK && info.fname[0]) {
        entries.push_back({info.fname, (info.fattrib & AM_DIR) != 0, (uint64_t)info.fsize, fatTime(info.fdate, info.ftime)});
    }
    f_closedir(&dir);
    return true;
}

bool SDCard::readDirectory(const std::string &path, uint32_t &cluster, const std::string &after, size_t most,
                           std::vector<DirectoryEntry> &entries)
{
    entries.clear();
    cluster = 0;
    if (!mountedSuccesfully || path.compare(0, m_mount_point.size(), m_mount_point) != 0) return false;
    std::string fatPath = std::to_string(ff_diskio_get_pdrv_card(m_card)) + ":" + path.substr(m_mount_point.size());
    if (fatPath.back() == ':') fatPath += "/";
    FF_DIR dir;
    if (f_opendir(&dir, fatPath.c_str()) != FR_OK) return false;
    cluster = dir.obj.sclust;
    entries.reserve(most + 1);
    FILINFO info;
    while (f_readdir(&dir, &info) == FR_OK && info.fname[0]) {
        std::string name = info.fname;
        if (!after.empty() && !(after < name)) continue;
        keepInWindow(entries, most, {std::move(name), (info.fattrib & AM_DIR) != 0, (uint64_t)info.fsize, fatTime(info.fdate, info.ftime)});
    }
    f_closedir(&dir);
    return true;
}
