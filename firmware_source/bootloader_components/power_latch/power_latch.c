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

// The power latch set at the bootloader's start, so a momentary press of the power button
// keeps the board powered: the button powers it only while held, and before this the latch
// waited for app_main, after the bootloader had checked the app image and the app had
// tested PSRAM, which took a long press.
#include <stdint.h>
#include "soc/gpio_struct.h"
#include "esp_rom_gpio.h"
#include "esp_rom_sys.h"
#include "soc/reset_reasons.h"

#define POWER_LATCH_GPIO 38

// Referenced by the bootloader's link so this file is kept (the hooks are weak symbols).
void bootloader_hooks_include(void)
{
}

// Runs before the bootloader's initialization: no BSS, flash, or logging yet, only
// registers. The output level is set before the pin is made an output, so it never
// drives low; app_main takes the pin over without resetting it.
// Only at power-on: after any other reset the latch is still set only if the app held it
// (gpio_hold_en), so a bootloader that fails and resets again and again lets the power go
// rather than running down the battery.
void bootloader_before_init(void)
{
    if (esp_rom_get_reset_reason(0) != RESET_REASON_CHIP_POWER_ON)
        return;
    esp_rom_gpio_pad_select_gpio(POWER_LATCH_GPIO);
    GPIO.out1_w1ts.val = 1u << (POWER_LATCH_GPIO - 32);
    GPIO.enable1_w1ts.val = 1u << (POWER_LATCH_GPIO - 32);
}
