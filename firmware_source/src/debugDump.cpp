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

#include "debugDump.h"
#include "frame.h"
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "device.h"

// A plane of a page: L and R the left and right pages in black and white (the low plane),
// l and r their high planes when the panels show gray (frame.h).
static void dumpFramebuffer(char panel, const unsigned char *framebuffer)
{
    if (!framebuffer) return;
    const int size = PLANE_BYTES;
    for (int offset = 0; offset < size; offset += 64)
    {
        bool blank = true;
        for (int i = offset; i < offset + 64 && i < size; i++) blank = blank && framebuffer[i] == 0;
        if (blank) continue;
        // Format the whole line first, since each console call costs about as much as a line.
        static const char hex[] = "0123456789abcdef";
        char line[16 + 2 * 64 + 2];
        int n = snprintf(line, sizeof line, "FBDUMP %c %05d ", panel, offset);
        for (int i = offset; i < offset + 64 && i < size; i++)
        {
            line[n++] = hex[framebuffer[i] >> 4];
            line[n++] = hex[framebuffer[i] & 15];
        }
        line[n++] = '\n';
        fwrite(line, 1, n, stdout);
    }
}

void dumpDisplayedScreens()
{
    Epd &epd = Device::getInstance().renderer->epd;
    // What the panels show, each plane: the low as L and R, then, after a line saying so (as a
    // blank plane sends no lines), the high as l and r.
    const unsigned char *left = epd.grayFrame(true), *right = epd.grayFrame(false);
    if (BOARD_ONE_PLANE) {
        // A frame of one plane: each threshold of ink as the display list draws it, 1 (any
        // ink) as A, 2 as B, 3 (black) as C; a pixel's level is how many it is in. The
        // frame is left as drawn. Only the main task may do this, as it draws.
        printf("FBDUMP THRESHOLDS\n");
        if (left) {
            Renderer &renderer = *Device::getInstance().renderer;
            unsigned char *frame = const_cast<unsigned char *>(left);
            bool again = DisplayList::hasGrays();
            dumpFramebuffer('A', frame);
            if (again) DisplayList::replay(renderer, frame, 2);
            dumpFramebuffer('B', frame);
            if (again) DisplayList::replay(renderer, frame, 3);
            dumpFramebuffer('C', frame);
            if (again) DisplayList::replay(renderer, frame, 1);
        }
        printf("FBDUMP END\n");
        return;
    }
    dumpFramebuffer('L', left);
    dumpFramebuffer('R', right);
    printf("FBDUMP GRAY\n");
    if (left) dumpFramebuffer('l', left + PLANE_BYTES);
    if (right) dumpFramebuffer('r', right + PLANE_BYTES);
    printf("FBDUMP END\n");
}
