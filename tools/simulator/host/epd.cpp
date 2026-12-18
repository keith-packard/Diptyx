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
// The simulator's panels: what the firmware sends to a panel is shown at once, whole. The
// e-paper's waveforms, partial updates, and timing are the device's; here a page is simply
// the frame last sent, its two planes read as four grays as the screen dump reads them.
#include "epd5in83b_V2.h"
#include "frame.h"
#include "sim.h"

#include <cstring>

static unsigned char sent[2][FRAME_BYTES];
static bool known[2];

static void show(bool isLeft, const unsigned char *frame)
{
    memcpy(sent[isLeft], frame, FRAME_BYTES);
    known[isLeft] = true;
    Sim::showPage(isLeft, frame);
}

int Epd::Init(void) { return 0; }
void Epd::DisplayPicture(bool isLeft, const UBYTE *image) { show(isLeft, image); updates++; }
void Epd::DisplayPictureBoth(const unsigned char *left, const unsigned char *right)
{
    show(true, left);
    show(false, right);
    updates++;
}
void Epd::DisplayPicturePartial(bool isLeft, const UBYTE *image, int, int, int, int) { show(isLeft, image); updates++; }
void Epd::draftPicture(bool isLeft, const unsigned char *page) { show(isLeft, page); }
void Epd::Clear(bool isLeft)
{
    static unsigned char white[FRAME_BYTES];
    show(isLeft, white);
}
void Epd::DeepSleep(bool) {}
void Epd::finishRefresh() {}
void Epd::forceRefresh() {}
std::vector<Epd::PanelSetting> Epd::panelSettings() { return {}; }
const unsigned char *Epd::shown(bool isLeft) const { return known[isLeft] ? sent[isLeft] : nullptr; }
bool Epd::shownKnown(bool isLeft) const { return known[isLeft]; }
bool Epd::updating() const { return false; }

Epd::Epd() {}
Epd::~Epd() {}
EpdIf::EpdIf() {}
EpdIf::~EpdIf() {}
