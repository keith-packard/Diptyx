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
// Read the ladders once; buttonDown then answers from that reading, by the Diptyx's button
// (its pin number names it: device.h's PAGE_LEFT_BUTTON and the others).
void readButtons();
bool buttonDown(gpio_num_t button);
bool powerDown();   // the power button, held
// The gauge's state of charge, percent, and the battery's voltage; -1 and 0 if it does not
// answer.
int batteryPercent();
float batteryVolts();
// Whether it is charging or on USB power (the gauge's current flowing in).
bool externalPower();

}
