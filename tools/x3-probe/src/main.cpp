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
#include <string>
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
    for (int64_t shown = 0;;) {
        int a1 = 0, a2 = 0;
        adc_oneshot_read(adc, ADC_CHANNEL_1, &a1);
        adc_oneshot_read(adc, ADC_CHANNEL_2, &a2);
        int power = gpio_get_level(POWER_BUTTON);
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
