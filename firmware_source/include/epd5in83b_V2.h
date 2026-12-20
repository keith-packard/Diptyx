/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 * Copyright © 2024-2026 Martijn den Hoed
 * Copyright (C) 2020 Waveshare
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
// Arduino/epd5in83b_V2/epd5in83b_V2.h), whose class and declarations it keeps.

#ifndef EPD5IN83B_V2_H
#define EPD5IN83B_V2_H

#include <vector>
#include "board.h"
#include "epdif.h"
#include <functional>

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned int    UWORD;
typedef unsigned char   UBYTE;
typedef unsigned long   UDOUBLE;

#ifdef __cplusplus
}
#endif

#if defined(DIPTYX_BOARD_X3) && defined(__cplusplus)
// The X3's panel, a UC8279d, has a driver of its own with this one's interface.
#include "epdUc8279.h"
#elif defined(__cplusplus)

class Epd : public EpdIf {
public:
    Epd();
    ~Epd();

    int  Init(void);
    void WaitUntilIdle(void);
    void WaitUntilIdleBoth(void);
    void WaitUntilIdleBoth(std::function<void()> callback);
    void Reset(void);
    void activateDisplay(bool isLeft);
    void DisplayPicture(bool isLeft, const UBYTE *blackimage);
    void DisplayPictureBoth(const unsigned char *leftScreenBuffer, const unsigned char *rightScreenBuffer);
    // Then call callback, such as drawing the next pages, while the panels update.
    void DisplayPictureBoth(const unsigned char *leftScreenBuffer, const unsigned char *rightScreenBuffer, std::function<void()> callback)
    {
        DisplayPictureBoth(leftScreenBuffer, rightScreenBuffer);
        callback();
    }
    // Inverted in dark mode unless told otherwise (invert false: a gray pass's masks).
    void sendScreenBuffer(const unsigned char *screenBuffer, bool isFlipped, bool invert);
    void sendScreenBuffer(const unsigned char *screenBuffer, bool isFlipped);
    void SendCommand(unsigned char command);
    void SendData(unsigned char data);
    void InitPartial(bool isLeft);
    void InitNormal(bool isLeft);

    void initPhase1(void);
    void initPhase2(void);

    void InitPartialBoth();
    void InitNormalBoth();
    void SetFullLUT(void);
    void Sleep(bool isLeft);
    void SleepBoth();
    void powerOffBoth();   // SleepBoth's commands, within a job
    void DeepSleep(bool isLeft);
    void Clear(bool isLeft);
    void forceRefresh(void);
    // Four gray levels (frame.h). A full update is one refresh: the black-and-white full
    // waveform, then a group that brings the grays to their levels (Epd::runGray). A turn is
    // two partial passes over the pixels that change: pixels going black toward black for
    // black frames while the others leave their old levels toward white (clear frames from
    // black, clearGray from either gray), then the pixels going to a gray from white. Black
    // takes 30 frames, as the full waveform's last phase does: at 20, thin strokes came out
    // faint in patches across the panel. The console sets them: grayturns, grayback,
    // "panel NAME=VALUE" (panelSettings).
    struct GrayTiming {
        // Turns' grays from white, at 100 Hz: light 6 frames toward black and dark 13, each
        // then 3 back toward white (lightBack, darkBack), gave 67% and 31% reflectance
        // (graytest turn), as near the full update's 67% and 33% as whole frames come. The
        // return pulse evens the pixels out: without it (light 4, dark 7, 64% and 32%) large
        // areas of gray were visibly grainy. Console "grayturns" and "grayback" set them.
        int light = 6, dark = 13, black = 30, clear = 35;
        // The full update's frame rate, 50 to 100 Hz in the controller's steps of 10.
        int fullHz = 100;
        // The flash's three phases, frames each at fullHz (console "grayflash N"). 60 at
        // 100 Hz would be the black-and-white full waveform's 30 at 50 Hz; half that left no
        // ghost of text, a picture, or the densest engraving (the composing room), going to
        // a white page; a quarter left ghosts of text.
        int flash = 30;
        // Its gray frames, in turn: light gray's toward black from white, dark gray's toward
        // white from black, then light's back toward white and dark's back toward black. The
        // returns even the pixels out (pre-emphasis), where a single short pulse left the
        // grays grainy. At 100 Hz, {9, 10, 4, 4} gave 67% and 32% (graytest).
        int full[4] = {9, 10, 4, 4};
        // The turns' frame rate, 50 to 100 Hz in the controller's steps of 10.
        int turnHz = 100;
        int lightBack = 3, darkBack = 3;
        // A turn's clearing of the old grays (console "grayclear GRAY BLACK", black being
        // clear above), both grays for the same frames: the controller tells only three
        // driven classes of pixel apart in a pass. Light gray needs about 10 frames and dark
        // 20; 15 left no trace of the old text.
        int clearGray = 15;
        // A draft's frames (draftPicture), at turnHz: toward black, and toward white. Fewer
        // than a turn's, for speed; the gray update after finishes them.
        int draftBlack = 12, draftClear = 14;
    } grayTiming;
    // A draft of a page, for typing and held buttons: the page in black and white alone (a
    // gray level counted as the nearer of the two), its changes driven for a few frames
    // (draftBlack, draftClear), sent to a panel still powered from the update before without
    // resetting it, and leaving it powered. The pixels a draft changes are marked, and the
    // panel's next gray update drives them fully to their levels, as if from the opposite
    // extreme, since a draft leaves them short of either.
    void draftPicture(bool isLeft, const unsigned char *page);
    // Whether a panel has drafts the next gray update is to finish (indexed by isLeft).
    bool drafted(bool isLeft) const { return draftedAny[isLeft]; }
    bool draftsPending() const { return draftedAny[0] || draftedAny[1]; }
    // When the drafts are due to be finished in gray: a second after the last, or INT64_MAX.
    int64_t lastDraftAt = 0;
    int64_t draftsFinishDue() const { return draftsPending() ? lastDraftAt + 1000000 : INT64_MAX; }
    // Finish the drafts in gray: a turn of each drafted panel to the page last drafted.
    void finishDrafts();
    unsigned char *draftPage[2] = {nullptr, nullptr};   // the page last drafted, by isLeft
    // The tuning as settings, by name (Device::saveSettings's "panel", the console's
    // "panel"): each value, its default, and its range.
    struct PanelSetting { const char *name; int *value; int byDefault, low, high; };
    std::vector<PanelSetting> panelSettings();
    void displayGray(const unsigned char *left, const unsigned char *right, bool full);
    void runGray(const unsigned char *left, const unsigned char *right, bool full);
    unsigned char *draftMask[2] = {nullptr, nullptr};   // one plane each, by isLeft
    // A turn's second pass, the grays, is skipped when the next screen is waiting
    // (EpdIf::skipHook): the pixels it would have brought to a gray (grayPending, by isLeft)
    // were left white by the first, and are recorded so once the job is done.
    unsigned char *grayPending[2] = {nullptr, nullptr};
    void settleSkipped();
    // What each panel's last turn was to show (by isLeft), and whether its grays are still
    // owed after a skip: finishGrays sends them once nothing waits, as the input that skipped
    // them may draw nothing (a Shift pressed alone), and any later turn of the panel covers
    // them.
    unsigned char *intended[2] = {nullptr, nullptr};
    bool graysOwed[2] = {false, false};
    bool graysPending() const { return graysOwed[0] || graysOwed[1]; }
    void finishGrays();
    bool draftedAny[2] = {false, false};
    // Whether each panel's controller is set up and powered (by isLeft), and the dark mode
    // it was set up for (its VCOM and data interval).
    bool panelUp[2] = {false, false};
    bool upNight[2] = {false, false};
    // Whether a panel is still powered and set up as the settings ask, so an update can be
    // sent without resetting it and powering it on. Panels stay up until the main loop's
    // hold after the last update ends (holdUs).
    bool panelReady(bool isLeft) const;
    // Power both panels up now, for an update to come (a press just latched).
    void powerUpAhead();
    int64_t holdUs() const;
    // The last update was the status line's alone, drawn to idle panels (the menus' clock):
    // no hold after it. Any other update ends it.
    bool briefHold = false;
    // The frame a panel shows in gray (frame.h), or null when none has been drawn.
    const unsigned char *grayFrame(bool isLeft) const;
    void DisplayPicturePartial(bool isLeft, const UBYTE *blackimage,int partialMinX,int partialMinY,int partialMaxX,int partialMaxY);
    int partialUpdatesRemaining = 0; // turns of both panels before the next full update
    // The buffers last sent to each panel.
    const unsigned char *lastLeftBuffer = nullptr;
    const unsigned char *lastRightBuffer = nullptr;
    void recordShown(bool isLeft, const unsigned char *image);
    unsigned updates = 0; // display updates sent, so a caller can tell whether its screen is still shown
    // While this is set, updates stay partial rather than refreshing fully when the count
    // above runs out. forceRefresh still refreshes fully.
    bool deferFullRefresh = false;
    bool forcedFullRefresh = false; // forceRefresh was called since the last full refresh
    // Display updates are done by the display task while their caller goes on; every panel
    // operation first waits for the last. waitForRefresh waits for it on demand.
    void waitForRefresh() { finishRefresh(); }
    void finishRefresh();
    // Every update is a job for the display task: recorded, with copies of what it sends,
    // by the code asking for it, then done while that code goes on (EpdIf::job). Job
    // brackets one; waitJobs waits until the task is done.
    void beginJob();
    void endJob();
    void waitJobs();
    // Whether the display task is still doing the last job: the panels do not yet show it.
    bool updating() const;
    // Whether the screen is still catching up with the presses before: an update in flight,
    // or drafts or grays still to finish.
    bool hurried() const { return updating() || draftsPending() || graysPending(); }
    // What a panel shows (the left, or the right), as the last update sent it; nullptr
    // before its first. Wait for updates in flight (finishRefresh) first.
    const unsigned char *shown(bool isLeft) const;
    // Whether the panel has been sent a page since the firmware started, so shown is what
    // it shows, rather than whatever it was left showing before.
    bool shownKnown(bool isLeft) const;
    struct Job {
        Epd &epd;
        Job(Epd &epd) : epd(epd) { epd.beginJob(); }
        ~Job() { epd.endJob(); }
    };
    // While the interface is active (a menu, the in-book menu), a full update that comes due
    // is put off: it is owed until the first update after the interface takes it.
    bool uiActive() const;
    bool chooseFullRefresh(bool sunlightApplies);
    bool idleRefreshPending = false;
    bool idleFullRefresh = false; // set for an update that is to be full, such as a notice's
    bool fullRefreshNext = false; // the next update takes the owed full refresh
    // For a press after which the screen is likely to be looked at for a while. The next
    // update refreshes fully if the interface owes a full refresh.
    void takeOwedRefresh() { if (idleRefreshPending) fullRefreshNext = true; }
    // The next update is full, even over the interface, where forceRefresh's is put off: for
    // a screen left up a long time, such as standby's.
    void fullUpdateNext() { fullRefreshNext = true; }
    // In the menus, the pixels changed since every pixel was last driven (a full update), by
    // turns and drafts: their residue builds as they add up. Once they come to uiRefreshKpx
    // thousand (311, one panel's worth, by default; console "panel uiRefreshKpx=N"), a full
    // update is due, taken at the next change of menu (takeDueRefresh), never on a step
    // within one or unasked.
    long uiChanged = 0;
    int uiRefreshKpx = 311;
    bool uiRefreshDue() const { return uiChanged >= uiRefreshKpx * 1000L; }
    void takeDueRefresh() { if (uiRefreshDue()) fullRefreshNext = true; }
    bool displaysPoweredOn = false;
    int64_t DisplayPowerTimer = 0;

private:
    static const size_t SEND_CHUNK = 4096; // bytes of a frame sent to a panel at a time
    uint8_t *tmpBuf;     // DMA memory for them
    gpio_num_t reset_pin;
    gpio_num_t dc_pin;
    gpio_num_t cs_pin;
    gpio_num_t busy_pin;

    gpio_num_t reset_pin_left;
    gpio_num_t dc_pin_left;
    gpio_num_t cs_pin_left;
    gpio_num_t busy_pin_left;

    gpio_num_t reset_pin_right;
    gpio_num_t dc_pin_right;
    gpio_num_t cs_pin_right;
    gpio_num_t busy_pin_right;

    unsigned long width;
    unsigned long height;
};

#endif // __cplusplus

#endif /* EPD5IN83B_V2_H */