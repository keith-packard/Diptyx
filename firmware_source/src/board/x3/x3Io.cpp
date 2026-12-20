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

// The Xteink X3's buttons, battery, and clock (x3Io.h).
#include "x3Io.h"
#include "device.h"
#include "driver/i2c_master.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"

static const char *TAG = "x3";

namespace X3Io {
namespace {

adc_oneshot_unit_handle_t adc = nullptr;
i2c_master_bus_handle_t bus = nullptr;
i2c_master_dev_handle_t gauge = nullptr;
int below = 4095, above = 4095;   // the ladders' last readings (GPIO1, GPIO2)

// Each ladder's buttons by their readings (12 bits at 12 dB), resting at 4,095: a button is
// down while its ladder reads between the midpoints to its neighbors' readings (checked on
// the unit, 2026-12-20, within a few counts of these).
struct Rung { int low, high; Key key; };
const Rung BELOW[] = {
    {3113, 3812, BACK},       // bottom, far left, 3,530
    {2095, 3113, CONFIRM},    // bottom, near left, 2,697
    {749, 2095, LEFT},        // bottom, near right, 1,494
    {0, 749, RIGHT},          // bottom, far right, 4
};
const Rung ABOVE[] = {
    {1121, 3167, UP},         // the left edge, near the top, 2,239
    {0, 1121, DOWN},          // the right edge, near the top, 4
};

// Each key's state, shared between the input task, which sees it pressed and let go, and the
// main task, which gives a press the Diptyx button it stands for (holdAs).
portMUX_TYPE keyLock = portMUX_INITIALIZER_UNLOCKED;
bool keyHeld[KEYS];
gpio_num_t keyPin[KEYS] = {GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC};

// A key let go: the button it held, if any, let go with it.
void release(Key key)
{
    taskENTER_CRITICAL(&keyLock);
    keyHeld[key] = false;
    if (keyPin[key] != GPIO_NUM_NC) Device::getInstance().holdButton(keyPin[key], false);
    keyPin[key] = GPIO_NUM_NC;
    taskEXIT_CRITICAL(&keyLock);
}

int gaugeWord(uint8_t reg)
{
    if (!gauge) return -1;
    uint8_t out[2];
    if (i2c_master_transmit_receive(gauge, &reg, 1, out, 2, 50) != ESP_OK) return -1;
    return out[0] | out[1] << 8;
}

}

void begin()
{
    adc_oneshot_unit_init_cfg_t unit = {};
    unit.unit_id = ADC_UNIT_1;
    if (adc_oneshot_new_unit(&unit, &adc) != ESP_OK) adc = nullptr;
    adc_oneshot_chan_cfg_t channel = {};
    channel.atten = ADC_ATTEN_DB_12;
    channel.bitwidth = ADC_BITWIDTH_12;
    if (adc) {
        adc_oneshot_config_channel(adc, ADC_CHANNEL_1, &channel);
        adc_oneshot_config_channel(adc, ADC_CHANNEL_2, &channel);
    }
    gpio_reset_pin(GPIO_NUM_3);
    gpio_set_direction(GPIO_NUM_3, GPIO_MODE_INPUT);
    gpio_set_pull_mode(GPIO_NUM_3, GPIO_PULLUP_ONLY);
    i2c_master_bus_config_t config = {};
    config.i2c_port = I2C_NUM_0;
    config.sda_io_num = GPIO_NUM_20;
    config.scl_io_num = GPIO_NUM_0;
    config.clk_source = I2C_CLK_SRC_DEFAULT;
    config.glitch_ignore_cnt = 7;
    config.flags.enable_internal_pullup = true;
    if (i2c_new_master_bus(&config, &bus) == ESP_OK) {
        i2c_device_config_t device = {};
        device.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        device.device_address = 0x55;   // the BQ27220
        device.scl_speed_hz = 100000;
        if (i2c_master_bus_add_device(bus, &device, &gauge) != ESP_OK) gauge = nullptr;
    }
    ESP_LOGI(TAG, "buttons %s, gauge %s", adc ? "read" : "unread", gaugeWord(0x2C) >= 0 ? "answering" : "silent");
}

void readButtons()
{
    if (!adc) return;
    if (adc_oneshot_read(adc, ADC_CHANNEL_1, &below) != ESP_OK) below = 4095;
    if (adc_oneshot_read(adc, ADC_CHANNEL_2, &above) != ESP_OK) above = 4095;
    // TEMPORARY: each ladder's rung as it changes, with its reading, to check the bands.
    auto rung = [](const Rung *rungs, size_t count, int reading) {
        for (size_t i = 0; i < count; i++)
            if (reading >= rungs[i].low && reading < rungs[i].high) return (int)i;
        return -1;
    };
    // A ladder's rung, taken once two readings in a row agree (10 ms apart), so a press that
    // is passing between rungs is not two presses; its change queued as a release and a press.
    struct Ladder {
        const Rung *rungs;
        size_t count;
        int seen = -1, taken = -1;
    };
    static Ladder ladders[2] = {{BELOW, sizeof BELOW / sizeof BELOW[0]}, {ABOVE, sizeof ABOVE / sizeof ABOVE[0]}};
    int readings[2] = {below, above};
    Device &device = Device::getInstance();
    for (int l = 0; l < 2; l++) {
        Ladder &ladder = ladders[l];
        int now = rung(ladder.rungs, ladder.count, readings[l]);
        if (now != ladder.seen) {
            ladder.seen = now;
            continue;
        }
        if (now == ladder.taken) continue;
        if (ladder.taken >= 0) release(ladder.rungs[ladder.taken].key);
        if (now >= 0) {
            taskENTER_CRITICAL(&keyLock);
            keyHeld[ladder.rungs[now].key] = true;
            taskEXIT_CRITICAL(&keyLock);
            device.queueKey(KEY_PAGE, ladder.rungs[now].key, 0, true);
        }
        ladder.taken = now;
    }
}

bool holdAs(Key key, gpio_num_t pin)
{
    if (key >= KEYS) return false;
    bool held;
    taskENTER_CRITICAL(&keyLock);
    held = keyHeld[key];
    if (held) {
        keyPin[key] = pin;
        Device::getInstance().holdButton(pin, true);
    }
    taskEXIT_CRITICAL(&keyLock);
    return held;
}

bool buttonDown(gpio_num_t)
{
    return false;
}

bool powerDown()
{
    return gpio_get_level(GPIO_NUM_3) == 0;
}

int batteryPercent()
{
    int soc = gaugeWord(0x2C);
    return soc >= 0 && soc <= 100 ? soc : -1;
}

float batteryVolts()
{
    int mv = gaugeWord(0x08);
    return mv > 0 ? mv / 1000.0f : 0;
}

bool externalPower()
{
    int current = gaugeWord(0x0C);
    return current >= 0 && current < 0x8000 && current > 5;   // signed mA, flowing in
}

}
