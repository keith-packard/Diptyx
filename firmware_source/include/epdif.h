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
// Arduino/epd5in83b_V2/epdif.h), whose class and declarations it keeps.

#ifndef EPDIF_H
#define EPDIF_H

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <vector>
#include <stdint.h>
#include "board.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(DIPTYX_BOARD_X3)
// The X3's one panel, its "left" (board.h), on the SPI bus it shares with the card (its clock
// and data out; the card adds its data in), and no right panel.
#define RST_PIN_LEFT     GPIO_NUM_5
#define DC_PIN_LEFT      GPIO_NUM_4
#define CS_PIN_LEFT      GPIO_NUM_21
#define BUSY_PIN_LEFT    GPIO_NUM_6
#define PANEL_SCLK       GPIO_NUM_8
#define PANEL_MOSI       GPIO_NUM_10
#define PANEL_MISO       GPIO_NUM_7

#define RST_PIN_RIGHT     GPIO_NUM_NC
#define DC_PIN_RIGHT      GPIO_NUM_NC
#define CS_PIN_RIGHT      GPIO_NUM_NC
#define BUSY_PIN_RIGHT    GPIO_NUM_NC
#else
// GPIO Pin assignments (update as needed)
#define RST_PIN_LEFT     GPIO_NUM_8
#define DC_PIN_LEFT      GPIO_NUM_9
#define CS_PIN_LEFT      GPIO_NUM_10
#define BUSY_PIN_LEFT    GPIO_NUM_7

#define RST_PIN_RIGHT     GPIO_NUM_17
#define DC_PIN_RIGHT      GPIO_NUM_18
#define CS_PIN_RIGHT      GPIO_NUM_21
#define BUSY_PIN_RIGHT    GPIO_NUM_14
#endif

#ifdef __cplusplus
}
#endif

class EpdIf {
public:
    EpdIf(void);
    ~EpdIf(void);

    static int  initSPI(void);
    static void shutDownSPI(void);
    static void DigitalWrite(gpio_num_t pin, int value); 
    static int  DigitalRead(gpio_num_t pin);
    static void DelayMs(unsigned int delaytime);
    static void SpiTransfer(uint8_t data,gpio_num_t cs_pin);
    static void SpiTransfer(const unsigned char *data,gpio_num_t cs_pin,int length);
    static spi_device_handle_t spi_handle;
    static bool SPIactive;
    // For testing over the console ("panels off"): nothing is sent to the panels and they
    // read as idle at once, so displays take no time; what would be shown is still recorded.
    static bool panelsOff;
    // Display jobs (Epd::beginJob): while job is set, the primitives above called from any
    // task but the display task append themselves to it rather than act, and runJob does
    // them later, in order, in the display task. A busy wait is recorded with recordWait and
    // done through waitHook.
    static std::vector<uint8_t> *job;
    static TaskHandle_t displayTask;
    static bool recording();
    static void recordWait(gpio_num_t first, gpio_num_t second, int blinks);
    static void (*waitHook)(gpio_num_t first, gpio_num_t second, int blinks);
    static void runJob(const std::vector<uint8_t> &ops);
    static int64_t lastSpiUs, lastBusyUs;   // the last job's SPI and busy-wait time (with -D DIPTYX_PROFILE)
    static bool lastRefreshed;              // whether it refreshed a panel (a power on alone does not)
    // A part of a job the display task may skip, recorded between beginSkippable and
    // endSkippable: as the task comes to it, it asks skipHook, and when told to, goes on after
    // it and sets the part's bit in skipped, for the recording code to account for.
    static size_t beginSkippable(uint8_t bit);
    static void endSkippable(size_t at);
    static bool (*skipHook)();
    static volatile uint8_t skipped;

private:
    
};

#endif // EPDIF_H