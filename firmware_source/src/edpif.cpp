/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 * Copyright © 2024-2026 Martijn den Hoed
 * Copyright (C) 2017 Waveshare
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

// Began from Waveshare's Arduino driver for this panel (github.com/waveshareteam/e-Paper,
// Arduino/epd5in83b_V2/epdif.cpp), whose interface to the panel's pins and SPI it keeps.

#include "epdif.h"
#include "frame.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "panelDecoder.h"
#include <stdio.h>
#include <string.h>
#include <algorithm>

spi_device_handle_t EpdIf::spi_handle;
bool EpdIf::SPIactive = false;
bool EpdIf::panelsOff = false;
std::vector<uint8_t> *EpdIf::job = nullptr;
TaskHandle_t EpdIf::displayTask = nullptr;
void (*EpdIf::waitHook)(gpio_num_t, gpio_num_t, int) = nullptr;
bool (*EpdIf::skipHook)() = nullptr;
volatile uint8_t EpdIf::skipped = 0;

// A recorded job is a list of operations, each an opcode and its arguments.
enum : uint8_t { OP_WRITE, OP_BYTE, OP_BLOCK, OP_DELAY, OP_WAIT, OP_INIT, OP_SHUTDOWN, OP_SKIPPABLE };

bool EpdIf::recording()
{
    return job && xTaskGetCurrentTaskHandle() != displayTask;
}

static void put32(std::vector<uint8_t> &ops, uint32_t v)
{
    for (int i = 0; i < 4; i++) ops.push_back(v >> (8 * i));
}

static uint32_t get32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

EpdIf::EpdIf() {}

EpdIf::~EpdIf() {}

void EpdIf::DigitalWrite(gpio_num_t pin, int value) {
    if (recording()) { job->insert(job->end(), {OP_WRITE, (uint8_t)pin, (uint8_t)value}); return; }
    gpio_set_level(pin, value);
}

int EpdIf::DigitalRead(gpio_num_t pin) {
    if (panelsOff) return 1; // the busy pins read as idle
    return gpio_get_level(pin);
}

void EpdIf::DelayMs(unsigned int delaytime) {
    if (recording()) { job->push_back(OP_DELAY); put32(*job, delaytime); return; }
    vTaskDelay(delaytime / portTICK_PERIOD_MS);
}

void EpdIf::SpiTransfer(uint8_t data,gpio_num_t cs_pin) {
    if (recording()) { job->insert(job->end(), {OP_BYTE, (uint8_t)cs_pin, data}); return; }
    if (panelsOff) return;
    spi_transaction_t t = {};
    t.length = 8;
    t.tx_buffer = &data;
    gpio_set_level(cs_pin, 0);  // Manually control CS
    spi_device_transmit(spi_handle, &t);
    gpio_set_level(cs_pin, 1);
}

void EpdIf::SpiTransfer(const unsigned char *data,gpio_num_t cs_pin,int length) {
    if (recording()) {
        job->insert(job->end(), {OP_BLOCK, (uint8_t)cs_pin});
        put32(*job, length);
        job->insert(job->end(), data, data + (length + 7) / 8);
        return;
    }
    if (panelsOff) return;
    spi_transaction_t t = {};
    t.length = length;
    t.tx_buffer = data;
    gpio_set_level(cs_pin, 0);  // Manually control CS
    spi_device_transmit(spi_handle, &t);
    gpio_set_level(cs_pin, 1);
}


#if defined(DIPTYX_BOARD_X3)
// The X3's panel is a device on the bus its card shares (SPI2): the bus is brought up by
// whichever comes first and stays up, and the panel's device is added and removed alone.
int EpdIf::initSPI(void) {
    if (recording()) { job->push_back(OP_INIT); return 0; }
    if (SPIactive) return 0;
    for (gpio_num_t pin : {RST_PIN_LEFT, DC_PIN_LEFT, CS_PIN_LEFT}) {
        gpio_reset_pin(pin);
        gpio_set_direction(pin, GPIO_MODE_OUTPUT);
    }
    gpio_set_level(CS_PIN_LEFT, 1);
    gpio_reset_pin(BUSY_PIN_LEFT);
    gpio_set_direction(BUSY_PIN_LEFT, GPIO_MODE_INPUT);
    spi_bus_config_t buscfg = {};
    buscfg.mosi_io_num = PANEL_MOSI;
    buscfg.miso_io_num = PANEL_MISO;
    buscfg.sclk_io_num = PANEL_SCLK;
    buscfg.quadwp_io_num = -1;
    buscfg.quadhd_io_num = -1;
    buscfg.max_transfer_sz = 4096;
    esp_err_t ret = spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) return -1;   // already up, for the card
    // The controller's serial writes are rated to 20 MHz; the probe ran at 16.
    spi_device_interface_config_t devcfg = {};
    devcfg.clock_speed_hz = 16 * 1000 * 1000;
    devcfg.mode = 0;
    devcfg.spics_io_num = -1;
    devcfg.queue_size = 1;
    if (spi_bus_add_device(SPI2_HOST, &devcfg, &spi_handle) != ESP_OK) return -1;
    SPIactive = true;
    return 0;
}

void EpdIf::shutDownSPI()
{
    if (recording()) { job->push_back(OP_SHUTDOWN); return; }
    if (!SPIactive) return;
    if (spi_handle) spi_bus_remove_device(spi_handle);
    spi_handle = nullptr;
    SPIactive = false;
}
#else
int EpdIf::initSPI(void) {
    if (recording()) { job->push_back(OP_INIT); return 0; }
    if(!SPIactive)
    {
        esp_err_t ret;

        // Configure GPIOs
        gpio_reset_pin(RST_PIN_LEFT);
        gpio_reset_pin(DC_PIN_LEFT);
        gpio_reset_pin(CS_PIN_LEFT);
        gpio_reset_pin(BUSY_PIN_LEFT);

        gpio_set_direction(RST_PIN_LEFT, GPIO_MODE_OUTPUT);
        gpio_set_direction(DC_PIN_LEFT, GPIO_MODE_OUTPUT);
        gpio_set_direction(CS_PIN_LEFT, GPIO_MODE_OUTPUT);
        gpio_set_direction(BUSY_PIN_LEFT, GPIO_MODE_INPUT);

        gpio_set_drive_capability(RST_PIN_LEFT, GPIO_DRIVE_CAP_0);
        gpio_set_drive_capability(DC_PIN_LEFT, GPIO_DRIVE_CAP_0);
        gpio_set_drive_capability(CS_PIN_LEFT, GPIO_DRIVE_CAP_0);

        gpio_reset_pin(RST_PIN_RIGHT);
        gpio_reset_pin(DC_PIN_RIGHT);
        gpio_reset_pin(CS_PIN_RIGHT);
        gpio_reset_pin(BUSY_PIN_RIGHT);

        gpio_set_direction(RST_PIN_RIGHT, GPIO_MODE_OUTPUT);
        gpio_set_direction(DC_PIN_RIGHT, GPIO_MODE_OUTPUT);
        gpio_set_direction(CS_PIN_RIGHT, GPIO_MODE_OUTPUT);
        gpio_set_direction(BUSY_PIN_RIGHT, GPIO_MODE_INPUT);

        gpio_set_drive_capability(RST_PIN_RIGHT, GPIO_DRIVE_CAP_0);
        gpio_set_drive_capability(DC_PIN_RIGHT, GPIO_DRIVE_CAP_0);
        gpio_set_drive_capability(CS_PIN_RIGHT, GPIO_DRIVE_CAP_0);


        // SPI Configuration (VSPI: MOSI=GPIO11, SCLK=GPIO13)
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = GPIO_NUM_12;
        buscfg.miso_io_num = -1;
        buscfg.sclk_io_num = GPIO_NUM_11;
        buscfg.quadwp_io_num = -1;
        buscfg.quadhd_io_num = -1;
        buscfg.data4_io_num = buscfg.data5_io_num = buscfg.data6_io_num = buscfg.data7_io_num = -1;
        buscfg.max_transfer_sz = PLANE_BYTES;

    spi_device_interface_config_t devcfg = {};
    // 20 MHz, with the clock and data lines driven harder (GPIO_DRIVE_CAP_1) to sharpen their
    // edges over the flex cables: one-pixel stripes over both panels came through clean at
    // 26.7 MHz, the next step up (the clock is 80 MHz divided), and at 40 the controller took
    // no commands at all. A step below the fastest that worked leaves a margin.
    devcfg.clock_speed_hz = 20 * 1000 * 1000;
    devcfg.mode = 0;
    devcfg.spics_io_num = -1;
    devcfg.queue_size = 1;

        // Initialize the SPI bus
        ret = spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO);
        if (ret != ESP_OK) return -1;

        // Attach the device to the SPI bus
        ret = spi_bus_add_device(SPI2_HOST, &devcfg, &spi_handle);
        if (ret != ESP_OK) return -1;

        gpio_set_drive_capability(GPIO_NUM_12, GPIO_DRIVE_CAP_1);
        gpio_set_drive_capability(GPIO_NUM_11, GPIO_DRIVE_CAP_1);
        SPIactive = true;
    }
    return 0;
}

void EpdIf::shutDownSPI()
{
    if (recording()) { job->push_back(OP_SHUTDOWN); return; }
    if(SPIactive)
    {
        if (spi_handle) {
            spi_bus_remove_device(spi_handle);
            spi_handle = nullptr;
        }

        // Free the SPI bus
        spi_bus_free(SPI2_HOST);

        gpio_reset_pin(GPIO_NUM_12); // MOSI
        gpio_reset_pin(GPIO_NUM_11); // SCLK

        gpio_reset_pin(RST_PIN_LEFT);
        gpio_reset_pin(DC_PIN_LEFT);
        gpio_reset_pin(CS_PIN_LEFT);

        gpio_reset_pin(RST_PIN_RIGHT);
        gpio_reset_pin(DC_PIN_RIGHT);
        gpio_reset_pin(CS_PIN_RIGHT);
        SPIactive = false;
    }
}
#endif

void EpdIf::recordWait(gpio_num_t first, gpio_num_t second, int blinks)
{
    job->insert(job->end(), {OP_WAIT, (uint8_t)first, (uint8_t)second, (uint8_t)blinks});
}

// A skippable part is its opcode, its bit, and the length of the operations it holds.
size_t EpdIf::beginSkippable(uint8_t bit)
{
    if (!recording()) return SIZE_MAX;
    job->push_back(OP_SKIPPABLE);
    job->push_back(bit);
    size_t at = job->size();
    put32(*job, 0);
    return at;
}

void EpdIf::endSkippable(size_t at)
{
    if (at == SIZE_MAX || !recording()) return;
    uint32_t length = job->size() - (at + 4);
    for (int i = 0; i < 4; i++) (*job)[at + i] = length >> (8 * i);
}

// Do a recorded job, in the display task. Blocks go out through a DMA buffer of their own,
// as the recording is in PSRAM.
void EpdIf::runJob(const std::vector<uint8_t> &ops)
{
    static const size_t CHUNK = 4096;
    static uint8_t *dma = (uint8_t *)heap_caps_malloc(CHUNK, MALLOC_CAP_DMA);
    const uint8_t *p = ops.data(), *end = p + ops.size();
#ifdef DIPTYX_PROFILE
    // The job's SPI and busy-wait time, for the press's account (response.h), and what each
    // wait waited for, read from the commands, for the simulator's model of the panels.
    static PanelDecoder panels[2];
    static int refreshing[2] = {-1, -1};   // the frames of a refresh started since the last wait
    static bool poweringOn[2];
    auto sideOf = [](int pin) { return pin == CS_PIN_LEFT || pin == DC_PIN_LEFT ? 0 : 1; };
    int64_t spiUs = 0, busyUs = 0;
    lastRefreshed = false;
#endif
    while (p < end) {
#ifdef DIPTYX_PROFILE
        int64_t opFrom = esp_timer_get_time();
        uint8_t op = *p;
        if (op == OP_WRITE && (p[1] == DC_PIN_LEFT || p[1] == DC_PIN_RIGHT)) panels[sideOf(p[1])].data = p[2] != 0;
        if (op == OP_BYTE) {
            int side = sideOf(p[1]);
            PanelDecoder::Event e = panels[side].byte(p[2]);
            if (e == PanelDecoder::REFRESH) {
                refreshing[side] = panels[side].frames();
                lastRefreshed = true;
            }
            if (e == PanelDecoder::POWER_ON) poweringOn[side] = true;
        }
#endif
        switch (*p++) {
        case OP_WRITE: DigitalWrite((gpio_num_t)p[0], p[1]); p += 2; break;
        case OP_BYTE: SpiTransfer(p[1], (gpio_num_t)p[0]); p += 2; break;
        case OP_BLOCK: {
            gpio_num_t cs = (gpio_num_t)p[0];
            uint32_t bits = get32(p + 1);
            p += 5;
            for (uint32_t done = 0; done < bits; ) {
                uint32_t n = std::min<uint32_t>(bits - done, CHUNK * 8);
                memcpy(dma, p + done / 8, (n + 7) / 8);
                SpiTransfer(dma, cs, n);
                done += n;
            }
            p += (bits + 7) / 8;
            break;
        }
        case OP_DELAY: DelayMs(get32(p)); p += 4; break;
        case OP_WAIT:
            waitHook((gpio_num_t)(int8_t)p[0], (gpio_num_t)(int8_t)p[1], p[2]);
#ifdef DIPTYX_PROFILE
            {
                char what[96] = "";
                size_t at = 0;
                for (int side = 0; side < 2; side++) {
                    gpio_num_t busy = side == 0 ? BUSY_PIN_LEFT : BUSY_PIN_RIGHT;
                    if ((gpio_num_t)(int8_t)p[0] != busy && (gpio_num_t)(int8_t)p[1] != busy) continue;
                    const char *name = side ? "right" : "left";
                    if (refreshing[side] >= 0)
                        at += snprintf(what + at, sizeof what - at, " %s refresh %d frames at %d Hz", name, refreshing[side],
                                       panels[side].hertz());
                    else if (poweringOn[side]) at += snprintf(what + at, sizeof what - at, " %s power on", name);
                    else at += snprintf(what + at, sizeof what - at, " %s idle", name);
                    refreshing[side] = -1;
                    poweringOn[side] = false;
                }
                ESP_LOGI("EPD", "panel wait %lld us:%s", (long long)(esp_timer_get_time() - opFrom), what);
            }
#endif
            p += 3;
            break;
        case OP_INIT: initSPI(); break;
        case OP_SHUTDOWN: shutDownSPI(); break;
        case OP_SKIPPABLE: {
            uint8_t bit = p[0];
            uint32_t length = get32(p + 1);
            p += 5;
            if (skipHook && skipHook()) {
                skipped = skipped | bit;
                p += length;
            }
            break;
        }
        }
#ifdef DIPTYX_PROFILE
        int64_t spent = esp_timer_get_time() - opFrom;
        if (op == OP_BLOCK || op == OP_BYTE) spiUs += spent;
        else if (op == OP_WAIT) busyUs += spent;
#endif
    }
#ifdef DIPTYX_PROFILE
    lastSpiUs = spiUs;
    lastBusyUs = busyUs;
#endif
}

int64_t EpdIf::lastSpiUs = 0, EpdIf::lastBusyUs = 0;
bool EpdIf::lastRefreshed = false;
