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

// What a panel's controller (the UC8179) is told, read from the bytes sent it: which command
// each data byte goes to, the five waveform tables' rows, and the PLL's frame rate, so the
// length of each refresh can be known from the waveform it runs. The device logs each wait
// with it (edpif.cpp, with -D DIPTYX_PROFILE); the simulator's panels are timed by it.
#pragma once
#include <stdint.h>
#include <algorithm>
#include "board.h"

struct PanelDecoder {
    enum Event { NONE, REFRESH, POWER_ON, POWER_OFF };
    bool data = true;     // the D/C line: data when high
    uint8_t command = 0;
    int tableAt = 0;
    uint8_t tables[5][42] = {};   // 0x20 VCOM, 0x21 WW, 0x22 KW (BW), 0x23 WK (WB), 0x24 KK (BB)
    uint8_t pll = 0x0c;

    // A byte sent with the D/C line as given; what it starts, if anything.
    Event byte(uint8_t b)
    {
        if (!data) {
            command = b;
            tableAt = 0;
            if (b == 0x12) return REFRESH;
            if (b == 0x04) return POWER_ON;
            if (b == 0x02) return POWER_OFF;
            return NONE;
        }
        if (command >= 0x20 && command <= 0x24 && tableAt < 42) tables[command - 0x20][tableAt++] = b;
        else if (command == 0x30) pll = b;
        return NONE;
    }

#if defined(DIPTYX_BOARD_X3)
    // The X3's UC8279d: each table six groups of seven bytes, [repeats, A, B, C, D, 1, 1],
    // each phase its level in the top two bits and its frames below.
    int frames() const
    {
        int most = 0;
        for (const auto &table : tables) {
            int n = 0;
            for (int group = 0; group < 6; group++) {
                const uint8_t *g = table + group * 7;
                n += ((g[1] & 0x3F) + (g[2] & 0x3F) + (g[3] & 0x3F) + (g[4] & 0x3F)) * g[0];
            }
            most = std::max(most, n);
        }
        return most;
    }

    // Its frame clock, measured on the unit (2026-12-19): about 5.6 Hz a step of the low five
    // bits, to 130 Hz from 0x18 up.
    int hertz() const
    {
        int step = pll & 0x1F;
        return step >= 0x18 ? 130 : std::max(1, (int)(5.6 * step + 1));
    }
#else
    // A refresh's frames: the longest of the tables, each row's four phases' frames times
    // its repeats.
    int frames() const
    {
        int most = 0;
        for (const auto &table : tables) {
            int n = 0;
            for (int row = 0; row < 7; row++) {
                const uint8_t *r = table + row * 6;
                n += (r[1] + r[2] + r[3] + r[4]) * r[5];
            }
            most = std::max(most, n);
        }
        return most;
    }

    // The frame rate the PLL byte gives, in hertz: 0x07 is 50 Hz, and each step 10 Hz more.
    int hertz() const { return 50 + ((int)pll - 0x07) * 10; }
#endif
};
