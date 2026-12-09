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

uint32_t SDCard::directoryCluster(const std::string &path)
{
    if (!mountedSuccesfully || path.compare(0, m_mount_point.size(), m_mount_point) != 0) return 0;
    // FatFS names volumes by drive number rather than by the VFS mount point
    std::string fatPath = std::to_string(ff_diskio_get_pdrv_card(m_card)) + ":" + path.substr(m_mount_point.size());
    if (fatPath.back() == ':') fatPath += "/";
    FF_DIR dir;
    if (f_opendir(&dir, fatPath.c_str()) != FR_OK) return 0;
    // obj.sclust is declared in ff.h but is not part of the documented FatFS API
    uint32_t cluster = dir.obj.sclust;
    f_closedir(&dir);
    return cluster;
}
