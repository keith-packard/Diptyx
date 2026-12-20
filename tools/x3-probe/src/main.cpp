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

// The Xteink X3's bring-up probe: what the board is, read without writing anything but the
// console. It reports the chip and its flash's partitions, the panel controller (its
// version and status registers, read back over the panel's one data line), the I2C bus
// (the BQ27220 fuel gauge, the DS3231 clock, the QMI8658 motion sensor), the SD card over
// SPI (mounted, nothing written: its folder and how fast a file reads), and free memory before
// and after Wi-Fi starts. Then it prints the buttons' ladder voltages and the power
// button as they change, until reset.
//
// Pins, from the board as the community has traced it (FreeInk SDK's X3 profile):
// panel SCLK 8, SDA 10, CS 21, DC 4, RST 5, BUSY 6; card MISO 7, CS 12 on the panel's
// SCLK and SDA, its power switched by GPIO13 (high on); I2C SDA 20, SCL 0; button ladders
// on ADC GPIO1 and GPIO2; power button GPIO3 (low pressed).

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <functional>
#include <initializer_list>
#include <string>
#include <vector>
#include <dirent.h>
#include <sys/stat.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_chip_info.h"
#include "esp_event.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_partition.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace {

const gpio_num_t PANEL_SCLK = GPIO_NUM_8, PANEL_SDA = GPIO_NUM_10, PANEL_CS = GPIO_NUM_21, PANEL_DC = GPIO_NUM_4,
                 PANEL_RST = GPIO_NUM_5, PANEL_BUSY = GPIO_NUM_6;
const gpio_num_t CARD_MISO = GPIO_NUM_7, CARD_CS = GPIO_NUM_12, CARD_POWER = GPIO_NUM_13;
const gpio_num_t I2C_SDA = GPIO_NUM_20, I2C_SCL = GPIO_NUM_0;
const gpio_num_t POWER_BUTTON = GPIO_NUM_3;

void heap(const char *when)
{
    printf("heap %s: free %u, largest block %u, least ever free %u\n", when,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT));
}

void chip()
{
    esp_chip_info_t info;
    esp_chip_info(&info);
    uint32_t size = 0;
    esp_flash_get_size(nullptr, &size);
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    printf("chip: model %d, revision %d.%d, %d core(s), flash %u MB, MAC %02x:%02x:%02x:%02x:%02x:%02x\n", info.model,
           info.revision / 100, info.revision % 100, info.cores, (unsigned)(size >> 20), mac[0], mac[1], mac[2], mac[3],
           mac[4], mac[5]);
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, nullptr);
    for (; it; it = esp_partition_next(it)) {
        const esp_partition_t *p = esp_partition_get(it);
        printf("partition: %-10s type %d subtype %#04x at %#08x, %u KB\n", p->label, p->type, p->subtype,
               (unsigned)p->address, (unsigned)(p->size / 1024));
    }
    esp_partition_iterator_release(it);
}

// The panel controller's registers, read over its single data line: a command clocked out
// with DC low, then the line released and the controller's answer clocked in with DC high.
// A UC81xx answers VER (0x70) and FLG (0x71); a line no one drives reads the same byte
// throughout.
void panelOutput(gpio_num_t pin, int level)
{
    gpio_set_direction(pin, GPIO_MODE_OUTPUT);
    gpio_set_level(pin, level);
}

void panelClockOut(uint8_t b)
{
    for (int i = 0; i < 8; i++, b <<= 1) {
        gpio_set_level(PANEL_SDA, b & 0x80 ? 1 : 0);
        esp_rom_delay_us(1);
        gpio_set_level(PANEL_SCLK, 1);
        esp_rom_delay_us(1);
        gpio_set_level(PANEL_SCLK, 0);
    }
}

uint8_t panelClockIn()
{
    uint8_t b = 0;
    for (int i = 0; i < 8; i++) {
        esp_rom_delay_us(1);
        b = (uint8_t)((b << 1) | gpio_get_level(PANEL_SDA));
        gpio_set_level(PANEL_SCLK, 1);
        esp_rom_delay_us(1);
        gpio_set_level(PANEL_SCLK, 0);
    }
    return b;
}

void panelRead(uint8_t command, uint8_t *out, int length)
{
    panelOutput(PANEL_SDA, 0);
    gpio_set_level(PANEL_DC, 0);
    gpio_set_level(PANEL_CS, 0);
    esp_rom_delay_us(1);
    panelClockOut(command);
    gpio_set_level(PANEL_DC, 1);
    gpio_set_direction(PANEL_SDA, GPIO_MODE_INPUT);
    gpio_set_pull_mode(PANEL_SDA, GPIO_PULLUP_ONLY);
    esp_rom_delay_us(1);
    for (int i = 0; i < length; i++) out[i] = panelClockIn();
    gpio_set_level(PANEL_CS, 1);
    panelOutput(PANEL_SDA, 0);
}

void panel()
{
    panelOutput(PANEL_CS, 1);
    panelOutput(PANEL_SCLK, 0);
    panelOutput(PANEL_DC, 0);
    panelOutput(PANEL_SDA, 0);
    gpio_set_direction(PANEL_BUSY, GPIO_MODE_INPUT);
    panelOutput(PANEL_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(PANEL_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(PANEL_RST, 1);
    int64_t from = esp_timer_get_time();
    while (gpio_get_level(PANEL_BUSY) == 0 && esp_timer_get_time() - from < 500000) vTaskDelay(1);
    printf("panel: busy %s %lld ms after reset\n", gpio_get_level(PANEL_BUSY) ? "released" : "still low",
           (long long)((esp_timer_get_time() - from) / 1000));
    uint8_t ver[7], flg[1];
    panelRead(0x70, ver, sizeof ver);
    panelRead(0x71, flg, sizeof flg);
    printf("panel: VER (0x70) %02x %02x %02x %02x %02x %02x %02x, FLG (0x71) %02x\n", ver[0], ver[1], ver[2], ver[3],
           ver[4], ver[5], ver[6], flg[0]);
    bool same = true;
    for (int i = 1; i < (int)sizeof ver; i++) same &= ver[i] == ver[0];
    printf("panel: %s\n", same ? "no answer to VER: the line floats (a UC8253 is said not to answer)"
                               : "a UC81xx answered VER (the X3's later UC8279d does)");
    // Back to rest for the card, which shares SCLK and SDA.
    panelOutput(PANEL_CS, 1);
}

i2c_master_bus_handle_t bus;

bool i2cRead(uint8_t address, uint8_t reg, uint8_t *out, size_t length)
{
    i2c_device_config_t config = {};
    config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    config.device_address = address;
    config.scl_speed_hz = 100000;
    i2c_master_dev_handle_t dev;
    if (i2c_master_bus_add_device(bus, &config, &dev) != ESP_OK) return false;
    esp_err_t e = i2c_master_transmit_receive(dev, &reg, 1, out, length, 100);
    i2c_master_bus_rm_device(dev);
    return e == ESP_OK;
}

int word(uint8_t address, uint8_t reg)
{
    uint8_t b[2];
    if (!i2cRead(address, reg, b, 2)) return INT32_MIN;
    return (int16_t)(b[0] | b[1] << 8);
}

int bcd(uint8_t b) { return (b >> 4) * 10 + (b & 15); }

void i2c()
{
    i2c_master_bus_config_t config = {};
    config.i2c_port = I2C_NUM_0;
    config.sda_io_num = I2C_SDA;
    config.scl_io_num = I2C_SCL;
    config.clk_source = I2C_CLK_SRC_DEFAULT;
    config.glitch_ignore_cnt = 7;
    config.flags.enable_internal_pullup = true;
    if (i2c_new_master_bus(&config, &bus) != ESP_OK) {
        printf("i2c: no bus\n");
        return;
    }
    printf("i2c: answering:");
    for (int a = 0x08; a < 0x78; a++)
        if (i2c_master_probe(bus, a, 50) == ESP_OK) printf(" %#04x", a);
    printf("\n");
    // The BQ27220's standard commands: temperature (0.1 K), voltage (mV), current (mA,
    // negative discharging), remaining and full capacity (mAh), state of charge (%).
    int t = word(0x55, 0x06), v = word(0x55, 0x08), i = word(0x55, 0x0c), rem = word(0x55, 0x10),
        full = word(0x55, 0x12), soc = word(0x55, 0x2c);
    if (v != INT32_MIN)
        printf("gauge: %d mV, %d mA, %d%% (%d of %d mAh), %.1f C\n", v, i, soc, rem, full, t / 10.0 - 273.15);
    else
        printf("gauge: no answer at 0x55\n");
    uint8_t clock[7];
    if (i2cRead(0x68, 0x00, clock, 7))
        printf("clock: 20%02d-%02d-%02d %02d:%02d:%02d\n", bcd(clock[6]), bcd(clock[5] & 0x1f), bcd(clock[4]),
               bcd(clock[2] & 0x3f), bcd(clock[1]), bcd(clock[0] & 0x7f));
    else
        printf("clock: no answer at 0x68\n");
    uint8_t who;
    if (i2cRead(0x6b, 0x00, &who, 1)) printf("motion: WHO_AM_I %#04x (a QMI8658 says 0x05)\n", who);
    else printf("motion: no answer at 0x6b\n");
}

void card()
{
    gpio_set_direction(CARD_POWER, GPIO_MODE_OUTPUT);
    gpio_set_level(CARD_POWER, 1);
    vTaskDelay(pdMS_TO_TICKS(50));
    spi_bus_config_t buscfg = {};
    buscfg.mosi_io_num = PANEL_SDA;
    buscfg.miso_io_num = CARD_MISO;
    buscfg.sclk_io_num = PANEL_SCLK;
    buscfg.quadwp_io_num = -1;
    buscfg.quadhd_io_num = -1;
    buscfg.max_transfer_sz = 4096;
    if (spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO) != ESP_OK) {
        printf("card: no SPI bus\n");
        return;
    }
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI2_HOST;
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs = CARD_CS;
    slot.host_id = SPI2_HOST;
    esp_vfs_fat_mount_config_t mount = {};
    mount.format_if_mount_failed = false;
    mount.max_files = 2;
    mount.allocation_unit_size = 16 * 1024;
    sdmmc_card_t *card = nullptr;
    int64_t from = esp_timer_get_time();
    esp_err_t e = esp_vfs_fat_sdspi_mount("/sd", &host, &slot, &mount, &card);
    if (e != ESP_OK) {
        printf("card: mount failed: %s\n", esp_err_to_name(e));
        return;
    }
    printf("card: mounted in %lld ms: %s, %llu MB, %u kHz\n", (long long)((esp_timer_get_time() - from) / 1000),
           card->cid.name, (unsigned long long)card->csd.capacity * card->csd.sector_size / (1024 * 1024),
           (unsigned)card->max_freq_khz);
    heap("with the card mounted");
    DIR *dir = opendir("/sd");
    std::string largest;
    long largestSize = 0;
    int n = 0;
    for (struct dirent *d; dir && (d = readdir(dir)); n++) {
        std::string path = std::string("/sd/") + d->d_name;
        struct stat st;
        bool file = stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
        if (n < 20) printf("card: %s%s\n", d->d_name, file ? "" : "/");
        if (file && st.st_size > largestSize) { largestSize = st.st_size; largest = path; }
    }
    if (dir) closedir(dir);
    printf("card: %d entries at the top\n", n);
    if (!largest.empty()) {
        FILE *f = fopen(largest.c_str(), "rb");
        static char buffer[4096];
        long total = 0;
        from = esp_timer_get_time();
        while (f && total < 1024 * 1024) {
            size_t got = fread(buffer, 1, sizeof buffer, f);
            if (!got) break;
            total += got;
        }
        int64_t us = esp_timer_get_time() - from;
        if (f) fclose(f);
        printf("card: read %ld KB of %s in %lld ms, %.0f KB/s\n", total / 1024, largest.c_str(), (long long)(us / 1000),
               us ? total / 1024.0 * 1e6 / us : 0.0);
    }
    esp_vfs_fat_sdcard_unmount("/sd", card);
    spi_bus_free(SPI2_HOST);
}

// The panel's first page: a test pattern in black and white, one full update, through the
// UC8279d with waveform tables of our own. The controller holds nothing (its MTP is blank),
// so everything is sent: its window (the panel is 792x528 of the controller's 800x600), the
// drive voltages, and the tables. The power-on settings are those the community found the
// X3's own firmware sending (FreeInk SDK, Uc8279X3Luts.h); the tables are ours. Unlike the
// UC8179's, a UC8279d table is groups of seven bytes, [1, A, B, C, D, 1, 1] as the X3's
// firmware writes them (read from the community's tables), each phase one byte: its level
// in the top two bits (00 ground, 01 toward black, 10 toward white) and its frames, up to
// 63, in the rest.
const int PANEL_W = 792, PANEL_H = 528, ROW_BYTES = PANEL_W / 8;
spi_device_handle_t panelSpi;
uint8_t page[ROW_BYTES * PANEL_H], old[ROW_BYTES * PANEL_H];
std::function<void()> drawPage[2];
void panelUpdate(const char *what);

void panelCommand(uint8_t command, const uint8_t *data = nullptr, size_t length = 0)
{
    spi_transaction_t t = {};
    gpio_set_level(PANEL_DC, 0);
    gpio_set_level(PANEL_CS, 0);
    t.length = 8;
    t.tx_buffer = &command;
    spi_device_polling_transmit(panelSpi, &t);
    gpio_set_level(PANEL_DC, 1);
    for (size_t at = 0; at < length; ) {
        size_t n = std::min<size_t>(length - at, 4000);
        spi_transaction_t d = {};
        d.length = n * 8;
        d.tx_buffer = data + at;
        spi_device_polling_transmit(panelSpi, &d);
        at += n;
    }
    gpio_set_level(PANEL_CS, 1);
}

void panelCommand(uint8_t command, std::initializer_list<uint8_t> data)
{
    std::vector<uint8_t> bytes(data);
    panelCommand(command, bytes.data(), bytes.size());
}

int64_t panelWait(const char *what)
{
    int64_t from = esp_timer_get_time();
    vTaskDelay(1);
    while (gpio_get_level(PANEL_BUSY) == 0 && esp_timer_get_time() - from < 10000000) vTaskDelay(1);
    int64_t us = esp_timer_get_time() - from;
    printf("panel: %s: %lld ms%s\n", what, (long long)(us / 1000), gpio_get_level(PANEL_BUSY) ? "" : " (still busy)");
    return us;
}

// One table: a group of four phases, the rest of the table empty.
enum { GROUND = 0x00, BLACK = 0x40, WHITE = 0x80 };
void panelTable(uint8_t reg, uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
    uint8_t table[42] = {1, a, b, c, d, 1, 1};
    panelCommand(reg, table, sizeof table);
}

void panelShow()
{
    spi_bus_config_t buscfg = {};
    buscfg.mosi_io_num = PANEL_SDA;
    buscfg.miso_io_num = -1;
    buscfg.sclk_io_num = PANEL_SCLK;
    buscfg.quadwp_io_num = -1;
    buscfg.quadhd_io_num = -1;
    buscfg.max_transfer_sz = 4096;
    if (spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO) != ESP_OK) {
        printf("panel: no SPI bus\n");
        return;
    }
    spi_device_interface_config_t dev = {};
    dev.clock_speed_hz = 16 * 1000 * 1000;
    dev.mode = 0;
    dev.spics_io_num = -1;   // CS by hand, around a command and its data
    dev.queue_size = 1;
    spi_bus_add_device(SPI2_HOST, &dev, &panelSpi);
    panelOutput(PANEL_CS, 1);
    panelOutput(PANEL_DC, 1);
    gpio_set_direction(PANEL_BUSY, GPIO_MODE_INPUT);
    // Reset, then the power-on settings.
    gpio_set_level(PANEL_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(PANEL_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
    panelWait("reset");
    panelCommand(0x00, {0x3F, 0x4A});                     // PSR: tables from the registers
    panelCommand(0x91);                                   // partial mode in
    panelCommand(0x90, {0x00, 0x00, 0x03, 0x17, 0x00, 0x00, 0x02, 0x0F, 0x01});   // window 792x528
    panelCommand(0x03, {0x20});                           // power off sequence
    panelCommand(0x01, {0x43, 0x00, 0x78, 0x78, 0x17});   // drive voltages
    panelCommand(0x82, {0x24});                           // VCOM
    panelCommand(0x06, {0x25, 0x25, 0x3C});               // booster
    panelCommand(0x30, {0x0F});                           // frame rate
    panelCommand(0xE1, {0x02});                           // gate scan
    panelCommand(0x50, {0x97});                           // VCOM and data interval, first refresh
    // The pages in portrait, as the X3 is held (528 wide, 792 tall, its buttons below): the
    // controller's rows run across the screen, top to bottom, so the screen's column c and
    // row r are bit r of the controller's row c. A 1 bit is white.
    const int SW = PANEL_H, SH = PANEL_W;   // the screen, portrait
    auto ink = [](int c, int r) {
        if (c >= 0 && c < PANEL_H && r >= 0 && r < PANEL_W) page[c * ROW_BYTES + r / 8] &= ~(0x80 >> (r & 7));
    };
    auto box = [=](int c0, int r0, int c1, int r1) {
        for (int r = r0; r < r1; r++)
            for (int c = c0; c < c1; c++) ink(c, r);
    };
    auto first = [=] {
        memset(page, 0xFF, sizeof page);
        box(0, 0, SW, 4); box(0, SH - 4, SW, SH); box(0, 0, 4, SH); box(SW - 4, 0, SW, SH);
        box(20, 20, 120, 120);                                   // a square, upper left
        for (int t = 0; t < 500; t++)                            // a diagonal down to the right
            for (int k = 0; k < 3; k++) ink(20 + t * (SW - 60) / 500 + k, 150 + t);
        for (int r = 680; r < 760; r++)                          // a single-pixel checkerboard
            for (int c = 30; c < 230; c++)
                if ((c + r) & 1) ink(c, r);
        for (int band = 0; band < 3; band++)                     // stripes 1, 2, 4 pixels apart
            for (int r = 680; r < 760; r++)
                for (int c = 270 + band * 80; c < 340 + band * 80; c++)
                    if ((r >> band) & 1) ink(c, r);
    };
    auto second = [=] {
        memset(page, 0xFF, sizeof page);
        box(0, 0, SW, 4); box(0, SH - 4, SW, SH); box(0, 0, 4, SH); box(SW - 4, 0, SW, SH);
        box(SW - 120, 20, SW - 20, 120);                         // the square, now upper right
        for (int line = 0; line < 24; line++)                    // bars like lines of text
            for (int word = 0, c = 30; c < SW - 60; word++) {
                int w = 20 + (line * 7 + word * 13) % 50;
                box(c, 160 + line * 22, std::min(c + w, SW - 30), 160 + line * 22 + 9);
                c += w + 8;
            }
        for (int r = 700; r < 770; r++)                          // the checkerboard and stripes,
            for (int c = 30; c < 230; c++)                       // for a close look
                if ((c + r) & 1) ink(c, r);
        for (int band = 0; band < 3; band++)
            for (int r = 700; r < 770; r++)
                for (int c = 270 + band * 80; c < 340 + band * 80; c++)
                    if ((r >> band) & 1) ink(c, r);
    };
    drawPage[0] = first;
    drawPage[1] = second;
    first();
    // A full update: every pixel to black, to white, then to its own level, frames at a time.
    const uint8_t F = 20;
    panelTable(0x20, GROUND | F, GROUND | F, GROUND | F, 0);   // VCOM at ground
    panelTable(0x21, BLACK | F, WHITE | F, GROUND | F, 0);     // white to white: black, white
    panelTable(0x22, BLACK | F, WHITE | F, GROUND | F, 0);     // black to white
    panelTable(0x23, BLACK | F, WHITE | F, BLACK | F, 0);      // white to black: black, white, black
    panelTable(0x24, BLACK | F, WHITE | F, BLACK | F, 0);      // black to black
    // The same page as old and new data, so each pixel takes the table of its own level.
    panelCommand(0x10, page, sizeof page);
    panelCommand(0x13, page, sizeof page);
    panelCommand(0x04);
    panelWait("power on");
    panelCommand(0x12);
    panelWait("full update");
    panelCommand(0x02);
    panelWait("power off");
    panelCommand(0x50, {0xD7});                                  // later refreshes
    // The frame clock: a 40-frame update at each PLL setting, every table at ground so nothing
    // is driven, its time giving the frame's length.
    memcpy(old, page, sizeof page);
    for (int i = 0; i < 5; i++) panelTable(0x20 + i, GROUND | 40, 0, 0, 0);
    static const uint8_t plls[] = {0x0F, 0x18};
    for (uint8_t pll : plls) {
        panelCommand(0x30, {pll});
        char what[40];
        snprintf(what, sizeof what, "PLL 0x%02x, 40 frames", pll);
        panelUpdate(what);
    }
    panelCommand(0x30, {0x0F});
}

// A page turn to the other page: the old page and the new, and only the pixels that change
// driven, each straight to its new level for the given frames (as a draft is on the
// Diptyx), white and black at once.
int shownPage = 0;

// A number in seven-segment digits 40 wide and 80 tall, or half that at size 2, its top left
// at screen column c and row r (portrait, as the pages are drawn).
void drawNumber(int c, int r, int n, int size = 1)
{
    auto box = [](int c0, int r0, int c1, int r1) {
        for (int y = r0; y < r1; y++)
            for (int x = c0; x < c1; x++)
                if (x >= 0 && x < PANEL_H && y >= 0 && y < PANEL_W) page[x * ROW_BYTES + y / 8] &= ~(0x80 >> (y & 7));
    };
    // Segments a to g, as bits 0 to 6.
    static const uint8_t digits[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};
    char text[8];
    snprintf(text, sizeof text, "%d", n);
    for (const char *p = text; *p; p++, c += 56 / size) {
        uint8_t s = digits[*p - '0'];
        const int w = 40 / size, h = 80 / size, t = 8 / size;
        if (s & 0x01) box(c, r, c + w, r + t);                              // a, top
        if (s & 0x02) box(c + w - t, r, c + w, r + h / 2);                  // b, upper right
        if (s & 0x04) box(c + w - t, r + h / 2, c + w, r + h);              // c, lower right
        if (s & 0x08) box(c, r + h - t, c + w, r + h);                      // d, bottom
        if (s & 0x10) box(c, r + h / 2, c + t, r + h);                      // e, lower left
        if (s & 0x20) box(c, r, c + t, r + h / 2);                          // f, upper left
        if (s & 0x40) box(c, r + h / 2 - t / 2, c + w, r + h / 2 + t / 2);  // g, middle
    }
}

// Sends the old and new planes and runs one update with the tables loaded.
void panelUpdate(const char *what)
{
    panelCommand(0x10, old, sizeof old);
    panelCommand(0x13, page, sizeof page);
    panelCommand(0x04);
    panelWait("power on");
    panelCommand(0x12);
    panelWait(what);
    panelCommand(0x02);
    panelWait("power off");
}

// A full update's tables: every pixel to black, to white, then to its own level, F frames each.
void fullTables(uint8_t F)
{
    panelTable(0x20, GROUND | F, GROUND | F, GROUND | F, 0);
    panelTable(0x21, BLACK | F, WHITE | F, GROUND | F, 0);
    panelTable(0x22, BLACK | F, WHITE | F, GROUND | F, 0);
    panelTable(0x23, BLACK | F, WHITE | F, BLACK | F, 0);
    panelTable(0x24, BLACK | F, WHITE | F, BLACK | F, 0);
}

void ink(int c, int r)
{
    if (c >= 0 && c < PANEL_H && r >= 0 && r < PANEL_W) page[c * ROW_BYTES + r / 8] &= ~(0x80 >> (r & 7));
}

// Steps 1 to 4: a full update to the other page at 20, 15, 10, or 6 frames a phase, the step
// painted at the top. Step 5: from a clean white page, 16 bands, each driven toward black for
// as many frames as its label, built up in updates of 1, 2, 4, and 8 frames. Step 6: four
// bands at 0, 3, 6, and 10 frames in one update, a table for each.
void panelTurn(int step)
{
    char what[48];
    memcpy(old, page, sizeof page);
    if (step <= 4) {
        static const uint8_t frames[] = {20, 15, 10, 6};
        shownPage ^= 1;
        drawPage[shownPage]();
        drawNumber(PANEL_H / 2 - 20, 30, step);
        fullTables(frames[step - 1]);
        snprintf(what, sizeof what, "full update, %d frames a phase", frames[step - 1]);
        panelUpdate(what);
        return;
    }
    // Both gray steps begin from a clean white page.
    memset(page, 0xFF, sizeof page);
    fullTables(20);
    panelUpdate("full update to white");
    const int BAND = 46, TOP = 30, LEFT = 80, RIGHT = PANEL_H - 20;
    auto band = [&](int i, int frames) {   // its label, inked by the tables for black
        drawNumber(10, TOP + i * BAND + 10, frames, 2);
    };
    if (step == 5) {
        const int RAMP_STEP = 4;   // frames between bands
        // The labels first, at full black, then the bands, a bit of their count an update.
        memcpy(old, page, sizeof page);
        for (int i = 0; i < 16; i++) band(i, RAMP_STEP * i);
        panelTable(0x20, GROUND | 10, 0, 0, 0);
        panelTable(0x21, GROUND | 10, 0, 0, 0);
        panelTable(0x22, GROUND | 10, 0, 0, 0);
        panelTable(0x23, BLACK | 10, 0, 0, 0);
        panelTable(0x24, GROUND | 10, 0, 0, 0);
        panelUpdate("labels");
        static uint8_t labels[ROW_BYTES * PANEL_H];
        memcpy(labels, page, sizeof page);
        // The ramp at the fastest frame clock (7.7 ms a frame, against 11.7 ms at 0x0F).
        panelCommand(0x30, {0x18});
        // Each band takes one continuous drive from white, as text will: three bands an update,
        // one in each of the tables the old and new planes' bits choose (black-white,
        // white-black, black-black), padded at ground to the longest. White-white, everything
        // else, stays at ground; the labels are in neither plane.
        for (int u = 0; u < 5; u++) {
            memset(old, 0xFF, sizeof old);
            memset(page, 0xFF, sizeof page);
            uint8_t f[3];
            for (int k = 0; k < 3; k++) {
                const int i = 3 * u + k + 1;
                f[k] = (uint8_t)(RAMP_STEP * i);
                const bool oldBlack = k != 1, newBlack = k != 0;
                for (int r = TOP + i * BAND; r < TOP + i * BAND + BAND - 6; r++)
                    for (int c = LEFT; c < RIGHT; c++) {
                        if (oldBlack) old[c * ROW_BYTES + r / 8] &= ~(0x80 >> (r & 7));
                        if (newBlack) ink(c, r);
                    }
            }
            const uint8_t longest = f[2];
            panelTable(0x20, GROUND | longest, 0, 0, 0);
            panelTable(0x21, GROUND | longest, 0, 0, 0);
            panelTable(0x22, BLACK | f[0], GROUND | (longest - f[0]), 0, 0);
            panelTable(0x23, BLACK | f[1], GROUND | (longest - f[1]), 0, 0);
            panelTable(0x24, BLACK | longest, 0, 0, 0);
            snprintf(what, sizeof what, "ramp, %d, %d, %d frames", f[0], f[1], f[2]);
            panelUpdate(what);
        }
        panelCommand(0x30, {0x0F});
        // What the screen now holds, as near as one bit can say: the labels.
        memcpy(page, labels, sizeof page);
        return;
    }
    // Step 6: the four tables pick the four grays by the old and new planes' bits:
    // white-white 0 frames, black-white 3, white-black 6, black-black 10.
    static const int levels[4] = {0, 3, 6, 10};
    memset(old, 0xFF, sizeof old);
    memset(page, 0xFF, sizeof page);
    for (int i = 0; i < 4; i++) {
        const bool oldBlack = i == 1 || i == 3, newBlack = i >= 2;
        for (int r = TOP + i * 4 * BAND; r < TOP + i * 4 * BAND + 3 * BAND; r++)
            for (int c = LEFT; c < RIGHT; c++) {
                if (oldBlack) old[c * ROW_BYTES + r / 8] &= ~(0x80 >> (r & 7));
                if (newBlack) ink(c, r);
            }
    }
    panelTable(0x20, GROUND | 10, 0, 0, 0);
    panelTable(0x21, GROUND | 10, 0, 0, 0);
    panelTable(0x22, BLACK | 3, GROUND | 7, 0, 0);
    panelTable(0x23, BLACK | 6, GROUND | 4, 0, 0);
    panelTable(0x24, BLACK | 10, 0, 0, 0);
    panelUpdate("four grays");
    // Then the labels, at full black, over the white margin.
    memcpy(old, page, sizeof page);
    memset(page, 0xFF, sizeof page);
    for (int i = 0; i < 4; i++) drawNumber(10, TOP + i * 4 * BAND + BAND, levels[i], 2);
    memset(old, 0xFF, sizeof old);
    panelTable(0x22, GROUND | 10, 0, 0, 0);
    panelTable(0x23, BLACK | 10, 0, 0, 0);
    panelTable(0x24, GROUND | 10, 0, 0, 0);
    panelUpdate("labels");
}

void wifi()
{
    // Wi-Fi keeps nothing in the settings partition (CONFIG_ESP_WIFI_NVS_ENABLED off), which
    // is the installed firmware's, not ours.
    heap("before Wi-Fi");
    esp_netif_init();
    esp_event_loop_create_default();
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&config) != ESP_OK) {
        printf("wifi: init failed\n");
        return;
    }
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_start();
    vTaskDelay(pdMS_TO_TICKS(500));
    heap("with Wi-Fi started (station, not connected)");
    esp_wifi_stop();
    esp_wifi_deinit();
    heap("after Wi-Fi stopped");
}

}

extern "C" void app_main()
{
    vTaskDelay(pdMS_TO_TICKS(2000));   // time for the host to open the console
    printf("\nx3-probe: start\n");
    heap("at start");
    chip();
    panel();
    i2c();
    card();
    wifi();
    panelShow();
    printf("x3-probe: done; buttons follow (press each in turn)\n");

    adc_oneshot_unit_handle_t adc;
    adc_oneshot_unit_init_cfg_t unit = {};
    unit.unit_id = ADC_UNIT_1;
    adc_oneshot_new_unit(&unit, &adc);
    adc_oneshot_chan_cfg_t channel = {};
    channel.atten = ADC_ATTEN_DB_12;
    channel.bitwidth = ADC_BITWIDTH_DEFAULT;
    adc_oneshot_config_channel(adc, ADC_CHANNEL_1, &channel);   // GPIO1
    adc_oneshot_config_channel(adc, ADC_CHANNEL_2, &channel);   // GPIO2
    gpio_set_direction(POWER_BUTTON, GPIO_MODE_INPUT);
    gpio_set_pull_mode(POWER_BUTTON, GPIO_PULLUP_ONLY);
    int last1 = -1000, last2 = -1000, lastPower = -1;
    // Bottom far right turns with the next frame count, bottom far left repeats the last.
    int step = -1;
    bool held = false;
    for (int64_t shown = 0;;) {
        int a1 = 0, a2 = 0;
        adc_oneshot_read(adc, ADC_CHANNEL_1, &a1);
        adc_oneshot_read(adc, ADC_CHANNEL_2, &a2);
        int power = gpio_get_level(POWER_BUTTON);
        // A press is taken from two like readings 20 ms apart, as the ladder passes through
        // other buttons' ranges on its way down.
        int a1b = 0;
        vTaskDelay(pdMS_TO_TICKS(20));
        adc_oneshot_read(adc, ADC_CHANNEL_1, &a1b);
        bool next = a1 < 749 && a1b < 749;
        bool again = a1 > 3312 && a1 < 3812 && a1b > 3312 && a1b < 3812;
        if ((next || again) && !held) {
            if (next || step < 0) step = (step + 1) % 6;
            panelTurn(step + 1);
        }
        held = a1 < 3812;
        int64_t now = esp_timer_get_time();
        if (abs(a1 - last1) > 100 || abs(a2 - last2) > 100 || power != lastPower || now - shown > 10000000) {
            printf("buttons: GPIO1 %4d, GPIO2 %4d, power %s\n", a1, a2, power ? "up" : "down");
            last1 = a1;
            last2 = a2;
            lastPower = power;
            shown = now;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
