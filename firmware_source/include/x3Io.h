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

// The Xteink X3's buttons, battery, and clock (src/board/x3/x3Io.cpp), as the unit's probe found
// them (the notes' reports/2026-12-19-x3-bringup.md): six buttons on two resistor ladders
// read by ADC1 (GPIO1 below, GPIO2 above) and the power button on GPIO3, low when pressed;
// the BQ27220 fuel gauge and the DS3231 clock on I2C (SDA GPIO20, SCL GPIO0).
#pragma once

#include "driver/gpio.h"

namespace X3Io {

void begin();

// The X3's buttons by what they are for, as the unit and every firmware for it name them:
// along the bottom, Back, Confirm, Left, and Right; on the side edges near the top, Up on the
// left and Down on the right (the notes' reports/2026-12-20-x3-first-text.md). Each press and
// release is queued as a key of this usage page (Device::queueKey); the main task gives each
// press the Diptyx button it stands for on the screen it was made on (x3Main.cpp), so the
// menus work from the bottom row alone.
static const uint16_t KEY_PAGE = 0xFF33;
enum Key : uint16_t { BACK, CONFIRM, LEFT, RIGHT, UP, DOWN, KEYS };
// Read the ladders once, queueing the presses a second reading confirms. A release lets go
// of the Diptyx button its key stands for at once (Device::holdButton), not through the
// queue, where it waited behind presses still to be taken and held the button for seconds.
void readButtons();
// On the main task, as a key's press is taken: hold pin down for as long as the key is,
// so it repeats; false, and nothing held, if the key has been let go already.
bool holdAs(Key key, gpio_num_t pin);
// No Diptyx button is down of itself: the keys stand for them (Device::holdButton).
bool buttonDown(gpio_num_t button);
bool powerDown();   // the power button, held
// The gauge's state of charge, percent, and the battery's voltage; -1 and 0 if it does not
// answer.
int batteryPercent();
float batteryVolts();
// Whether it is charging or on USB power (the gauge's current flowing in).
bool externalPower();

}
