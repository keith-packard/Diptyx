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

// The Xteink X3's panel (epdUc8279.h).
#include "board.h"
#if defined(DIPTYX_BOARD_X3)
#include "epd5in83b_V2.h"
#include "device.h"
#include "frame.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <algorithm>
#include <string.h>

static const char *TAG = "EPD";

// The controller's commands.
enum : uint8_t {
    PSR = 0x00, PWR = 0x01, POF = 0x02, PFS = 0x03, PON = 0x04, BTST = 0x06, DSLP = 0x07,
    DTM1 = 0x10, DRF = 0x12, DTM2 = 0x13, PLL = 0x30, CDI = 0x50, VDCS = 0x82,
    PTL = 0x90, PTIN = 0x91, GATE_SCAN = 0xE1,
};
// The frame clock: its low five bits set the rate, 0x0F about 85 Hz (11.7 ms a frame) and
// 0x18 the fastest, 130 Hz (7.7 ms), where single frames give the finest grays.
static const uint8_t NORMAL_CLOCK = 0x0F, FAST_CLOCK = 0x18;
// A phase of a waveform table: its level in the top two bits, its frames in the rest.
static const uint8_t GROUND = 0x00, TO_BLACK = 0x40, TO_WHITE = 0x80;
static uint8_t phase(uint8_t level, int frames) { return level | (uint8_t)std::clamp(frames, 0, 63); }
// The tables a pixel takes by its old and new planes' bits, each 0 for ink: 0x21 is white
// to white, 0x22 ink to white, 0x23 white to ink, 0x24 ink to ink; 0x20 is VCOM's.
static uint8_t tableFor(bool oldInk, bool newInk) { return 0x21 + oldInk + 2 * newInk; }

static const int ROW_BYTES = EPD_WIDTH / 8, ROWS = EPD_HEIGHT;
static const size_t CHUNK = 4096;

Epd::Epd()
{
    chunk = (uint8_t *)heap_caps_malloc(CHUNK, MALLOC_CAP_DMA);
}

Epd::~Epd()
{
    heap_caps_free(chunk);
}

void Epd::command(uint8_t c)
{
    DigitalWrite(DC_PIN_LEFT, 0);
    SpiTransfer(c, CS_PIN_LEFT);
    DigitalWrite(DC_PIN_LEFT, 1);
}

void Epd::data(const uint8_t *bytes, size_t length)
{
    DigitalWrite(DC_PIN_LEFT, 1);
    SpiTransfer(bytes, CS_PIN_LEFT, (int)length * 8);
}

void Epd::command(uint8_t c, std::initializer_list<uint8_t> bytes)
{
    command(c);
    std::vector<uint8_t> b(bytes);
    if (!b.empty()) data(b.data(), b.size());
}

// A waveform table: one group of up to four phases ([1, A, B, C, D, 1, 1], as the X3's own
// firmware writes them), the rest of its six groups empty.
void Epd::table(uint8_t reg, std::initializer_list<uint8_t> phases)
{
    uint8_t t[42] = {1, 0, 0, 0, 0, 1, 1};
    int i = 1;
    for (uint8_t p : phases) if (i <= 4) t[i++] = p;
    command(reg);
    data(t, sizeof t);
}

void Epd::waitIdle()
{
    if (panelsOff) return;
    int64_t from = esp_timer_get_time();
    vTaskDelay(1);
    while (DigitalRead(BUSY_PIN_LEFT) == 0) {
        if (esp_timer_get_time() - from > 10000000) {
            ESP_LOGE(TAG, "the panel stayed busy");
            return;
        }
        vTaskDelay(1);
    }
}

// The controller holds no settings of its own (its MTP is blank): after a reset it is told
// its window (792 by 528 of its 800 by 600, in partial mode), its drive voltages, booster, and
// frame clock, as the X3's own firmware was found telling it (the FreeInk SDK's notes).
void Epd::bringUp()
{
    initSPI();
    DigitalWrite(RST_PIN_LEFT, 0);
    DelayMs(20);
    DigitalWrite(RST_PIN_LEFT, 1);
    DelayMs(20);
    waitIdle();
    command(PSR, {0x3F, 0x4A});   // the tables from the registers
    command(PTIN);
    command(PTL, {0x00, 0x00, 0x03, 0x17, 0x00, 0x00, 0x02, 0x0F, 0x01});
    command(PFS, {0x20});
    command(PWR, {0x43, 0x00, 0x78, 0x78, 0x17});
    command(VDCS, {0x24});
    command(BTST, {0x25, 0x25, 0x3C});
    command(PLL, {NORMAL_CLOCK});
    command(GATE_SCAN, {0x02});
    panelUp = true;
    oldKnown = false;
    firstRefresh = true;
    displaysPoweredOn = false;
}

int Epd::Init()
{
    if (initSPI() != 0) return -1;
    if (!panelUp) bringUp();
    if (!displaysPoweredOn) {
        command(PON);
        waitIdle();
        displaysPoweredOn = true;
    }
    DisplayPowerTimer = esp_timer_get_time();
    return 0;
}

void Epd::refresh()
{
    command(CDI, {(uint8_t)(firstRefresh ? 0x97 : 0xD7)});
    firstRefresh = false;
    command(DRF);
    waitIdle();
}

// A plane of the frame (frame.h), as the controller takes it: the frame's rows (each a column
// of the page, its top first) last to first, and a 0 bit for ink. In dark mode the levels are
// inverted, white for black and light gray for dark. Without a frame, a white page.
void Epd::sendPlane(uint8_t cmd, const unsigned char *frame, Plane plane)
{
    bool night = Device::getInstance().deviceSettings.nightMode;
    const int rowsAtOnce = (int)CHUNK / ROW_BYTES;
    command(cmd);
    for (int first = 0; first < ROWS; first += rowsAtOnce) {
        int rows = std::min(rowsAtOnce, ROWS - first);
        for (int r = 0; r < rows; r++) {
            uint8_t *out = chunk + r * ROW_BYTES;
            if (!frame) {
                memset(out, night ? 0x00 : 0xFF, ROW_BYTES);
                continue;
            }
            const unsigned char *low = frame + (ROWS - 1 - (first + r)) * ROW_BYTES;
            if (BOARD_ONE_PLANE) {
                // The frame is the plane: as drawn, or as the display list drew it again.
                for (int i = 0; i < ROW_BYTES; i++) out[i] = night ? low[i] : ~low[i];
                continue;
            }
            const unsigned char *high = low + PLANE_BYTES;
            for (int i = 0; i < ROW_BYTES; i++) {
                uint8_t l = low[i], h = high[i];
                if (night) { l = ~l; h = ~h; }
                uint8_t ink = plane == INK ? (h | l) : plane == BLACK ? (h & l) : plane == HIGH ? h : l;
                out[i] = ~ink;
            }
        }
        data(chunk, rows * ROW_BYTES);
    }
}

// The first pass: each pixel to black or white, the grays white. A full update flashes every
// pixel black, then white, then to its level; a turn drives only the pixels to change, from
// the ink the old plane holds.
void Epd::blackAndWhite(const unsigned char *frame, bool full, bool draft)
{
    if (full) {
        const int f = timing.flash;
        command(PLL, {NORMAL_CLOCK});
        table(0x20, {phase(GROUND, f), phase(GROUND, f), phase(GROUND, f)});
        for (bool oldInk : {false, true}) {
            table(tableFor(oldInk, false), {phase(TO_BLACK, f), phase(TO_WHITE, f), phase(GROUND, f)});
            table(tableFor(oldInk, true), {phase(TO_BLACK, f), phase(TO_WHITE, f), phase(TO_BLACK, f)});
        }
    } else {
        const int b = draft ? timing.draftBlack : timing.black, c = draft ? timing.draftClear : timing.clear;
        const int longest = std::max(b, c);
        command(PLL, {FAST_CLOCK});
        table(0x20, {phase(GROUND, longest)});
        table(tableFor(false, false), {phase(GROUND, longest)});
        table(tableFor(true, false), {phase(TO_WHITE, c), phase(GROUND, longest - c)});
        table(tableFor(false, true), {phase(TO_BLACK, b), phase(GROUND, longest - b)});
        table(tableFor(true, true), {phase(TO_BLACK, b), phase(GROUND, longest - b)});
    }
    if (BOARD_ONE_PLANE) {
        // Black alone, drawn again from the display list, then the frame as it was drawn.
        if (DisplayList::hasGrays()) replayPlane(frame, 3);
        sendPlane(DTM2, frame, BLACK);
        refresh();
        if (draft) sendPlane(DTM1, frame, BLACK);
        restorePlane(frame);
        return;
    }
    sendPlane(DTM2, frame, BLACK);
    refresh();
    // A draft leaves its grays white: the old plane, for the next pass, is its black.
    if (draft) sendPlane(DTM1, frame, BLACK);
}

// The frame drawn again at a threshold of ink (displayList.h), in dark mode at the inverse's:
// the inverted page's pixels at level t or darker are the page's lighter than 4 - t.
// The threshold the frame holds now: 1 as drawn.
static int frameThreshold = 1;

void Epd::replayPlane(const unsigned char *frame, int threshold)
{
    bool night = Device::getInstance().deviceSettings.nightMode;
    int t = night ? 4 - threshold : threshold;
    if (t == frameThreshold) return;
    DisplayList::replay(*Device::getInstance().renderer, const_cast<unsigned char *>(frame), t);
    frameThreshold = t;
}

// The frame as it was drawn, for drawing to go on in.
void Epd::restorePlane(const unsigned char *frame)
{
    if (frameThreshold == 1) return;
    DisplayList::replay(*Device::getInstance().renderer, const_cast<unsigned char *>(frame), 1);
    frameThreshold = 1;
}

// The second pass: from white, light and dark gray toward black for their frames, chosen by
// the high plane (old) and the low (new). A page without grays has none.
void Epd::grays(const unsigned char *frame)
{
    if (BOARD_ONE_PLANE) {
        // The old plane any ink, the new dark gray or black: light gray is old alone, and
        // takes the light frames; dark gray and black are both, and take the dark frames,
        // which leave black black. Any ink, sent last, is what the next update starts from.
        if (DisplayList::hasGrays()) {
            const int light = timing.light, dark = timing.dark, longest = std::max(light, dark);
            command(PLL, {FAST_CLOCK});
            table(0x20, {phase(GROUND, longest)});
            table(tableFor(false, false), {phase(GROUND, longest)});
            table(tableFor(true, false), {phase(TO_BLACK, light), phase(GROUND, longest - light)});
            table(tableFor(false, true), {phase(GROUND, longest)});
            table(tableFor(true, true), {phase(TO_BLACK, dark), phase(GROUND, longest - dark)});
            replayPlane(frame, 2);
            sendPlane(DTM2, frame, LOW);
            replayPlane(frame, 1);
            sendPlane(DTM1, frame, INK);
            refresh();
            restorePlane(frame);
        } else sendPlane(DTM1, frame, INK);
        oldKnown = true;
        return;
    }
    bool any = false;
    for (size_t i = 0; frame && i < PLANE_BYTES && !any; i++) any = frame[i] != frame[PLANE_BYTES + i];
    if (any) {
        const int light = timing.light, dark = timing.dark, longest = std::max(light, dark);
        command(PLL, {FAST_CLOCK});
        table(0x20, {phase(GROUND, longest)});
        table(tableFor(false, false), {phase(GROUND, longest)});
        table(tableFor(true, false), {phase(TO_BLACK, light), phase(GROUND, longest - light)});   // high, light gray
        table(tableFor(false, true), {phase(TO_BLACK, dark), phase(GROUND, longest - dark)});     // low, dark gray
        table(tableFor(true, true), {phase(GROUND, longest)});
        sendPlane(DTM1, frame, HIGH);
        sendPlane(DTM2, frame, LOW);
        refresh();
    }
    // What the next update starts from.
    sendPlane(DTM1, frame, INK);
    oldKnown = true;
}

void Epd::show(const unsigned char *frame, bool full, bool draft)
{
    Init();
    if (!oldKnown) full = true;
    int64_t from = esp_timer_get_time();
    blackAndWhite(frame, full, draft && !full);
    if (draft && !full) {
        draftedPage = frame;
        lastDraftAt = esp_timer_get_time();
    } else {
        grays(frame);
        draftedPage = nullptr;
    }
    DisplayPowerTimer = esp_timer_get_time();
    ESP_LOGI(TAG, "%s in %lld ms", full ? "full update" : draft ? "draft" : "turn",
             (long long)((esp_timer_get_time() - from) / 1000));
}

void Epd::DisplayPicture(bool isLeft, const UBYTE *page)
{
    if (!isLeft) return;
    lastLeftBuffer = page;
    updates++;
    briefHold = false;
    show(page, false, false);
}

void Epd::DisplayPictureBoth(const unsigned char *left, const unsigned char *right)
{
    lastLeftBuffer = left;
    lastRightBuffer = right;
    updates++;
    briefHold = false;
    bool full = chooseFullRefresh(true);
    if (full) {
        partialUpdatesRemaining = Device::getInstance().deviceSettings.displayRefresh;
        forcedFullRefresh = false;
    } else if (partialUpdatesRemaining > 0) partialUpdatesRemaining--;
    show(left, full, false);
}

void Epd::draftPicture(bool isLeft, const unsigned char *page)
{
    if (!isLeft) return;
    lastLeftBuffer = page;
    updates++;
    briefHold = false;
    show(page, false, true);
}

void Epd::finishDrafts()
{
    if (!draftedPage) return;
    Init();
    grays(draftedPage);
    draftedPage = nullptr;
    DisplayPowerTimer = esp_timer_get_time();
}

void Epd::forceRefresh()
{
    forcedFullRefresh = true;
    partialUpdatesRemaining = 0;
}

bool Epd::uiActive() const
{
    Device &device = Device::getInstance();
    return device.state == Device::State::Menu || device.reader->state == Reader::State::BookMarkMenu;
}

// As the Diptyx's driver chooses (Epd::chooseFullRefresh there).
bool Epd::chooseFullRefresh(bool sunlightApplies)
{
    Device &device = Device::getInstance();
    if (idleFullRefresh) return true;
    if (fullRefreshNext) {
        fullRefreshNext = false;
        idleRefreshPending = false;
        return true;
    }
    if (sunlightApplies && device.state != Device::State::Reading && device.deviceSettings.sunlightMode && device.deviceSettings.sunlightFullRefresh) return true;
    bool due = partialUpdatesRemaining == 0 && !(deferFullRefresh && !forcedFullRefresh);
    if (!uiActive()) {
        due = due || idleRefreshPending;
        if (due) idleRefreshPending = false;
        return due;
    }
    idleRefreshPending = true;
    if (due) {
        partialUpdatesRemaining = device.deviceSettings.displayRefresh;
        forcedFullRefresh = false;
    }
    return false;
}

void Epd::powerUpAhead()
{
    if (!displaysPoweredOn) Init();
}

int64_t Epd::holdUs() const
{
    if (briefHold) return 0;
    return uiActive() ? 10000000LL : 3000000LL;
}

// Powered down, the controller keeps its settings and planes; the next update powers it on.
void Epd::SleepBoth()
{
    if (!displaysPoweredOn) return;
    ESP_LOGI(TAG, "Shutting down the display...");
    command(POF);
    waitIdle();
    displaysPoweredOn = false;
}

// In deep sleep it keeps nothing: the next update resets and sets it up again.
void Epd::DeepSleep(bool isLeft)
{
    if (!isLeft) return;
    initSPI();
    SleepBoth();
    command(DSLP, {0xA5});
    panelUp = false;
    oldKnown = false;
    shutDownSPI();
}

void Epd::Clear(bool isLeft)
{
    if (!isLeft) return;
    Init();
    blackAndWhite(nullptr, true, false);
    sendPlane(DTM1, nullptr, INK);
    oldKnown = true;
    lastLeftBuffer = nullptr;
}

std::vector<Epd::PanelSetting> Epd::panelSettings()
{
    static const Timing d;
    Timing &t = timing;
    return {
        {"flash", &t.flash, d.flash, 1, 63},
        {"turnBlack", &t.black, d.black, 1, 63},
        {"clearBlack", &t.clear, d.clear, 1, 63},
        {"turnLight", &t.light, d.light, 1, 63},
        {"turnDark", &t.dark, d.dark, 1, 63},
        {"draftBlack", &t.draftBlack, d.draftBlack, 1, 63},
        {"draftClear", &t.draftClear, d.draftClear, 1, 63},
        {"uiRefreshKpx", &uiRefreshKpx, 418, 10, 10000},
    };
}

#endif // DIPTYX_BOARD_X3
