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

// What the device did lately, kept in RTC memory, which deep sleep and resets keep (only
// power off loses it), for finding out after the fact what a device did unwatched: a press
// that went unanswered after a wake from deep sleep, with nothing connected to see it. The
// last ENTRIES events, each with the boot it came in and its time in it; the console's
// "trace" prints them.
#pragma once
#include <stdint.h>

namespace Trace {

enum Code : uint8_t {
    BOOT = 1,         // a: the reset reason, b: the wake cause | the ext1 pins that woke it << 8
    MAIN_LOOP,        // the main loop began
    QUEUED,           // a: the button's pin, b: 1 down, 0 up
    LATCHED,          // a: the button's pin, b: the press's number
    ACTED,            // a: the latched pins, b: the last press's number
    DRAW_OWED,        // a: the state
    DRAWN,            // a: the state
    UPDATE_BEGUN,     // a: 1 full, 0 partial
    UPDATE_ENDED,     // a: its milliseconds
    RESTING,          // a: 1 resting, 0 no longer
    STANDBY,          // a: 0 inactivity, 1 the power button, 2 the console, 3 the 600 bps touch
    LIGHT_STANDBY,    // light standby began
    RESUMED,          // light standby ended in a press
    DEEP_SLEEP,       // deep sleep began, b: its timer's minutes (0 none)
    USB,              // a: 1 power came, 0 it went
    STUCK,            // a: what held the loop awake (Device::busyReasons), b: for how many seconds
    NOTE,             // a, b: any, for a test
    HELD_BY,          // with STUCK, presses held back: a: the code that set the latch timeout,
                      // b: how far ahead it was, in milliseconds
};

void note(Code code, uint32_t a = 0, uint32_t b = 0);
// Every event kept, oldest first, one a line ("trace: ..."), to the console.
void print();

} // namespace Trace
