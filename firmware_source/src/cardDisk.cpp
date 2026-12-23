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

#include "cardDisk.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "diskio_impl.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "sdmmc_cmd.h"
#include "driver/sdmmc_types.h"
#include "nvs.h"

static const char *TAG = "cardDisk";

namespace {
sdmmc_card_t *card;
// The FAT's sectors, from the volume's boot sector: [fatStart, dataStart) holds the tables
// (and, on FAT16, the root folder), the rest folders and files.
uint32_t fatStart, dataStart;
// FatFS's calls come from whichever task uses the card, under FatFS's volume lock; the
// counts are read by the console, so each is kept whole.
std::atomic<uint32_t> reads, readSectors, fatSectors, nonDmaReads, nonDmaSectors, writes, writeSectors, errors;
std::atomic<int64_t> readUs, writeUs;
std::atomic<bool> faultNext;   // the console's "card fault": the next read fails, as a test
// A sector of DMA-capable memory, made as the card is attached and kept: a transfer whose
// buffer the host cannot reach is bounced by the driver through a buffer it allocates, as
// large as the transfer and down to a sector, and when even a sector was refused the read
// failed. The X3 then loaded Ghostroots without its table of contents and counted every
// chapter as empty, which its record kept. Such a transfer goes a sector at a time through
// this one instead (under FatFS's volume lock, so one at a time).
const size_t SECTOR = 512;
uint8_t *spareSector;

// A card that failed a transfer at 40 MHz is kept at 20 from then on: its CID's maker and
// serial number, in NVS, so a card put in later starts at 40 again.
const char *NVS_SPACE = "card", *NVS_SLOW = "slow";

uint64_t cardId()
{
    return (uint64_t)card->cid.mfg_id << 32 | (uint32_t)card->cid.serial;
}

bool knownSlow()
{
    nvs_handle_t h;
    uint64_t id = 0;
    if (nvs_open(NVS_SPACE, NVS_READONLY, &h) != ESP_OK) return false;
    bool slow = nvs_get_u64(h, NVS_SLOW, &id) == ESP_OK && id == cardId();
    nvs_close(h);
    return slow;
}

void setClock(int khz)
{
    // Through the host's own hook, the SDMMC host's or the SPI host's (the X3's).
    if (card->host.set_card_clk && card->host.set_card_clk(card->host.slot, khz) == ESP_OK) {
        card->max_freq_khz = khz;
        card->real_freq_khz = khz;
    }
}

// After a failed transfer: at 40 MHz, drop to 20 and remember the card, and say so, so
// the transfer is tried again; at 20, nothing more to try.
bool slowDown()
{
    if (card->real_freq_khz <= SDMMC_FREQ_DEFAULT) return false;
    ESP_LOGW(TAG, "an error at %d kHz: the card stays at 20 MHz from now on", card->real_freq_khz);
    setClock(SDMMC_FREQ_DEFAULT);
    nvs_handle_t h;
    if (nvs_open(NVS_SPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u64(h, NVS_SLOW, cardId());
        nvs_commit(h);
        nvs_close(h);
    }
    return true;
}

DSTATUS init(BYTE) { return 0; }
DSTATUS status(BYTE) { return 0; }

// A transfer the driver could not bounce for want of memory, made a sector at a time
// through the spare sector.
esp_err_t transferIn(BYTE *buff, DWORD sector, UINT count)
{
    esp_err_t err = sdmmc_read_sectors(card, buff, sector, count);
    for (UINT i = 0; err == ESP_ERR_NO_MEM && spareSector && i < count; i++) {
        esp_err_t one = sdmmc_read_sectors(card, spareSector, sector + i, 1);
        if (one != ESP_OK) return one;
        memcpy(buff + i * SECTOR, spareSector, SECTOR);
        if (i + 1 == count) err = ESP_OK;
    }
    return err;
}

esp_err_t transferOut(const BYTE *buff, DWORD sector, UINT count)
{
    esp_err_t err = sdmmc_write_sectors(card, buff, sector, count);
    for (UINT i = 0; err == ESP_ERR_NO_MEM && spareSector && i < count; i++) {
        memcpy(spareSector, buff + i * SECTOR, SECTOR);
        esp_err_t one = sdmmc_write_sectors(card, spareSector, sector + i, 1);
        if (one != ESP_OK) return one;
        if (i + 1 == count) err = ESP_OK;
    }
    return err;
}

DRESULT read(BYTE, BYTE *buff, DWORD sector, UINT count)
{
    int64_t from = esp_timer_get_time();
    esp_err_t err = faultNext.exchange(false) ? ESP_ERR_INVALID_CRC : transferIn(buff, sector, count);
    // Memory refused is no fault of the card's, and slows nothing.
    if (err != ESP_OK && err != ESP_ERR_NO_MEM) {
        errors++;
        if (slowDown()) err = transferIn(buff, sector, count);
    }
    readUs += esp_timer_get_time() - from;
    reads++;
    readSectors += count;
    if (sector < dataStart && sector + count > fatStart)
        fatSectors += std::min<uint32_t>(sector + count, dataStart) - std::max<uint32_t>(sector, fatStart);
    if (!esp_ptr_dma_capable(buff)) {
        nonDmaReads++;
        nonDmaSectors += count;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "reading %u sectors at %u: %s", (unsigned)count, (unsigned)sector, esp_err_to_name(err));
        return RES_ERROR;
    }
    return RES_OK;
}

DRESULT write(BYTE, const BYTE *buff, DWORD sector, UINT count)
{
    int64_t from = esp_timer_get_time();
    esp_err_t err = transferOut(buff, sector, count);
    if (err != ESP_OK && err != ESP_ERR_NO_MEM) {   // as in read
        errors++;
        if (slowDown()) err = transferOut(buff, sector, count);
    }
    writeUs += esp_timer_get_time() - from;
    writes++;
    writeSectors += count;
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "writing %u sectors at %u: %s", (unsigned)count, (unsigned)sector, esp_err_to_name(err));
        return RES_ERROR;
    }
    return RES_OK;
}

DRESULT ioctl(BYTE, BYTE cmd, void *buff)
{
    switch (cmd) {
    case CTRL_SYNC:
        return RES_OK;   // every write is done when it returns
    case GET_SECTOR_COUNT:
        *(DWORD *)buff = card->csd.capacity;
        return RES_OK;
    case GET_SECTOR_SIZE:
        *(WORD *)buff = card->csd.sector_size;
        return RES_OK;
    default:
        return RES_ERROR;   // no erase block size, and no trim
    }
}

const ff_diskio_impl_t layer = {init, status, read, write, ioctl};

uint16_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }
uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

// Where the FAT lies: the volume's boot sector, at the card's start or in its first
// partition, gives its reserved sectors, its tables' count and size, and a FAT16 root
// folder's entries.
void findFat()
{
    uint8_t *s = spareSector;
    if (!s) return;
    uint32_t base = 0;
    bool ok = sdmmc_read_sectors(card, s, 0, 1) == ESP_OK;
    if (ok && !(s[0] == 0xEB || s[0] == 0xE9) && s[510] == 0x55 && s[511] == 0xAA) {
        base = le32(s + 0x1C6);
        ok = sdmmc_read_sectors(card, s, base, 1) == ESP_OK;
    }
    if (ok) {
        uint32_t reserved = le16(s + 0x0E), tables = s[0x10], rootEntries = le16(s + 0x11);
        uint32_t size = le16(s + 0x16) ? le16(s + 0x16) : le32(s + 0x24);
        fatStart = base + reserved;
        dataStart = fatStart + tables * size + (rootEntries * 32 + 511) / 512;
    }
}
}

void CardDisk::attach(int drive, sdmmc_card_t *sd)
{
    card = sd;
    if (!spareSector) spareSector = (uint8_t *)heap_caps_malloc(SECTOR, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (card->real_freq_khz > SDMMC_FREQ_DEFAULT && knownSlow()) setClock(SDMMC_FREQ_DEFAULT);
    findFat();
    ff_diskio_register(drive, &layer);
    ESP_LOGI(TAG, "drive %d: the FAT at sectors %u to %u, the card at %d kHz", drive, (unsigned)fatStart,
             (unsigned)dataStart, card->real_freq_khz);
}

int CardDisk::clockKhz()
{
    return card ? card->real_freq_khz : 0;
}

void CardDisk::fault()
{
    faultNext = true;
}

void CardDisk::forgetSlow()
{
    nvs_handle_t h;
    if (nvs_open(NVS_SPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, NVS_SLOW);
        nvs_commit(h);
        nvs_close(h);
    }
}

CardDisk::Counts CardDisk::counts()
{
    Counts c;
    c.reads = reads;
    c.readSectors = readSectors;
    c.fatSectors = fatSectors;
    c.nonDmaReads = nonDmaReads;
    c.nonDmaSectors = nonDmaSectors;
    c.writes = writes;
    c.writeSectors = writeSectors;
    c.readUs = readUs;
    c.writeUs = writeUs;
    c.errors = errors;
    return c;
}

void CardDisk::reset()
{
    reads = readSectors = fatSectors = nonDmaReads = nonDmaSectors = writes = writeSectors = 0;
    readUs = writeUs = 0;
    errors = 0;
}

static CardDisk::Counts since(const CardDisk::Counts &a)
{
    CardDisk::Counts b = CardDisk::counts(), d;
    d.reads = b.reads - a.reads;
    d.readSectors = b.readSectors - a.readSectors;
    d.fatSectors = b.fatSectors - a.fatSectors;
    d.nonDmaReads = b.nonDmaReads - a.nonDmaReads;
    d.nonDmaSectors = b.nonDmaSectors - a.nonDmaSectors;
    d.writes = b.writes - a.writes;
    d.writeSectors = b.writeSectors - a.writeSectors;
    d.errors = b.errors - a.errors;
    d.readUs = b.readUs - a.readUs;
    d.writeUs = b.writeUs - a.writeUs;
    return d;
}

std::string CardDisk::describe(const Counts &c)
{
    char line[240];
    snprintf(line, sizeof line,
             "reads=%u sectors=%u fat=%u nondma=%u/%u read_ms=%lld writes=%u wsectors=%u write_ms=%lld errors=%u khz=%d",
             (unsigned)c.reads, (unsigned)c.readSectors, (unsigned)c.fatSectors, (unsigned)c.nonDmaReads,
             (unsigned)c.nonDmaSectors, (long long)(c.readUs / 1000), (unsigned)c.writes, (unsigned)c.writeSectors,
             (long long)(c.writeUs / 1000), (unsigned)c.errors, CardDisk::clockKhz());
    return line;
}

// One timed step of the bench: its time and the card's traffic during it, per operation.
static void report(const std::function<void(const std::string &)> &print, const char *what, int n, int64_t from,
                   const CardDisk::Counts &before)
{
    CardDisk::Counts d = since(before);
    char line[240];
    int64_t us = esp_timer_get_time() - from;
    snprintf(line, sizeof line, "card bench: %s: %d in %lld ms, %.1f ms each, %.1f reads and %.1f sectors each (fat %.1f); %s",
             what, n, (long long)(us / 1000), n ? us / 1000.0 / n : 0.0, n ? (double)d.reads / n : 0.0,
             n ? (double)d.readSectors / n : 0.0, n ? (double)d.fatSectors / n : 0.0, CardDisk::describe(d).c_str());
    print(line);
}

void CardDisk::bench(const std::string &folder, const std::vector<std::string> &files,
                     const std::function<void(const std::string &)> &print)
{
    std::string dir = "/sdcard" + folder;
    // The folder's names, listed as a host's ls lists them.
    Counts before = counts();
    int64_t from = esp_timer_get_time();
    std::vector<std::string> names;
    if (DIR *d = opendir(dir.c_str())) {
        while (struct dirent *e = readdir(d)) names.push_back(e->d_name);
        closedir(d);
    }
    report(print, ("list " + folder).c_str(), (int)names.size(), from, before);
    // Then a stat and an open of names spread across it, as ls -l and a host's walks do.
    std::vector<std::string> sample;
    size_t step = std::max<size_t>(1, names.size() / 32);
    for (size_t i = 0; i < names.size(); i += step) sample.push_back(dir + "/" + names[i]);
    before = counts();
    from = esp_timer_get_time();
    for (const std::string &p : sample) {
        struct stat st;
        stat(p.c_str(), &st);
    }
    report(print, "stat", (int)sample.size(), from, before);
    before = counts();
    from = esp_timer_get_time();
    for (const std::string &p : sample) {
        int fd = open(p.c_str(), O_RDONLY);
        if (fd >= 0) close(fd);
    }
    report(print, "open", (int)sample.size(), from, before);
    // Every name's stat through the layer (its folder cache) against FatFS's own, below it.
    int differ = 0, checked = 0;
    for (const std::string &name : names) {
        struct stat a, b;
        int ra = stat((dir + "/" + name).c_str(), &a), rb = stat(("/fat" + folder + "/" + name).c_str(), &b);
        checked++;
        if (ra != rb || (ra == 0 && (a.st_size != b.st_size || a.st_mode != b.st_mode || a.st_mtime != b.st_mtime))) {
            if (differ++ < 5) print("card bench: differs: " + name);
        }
    }
    print("card bench: stat checked against FatFS: " + std::to_string(checked) + " names, " +
          std::to_string(differ) + " differ");

    // A large file: reads walking backward from its end, as a ZIP's central directory and
    // members are read, and a font's tables; then a stretch read through from the start.
    char *buffer = (char *)malloc(16384);   // where a reader's buffer is: in PSRAM
    for (const std::string &name : files) {
        std::string path = "/sdcard" + name;
        int fd = open(path.c_str(), O_RDONLY);
        struct stat st;
        if (fd < 0 || fstat(fd, &st) != 0 || !buffer) {
            print("card bench: " + name + ": " + strerror(errno));
            if (fd >= 0) close(fd);
            continue;
        }
        print("card bench: " + name + ": " + std::to_string((long long)st.st_size) + " bytes");
        const int seeks = 16;
        before = counts();
        from = esp_timer_get_time();
        for (int i = seeks; i-- > 0;) {
            off_t at = (off_t)((st.st_size - 1024) * (int64_t)i / seeks);
            lseek(fd, at, SEEK_SET);
            ::read(fd, buffer, 1024);
        }
        report(print, "backward seek and 1 KB read", seeks, from, before);
        size_t span = (size_t)std::min<off_t>(st.st_size, 2 << 20);
        lseek(fd, 0, SEEK_SET);
        before = counts();
        from = esp_timer_get_time();
        size_t got = 0;
        while (got < span) {
            ssize_t n = ::read(fd, buffer, std::min<size_t>(16384, span - got));
            if (n <= 0) break;
            got += n;
        }
        report(print, ("sequential 16 KB reads, " + std::to_string(got / 1024) + " KB").c_str(),
               (int)((got + 16383) / 16384), from, before);
        close(fd);
    }
    free(buffer);
}
