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

// The Xteink X3's panel: one UC8279d of 792 by 528 (reports/2026-12-19-x3-bringup.md in the
// notes), with the Diptyx's driver's interface (epd5in83b_V2.h), its "left" panel the page.
//
// The controller keeps two planes of its own, its old and new data, and a pixel's pair of bits
// chooses which of four waveform tables drives it. So the driver keeps no copy of what it has
// shown: after each update it leaves in the old plane what the next update starts from, the
// pixels with any ink, and every update is sent from the page's frame (frame.h) as it is. A
// turn is two passes. The first takes each pixel to black or white: pixels going black are
// driven toward black, and pixels with ink going white (or to a gray, which begins from white)
// toward white. The second brings the grays from white: light and dark gray toward black for
// their frames. A full update flashes every pixel black and white, ending at black or white,
// then takes the same second pass. Updates are sent and waited for in the caller's task: with
// one frame for every page, nothing can draw while it is being sent anyway.
#pragma once

#include "board.h"
#include "epdif.h"
#include <functional>
#include <vector>

typedef unsigned int    UWORD;
typedef unsigned char   UBYTE;
typedef unsigned long   UDOUBLE;

class Epd : public EpdIf {
public:
    Epd();
    ~Epd();

    int Init();
    void DisplayPicture(bool isLeft, const UBYTE *page);
    void DisplayPictureBoth(const unsigned char *left, const unsigned char *right);
    void DisplayPictureBoth(const unsigned char *left, const unsigned char *right, std::function<void()> callback)
    {
        DisplayPictureBoth(left, right);
        callback();
    }
    // Only the pixels that change are driven, so a window needs no handling of its own.
    void DisplayPicturePartial(bool isLeft, const UBYTE *page, int, int, int, int) { DisplayPicture(isLeft, page); }
    void SleepBoth();
    void DeepSleep(bool isLeft);
    void Clear(bool isLeft);
    void forceRefresh();
    void powerUpAhead();

    // The waveforms' frames (console "panel NAME=VALUE"). The clean full update and the turns'
    // black and white are from the probe's tests; the grays from white, at the fast clock, are
    // the frames whose photographs came nearest 75% and 50% reflectance.
    struct Timing {
        int flash = 20;        // each of the full update's three phases, at the normal clock
        int black = 20;        // a turn's pixels going black, at the fast clock
        int clear = 20;        // and those with ink going white
        int light = 3, dark = 9; // the grays from white, toward black
        // A draft's first pass, its grays left for later: as strong as a turn's, as 10 frames
        // at the fast clock (77 ms) stopped short of saturating, and every move through a
        // menu left a ghost (the bring-up found 10 frames needed at the normal clock, 120 ms).
        int draftBlack = 20, draftClear = 20;
    } timing;
    struct PanelSetting { const char *name; int *value; int byDefault, low, high; };
    std::vector<PanelSetting> panelSettings();

    // A draft: the first pass alone, for held buttons and typing; finishDrafts brings its grays
    // once the presses stop.
    void draftPicture(bool isLeft, const unsigned char *page);
    bool drafted(bool isLeft) const { return isLeft && draftedPage; }
    bool draftsPending() const { return draftedPage != nullptr; }
    int64_t lastDraftAt = 0;
    int64_t draftsFinishDue() const { return draftsPending() ? lastDraftAt + 1000000 : INT64_MAX; }
    void finishDrafts();
    bool graysPending() const { return false; }
    void finishGrays() {}

    // What the panel shows: the frame last sent it (nothing keeps a copy), or nullptr.
    const unsigned char *shown(bool isLeft) const { return isLeft ? lastLeftBuffer : nullptr; }
    bool shownKnown(bool isLeft) const { return isLeft && oldKnown; }
    const unsigned char *grayFrame(bool isLeft) const { return shown(isLeft); }
    const unsigned char *lastLeftBuffer = nullptr;
    const unsigned char *lastRightBuffer = nullptr;
    unsigned updates = 0;

    // Updates are done when the call returns.
    void finishRefresh() {}
    void waitForRefresh() {}
    bool updating() const { return false; }
    bool hurried() const { return draftsPending(); }

    // When full updates come, as the Diptyx's driver chooses them (epd5in83b_V2.h).
    bool uiActive() const;
    bool chooseFullRefresh(bool sunlightApplies);
    int partialUpdatesRemaining = 0;
    bool deferFullRefresh = false;
    bool forcedFullRefresh = false;
    bool idleRefreshPending = false;
    bool idleFullRefresh = false;
    bool fullRefreshNext = false;
    void takeOwedRefresh() { if (idleRefreshPending) fullRefreshNext = true; }
    void fullUpdateNext() { fullRefreshNext = true; }
    long uiChanged = 0;
    int uiRefreshKpx = 418;   // a page's pixels, in thousands
    bool uiRefreshDue() const { return uiChanged >= uiRefreshKpx * 1000L; }
    void takeDueRefresh() { if (uiRefreshDue()) fullRefreshNext = true; }

    // Power: the panel stays up a few seconds after an update (holdUs), then the main loop
    // powers it down (SleepBoth).
    bool displaysPoweredOn = false;
    int64_t DisplayPowerTimer = 0;
    bool briefHold = false;
    int64_t holdUs() const;

private:
    void command(uint8_t c);
    void data(const uint8_t *bytes, size_t length);
    void command(uint8_t c, std::initializer_list<uint8_t> bytes);
    void table(uint8_t reg, std::initializer_list<uint8_t> phases);
    void waitIdle();
    void bringUp();
    void refresh();
    // What a plane sent is made of, from the frame's two planes (frame.h).
    enum Plane { INK, BLACK, HIGH, LOW };
    void sendPlane(uint8_t cmd, const unsigned char *frame, Plane plane);
    void replayPlane(const unsigned char *frame, int threshold);
    void restorePlane(const unsigned char *frame);
    void blackAndWhite(const unsigned char *frame, bool full, bool draft);
    void grays(const unsigned char *frame);
    void show(const unsigned char *frame, bool full, bool draft);
    bool panelUp = false;     // reset and set up since it was last powered down
    bool oldKnown = false;    // the old plane holds the ink shown
    bool firstRefresh = true; // the first refresh since the reset
    const unsigned char *draftedPage = nullptr;
    uint8_t *chunk = nullptr; // rows on their way to the panel
};
