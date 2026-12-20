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

// The panel driver began from Waveshare's Arduino driver for this panel
// (github.com/waveshareteam/e-Paper, Arduino/epd5in83b_V2/epd5in83b_V2.cpp), whose class,
// method names, and comments on the controller's commands it keeps.

#include "board.h"
#if !defined(DIPTYX_BOARD_X3)   // the Diptyx's panels; the X3's is epdUc8279.cpp
#include "allocation.h"
#include "esp_pm.h"
#include "profile.h"
#include "response.h"
#include "frame.h"
#include <stdlib.h>
#include "epd5in83b_V2.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "device.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

// The display task (beginJob): every update is recorded by the code that asks for it, then done
// here while that code goes on, so the panels' waits overlap with drawing the next pages.
static std::vector<uint8_t> jobOps;
static SemaphoreHandle_t jobReady, jobDone;
static bool jobInFlight = false;
static int jobDepth = 0;
// The panels whose gray pass the job last recorded may skip (bit 1 the left, 2 the right).
static uint8_t skippableInJob = 0;

static const char *TAG = "EPD";

// The planes are compared a word at a time: a byte loop loaded each byte alone and counted its
// changed pixels with __builtin_popcount, a library call on the S3 (no population count
// instruction) for every byte. Every plane is allocated whole, so word aligned.
typedef uint32_t __attribute__((__may_alias__)) Word;
static_assert(PLANE_BYTES % 4 == 0, "a plane is whole words");
static const size_t PLANE_WORDS = PLANE_BYTES / 4;
static inline const Word *words(const unsigned char *bytes) { return reinterpret_cast<const Word *>(bytes); }
static inline Word *words(unsigned char *bytes) { return reinterpret_cast<Word *>(bytes); }
static inline int bitCount(uint32_t v)
{
    v = v - ((v >> 1) & 0x55555555u);
    v = (v & 0x33333333u) + ((v >> 2) & 0x33333333u);
    return (int)((((v + (v >> 4)) & 0x0F0F0F0Fu) * 0x01010101u) >> 24);
}
// What the panels show, a frame for each (frame.h): the next turn's starting point. Null until
// an update has drawn the panel, whose next update is then full.
static unsigned char *grayShown[2] = {nullptr, nullptr};
// Whether each panel has been sent its page since the firmware started, so grayShown is what
// it shows; until then it still shows what it did before.
static bool grayKnown[2] = {false, false};
// A gray turn taking away inked pixels over more than this fraction of a panel (1/3) is a
// full update instead: an engraving's ink covers about 45% of a panel, a page of text's,
// gray edges and all, about 15%. Pictures, at 15 to 25%, are the reader's to judge, by
// their area (Reader::pictureRefresh).
static const int DENSE_INK = 3;

static const unsigned char lut_20_LUTC_full[] = {0x00,	0x1E,	0x1E, 	0x1E,	0x01,	0x01};
static const unsigned char lut_21_LUTWW_full[] = {0x60,	0x1E,	0x1E,	0x1E,	0x01,	0x01};
static const unsigned char lut_22_LUTKW_full[] = {0x60,	0x1E,	0x1E,	0x1E,	0x01,	0x01};
static const unsigned char lut_23_LUTWK_full[] = {0x64,	0x1E,	0x1E,	0x1E,	0x01,	0x01};
static const unsigned char lut_24_LUTKK_full[] = {0x24,	0x1E,	0x1E,	0x1E,	0x01,	0x01};


Epd::~Epd() {}

Epd::Epd() {
    reset_pin_left = RST_PIN_LEFT;
    dc_pin_left  = DC_PIN_LEFT;
    cs_pin_left  = CS_PIN_LEFT;
    busy_pin_left  = BUSY_PIN_LEFT;

    reset_pin_right = RST_PIN_RIGHT;
    dc_pin_right  = DC_PIN_RIGHT;
    cs_pin_right  = CS_PIN_RIGHT;
    busy_pin_right  = BUSY_PIN_RIGHT;

    width = EPD_WIDTH / 8;
    height = EPD_HEIGHT;
    // A frame goes to a panel a chunk at a time through this, as a whole frame of DMA memory
    // (38 KB of internal RAM, which Wi-Fi needs) was held for good.
    tmpBuf = (uint8_t *)heap_caps_malloc(SEND_CHUNK, MALLOC_CAP_DMA);
}

// A panel's busy line rising (its update done) gives busyEdge, so a wait ends as the update
// does. Polling every 20 ms, as before, overran each wait by 10 ms on average, and a turn
// waits two or three times.
static SemaphoreHandle_t busyEdge;

static void IRAM_ATTR busyInterrupt(void *)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(busyEdge, &woken);
    portYIELD_FROM_ISR(woken);
}

// Arm the interrupt on a busy line; initSPI's gpio_reset_pin disarms it, so each wait arms it
// again.
static void armBusy(gpio_num_t pin)
{
    static bool added[GPIO_NUM_MAX];
    if (!busyEdge) {
        busyEdge = xSemaphoreCreateBinary();
        gpio_install_isr_service(0);   // or already installed, for the buttons
    }
    gpio_set_intr_type(pin, GPIO_INTR_POSEDGE);
    if (!added[pin]) added[pin] = gpio_isr_handler_add(pin, busyInterrupt, nullptr) == ESP_OK;
    gpio_intr_enable(pin);
}

// A wait for one panel or both (second is GPIO_NUM_NC for one), woken by their busy lines and
// checking them every 10 ms besides; after 100 s the panels are taken to be stuck, and the
// device restarts after blinking `blinks` times.
static void waitIdle(gpio_num_t first, gpio_num_t second, int blinks)
{
    ESP_LOGD(TAG, "%s", second == GPIO_NUM_NC ? "e-Paper busy..." : "e-Papers busy...");
    auto idle = [&] { return EpdIf::DigitalRead(first) == 1 && (second == GPIO_NUM_NC || EpdIf::DigitalRead(second) == 1); };
    if (!idle()) {
        armBusy(first);
        if (second != GPIO_NUM_NC) armBusy(second);
        int64_t since = esp_timer_get_time();
        // An edge before the arming is seen by the check; one after it, by the semaphore.
        while (!idle()) {
            if (busyEdge) xSemaphoreTake(busyEdge, pdMS_TO_TICKS(10));
            else EpdIf::DelayMs(10);
            if (esp_timer_get_time() - since > 100000000LL) {
                Device::getInstance().errorBlinkLED(blinks);
                esp_restart();
            }
        }
        gpio_intr_disable(first);
        if (second != GPIO_NUM_NC) gpio_intr_disable(second);
    }
    ESP_LOGD(TAG, "%s", second == GPIO_NUM_NC ? "e-Paper ready." : "e-Papers ready.");
}

// Start recording a display job, after the one before has been done, so what the update
// decides from (what is shown, the panels' state) is settled. Jobs nest: the outermost
// beginJob and endJob bound the job.
void Epd::beginJob()
{
    if (xTaskGetCurrentTaskHandle() == EpdIf::displayTask) return;
    if (jobDepth++ > 0) return;
    int64_t waitFrom = esp_timer_get_time();
    bool inFlight = jobInFlight && uxSemaphoreGetCount(jobDone) == 0;
    waitJobs();
    if (inFlight) PROFILE_LOG(TAG, "timing: waited %lld ms for the panels' last update", (long long)((esp_timer_get_time() - waitFrom) / 1000));
    jobOps.clear();
    skippableInJob = 0;
    EpdIf::job = &jobOps;
}

// Hand the job recorded to the display task, which does it while the caller goes on.
void Epd::endJob()
{
    if (xTaskGetCurrentTaskHandle() == EpdIf::displayTask) return;
    if (--jobDepth > 0) return;
    EpdIf::job = nullptr;
    if (jobOps.empty()) return;
    if (!jobReady) {
        EpdIf::waitHook = waitIdle;
        jobReady = xSemaphoreCreateBinary();
        jobDone = xSemaphoreCreateBinary();
        if (!jobReady || !jobDone ||
            xTaskCreate([](void *) noexcept {
                // Awake while drawing: the panels' timing is the chip's.
                static esp_pm_lock_handle_t drawing;
                esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "display", &drawing);
                for (;;) {
                    xSemaphoreTake(jobReady, portMAX_DELAY);
                    esp_pm_lock_acquire(drawing);
                    int64_t from = esp_timer_get_time();
                    EpdIf::runJob(jobOps);
                    esp_pm_lock_release(drawing);
                    PROFILE_LOG(TAG, "timing: update done in %lld ms", (long long)((esp_timer_get_time() - from) / 1000));
                    Response::update(from, esp_timer_get_time(), EpdIf::lastSpiUs, EpdIf::lastBusyUs, EpdIf::lastRefreshed);
                    xSemaphoreGive(jobDone);
                    Device::wake();   // the main loop says "ready" once the panels show it
                }
            }, "display", 4096, nullptr, uxTaskPriorityGet(nullptr), &EpdIf::displayTask) != pdPASS) {
            ESP_LOGE(TAG, "No display task; updating in place");
            if (jobReady) vSemaphoreDelete(jobReady);
            jobReady = nullptr;
            EpdIf::runJob(jobOps);
            return;
        }
    }
    jobInFlight = true;
    xSemaphoreGive(jobReady);
}

// Wait until the display task has done the job it holds.
void Epd::waitJobs()
{
    if (!jobInFlight || xTaskGetCurrentTaskHandle() == EpdIf::displayTask) return;
    int64_t waitFrom = esp_timer_get_time();
    xSemaphoreTake(jobDone, portMAX_DELAY);
    Response::panelWait(waitFrom);
    jobInFlight = false;
    settleSkipped();
}

// A panel whose gray pass was skipped shows white where the grays were to be.
void Epd::settleSkipped()
{
    uint8_t bits = EpdIf::skipped;
    EpdIf::skipped = 0;
    for (bool isLeft : {true, false}) {
        if (!(bits & (isLeft ? 1 : 2)) || !grayPending[isLeft] || !grayShown[isLeft]) continue;
        unsigned char *shownPage = grayShown[isLeft];
        for (size_t i = 0; i < PLANE_BYTES; i++) {
            shownPage[i] &= ~grayPending[isLeft][i];
            shownPage[PLANE_BYTES + i] &= ~grayPending[isLeft][i];
        }
        graysOwed[isLeft] = true;
        ESP_LOGI(TAG, "%s panel's grays left for the next update", isLeft ? "left" : "right");
    }
}

void Epd::finishDrafts()
{
    finishRefresh();
    const unsigned char *left = draftedAny[1] ? draftPage[1] : nullptr;
    const unsigned char *right = draftedAny[0] ? draftPage[0] : nullptr;
    if (!left && !right) return;
    ESP_LOGD(TAG, "finishing the drafts in gray");
    bool deferred = deferFullRefresh;
    deferFullRefresh = true;
    Job job(*this);
    displayGray(left, right, false);
    deferFullRefresh = deferred;
}

void Epd::finishGrays()
{
    finishRefresh();
    const unsigned char *left = graysOwed[1] && intended[1] ? intended[1] : nullptr;
    const unsigned char *right = graysOwed[0] && intended[0] ? intended[0] : nullptr;
    graysOwed[0] = graysOwed[1] = false;
    if (!left && !right) return;
    // runGray copies the page into grayShown, so it is sent from a copy of its own.
    static unsigned char *copies[2] = {nullptr, nullptr};
    const unsigned char *pages[2] = {right, left};
    for (int side = 0; side < 2; side++) {
        if (!pages[side]) continue;
        if (!copies[side]) copies[side] = (unsigned char *)heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_SPIRAM);
        if (!copies[side]) return;
        memcpy(copies[side], pages[side], FRAME_BYTES);
        pages[side] = copies[side];
    }
    ESP_LOGI(TAG, "finishing the grays left");
    bool deferred = deferFullRefresh;
    deferFullRefresh = true;
    Job job(*this);
    displayGray(pages[1], pages[0], false);
    deferFullRefresh = deferred;
}

const unsigned char *Epd::shown(bool isLeft) const
{
    return grayShown[isLeft];
}

bool Epd::shownKnown(bool isLeft) const
{
    return grayKnown[isLeft];
}

bool Epd::updating() const
{
    return jobInFlight && uxSemaphoreGetCount(jobDone) == 0;
}

void Epd::activateDisplay(bool isLeft)
{
    if(isLeft)
    {
        reset_pin = reset_pin_left;
        dc_pin  = dc_pin_left;
        cs_pin  = cs_pin_left;
        busy_pin  = busy_pin_left; 
    }
    else
    {
        reset_pin = reset_pin_right;
        dc_pin  = dc_pin_right;
        cs_pin  = cs_pin_right;
        busy_pin  = busy_pin_right; 
    }
}

int Epd::Init(void) {
    finishRefresh();
    if (initSPI() != 0) {
        return -1;
    }
    InitNormalBoth();
    displaysPoweredOn = true;
    DisplayPowerTimer = esp_timer_get_time();
    return 0;
}

void Epd::SendCommand(unsigned char command) {
    DigitalWrite(dc_pin, 0);
    SpiTransfer(command,cs_pin);
}

void Epd::SendData(unsigned char data) {
    DigitalWrite(dc_pin, 1);
    SpiTransfer(data,cs_pin);
}

void Epd::WaitUntilIdle(void) {
    if (EpdIf::recording()) { EpdIf::recordWait(busy_pin, GPIO_NUM_NC, 4); return; }
    waitIdle(busy_pin, GPIO_NUM_NC, 4);
}

void Epd::Reset(void) {
    DigitalWrite(reset_pin, 0);
    DelayMs(10);
    DigitalWrite(reset_pin, 1);
    DelayMs(10);
}

UBYTE reverseByte(UBYTE b) {
    b = (b & 0xF0) >> 4 | (b & 0x0F) << 4;
    b = (b & 0xCC) >> 2 | (b & 0x33) << 2;
    b = (b & 0xAA) >> 1 | (b & 0x55) << 1;
    return b;
}


void Epd::Clear(bool isLeft) {
    finishRefresh();
    Job job(*this);
    initSPI();
    DelayMs(10);
    InitNormal(isLeft);
    activateDisplay(isLeft);
    SendCommand(0x13);  // Write new image data (B/W)
    for (int j = 0; j < height; j++) {
        for (int i = 0; i < width; i++) {
            SendData(0x00);  // All white (each bit = 1)
        }
    }

    SendCommand(0x12);  // Trigger display refresh
    WaitUntilIdle();
    if (grayShown[isLeft]) memset(grayShown[isLeft], 0, FRAME_BYTES);
    grayKnown[isLeft] = grayShown[isLeft] != nullptr;
}

void Epd::Sleep(bool isLeft) {
    finishRefresh();
    Job job(*this);
    activateDisplay(isLeft);
    SendCommand(0x02); // POWER_OFF
    WaitUntilIdle();
    displaysPoweredOn = false;
    panelUp[0] = panelUp[1] = false;
    shutDownSPI();
}

// The panels' boosters take about 150 ms to come up, which an update after the panels powered
// down waited out once its pages were sent. Started as a press is latched, they come up while
// the press is acted on; the power on is all the job does, so the update after it goes at
// once, its first pass's wait taking the boosters' rest.
void Epd::powerUpAhead()
{
    if (displaysPoweredOn || updating()) return;
    Job job(*this);
    initSPI();
    DelayMs(10);
    InitPartialBoth();
}

void Epd::SleepBoth() {
    finishRefresh();
    Job job(*this);
    powerOffBoth();
}

void Epd::powerOffBoth()
{
    ESP_LOGI("EPD", "Shutting down displays...");
    activateDisplay(true);
    SendCommand(0x02); // POWER_OFF
    activateDisplay(false);
    SendCommand(0x02); // POWER_OFF
    WaitUntilIdleBoth();
    displaysPoweredOn = false;
    panelUp[0] = panelUp[1] = false;
    shutDownSPI();
}



void Epd::DeepSleep(bool isLeft) {
    finishRefresh();
    {
    Job job(*this);
    initSPI();
    DelayMs(10);
    activateDisplay(isLeft);
    SendCommand(0x02); // POWER_OFF
    WaitUntilIdle();
    SendCommand(0x07); // DEEP_SLEEP
    SendData(0xA5);
    shutDownSPI();
    // Out of deep sleep only through a reset, which the next update's initialization does.
    displaysPoweredOn = false;
    panelUp[0] = panelUp[1] = false;
    }
    waitJobs(); // asleep before the chip is
}



// The panels' frame rate (PLL): 0x07 is 50 Hz, and each step up adds 10 Hz, to 0x0C at 100 Hz.
static const int NORMAL_PLL = 0x07;

void Epd::SetFullLUT(void) {
    // The full black-and-white tables, each a row of the controller's 42 bytes.
    const unsigned char *tables[] = {lut_20_LUTC_full, lut_21_LUTWW_full, lut_22_LUTKW_full, lut_23_LUTWK_full, lut_24_LUTKK_full};
    for (int t = 0; t < 5; t++) {
        SendCommand(0x20 + t);
        for (int i = 0; i < (int)sizeof(lut_20_LUTC_full); ++i) SendData(tables[t][i]);
        for (int i = 0; i < 42 - (int)sizeof(lut_20_LUTC_full); ++i) SendData(0x00);
    }
}

// The turns' initialization does not wait for the boosters to come up: the controller takes
// commands and data meanwhile, and each pass waits for it before refreshing, so the 160 ms
// of power-on overlap the first pass's sending.
extern int grayReflectance[2];
extern const int GRAY_REFLECTANCE_DEFAULT[2];
extern int pictureExponent, pictureDeadZone;
extern const int PICTURE_EXPONENT_DEFAULT, PICTURE_DEAD_ZONE_DEFAULT;

std::vector<Epd::PanelSetting> Epd::panelSettings()
{
    static const GrayTiming d;
    GrayTiming &t = grayTiming;
    return {
        {"fullHz", &t.fullHz, d.fullHz, 50, 100},
        {"flash", &t.flash, d.flash, 1, 255},
        {"fullLight", &t.full[0], d.full[0], 1, 255},
        {"fullDark", &t.full[1], d.full[1], 1, 255},
        {"fullLightBack", &t.full[2], d.full[2], 1, 255},
        {"fullDarkBack", &t.full[3], d.full[3], 1, 255},
        {"turnHz", &t.turnHz, d.turnHz, 50, 100},
        {"turnLight", &t.light, d.light, 1, 255},
        {"turnDark", &t.dark, d.dark, 1, 255},
        {"turnLightBack", &t.lightBack, d.lightBack, 0, 255},
        {"turnDarkBack", &t.darkBack, d.darkBack, 0, 255},
        {"turnBlack", &t.black, d.black, 1, 255},
        {"clearBlack", &t.clear, d.clear, 1, 255},
        {"clearGray", &t.clearGray, d.clearGray, 1, 255},
        {"draftBlack", &t.draftBlack, d.draftBlack, 1, 255},
        {"uiRefreshKpx", &uiRefreshKpx, 311, 10, 10000},
        {"draftClear", &t.draftClear, d.draftClear, 1, 255},
        {"ditherLight", &grayReflectance[0], GRAY_REFLECTANCE_DEFAULT[0], 0, 1000},
        {"ditherDark", &grayReflectance[1], GRAY_REFLECTANCE_DEFAULT[1], 0, 1000},
        {"pictureExponent", &pictureExponent, PICTURE_EXPONENT_DEFAULT, 0, 40},
        {"pictureDeadZone", &pictureDeadZone, PICTURE_DEAD_ZONE_DEFAULT, 0, 200},
    };
}

void Epd::InitPartial(bool isLeft) {
    panelUp[isLeft] = true;
    upNight[isLeft] = Device::getInstance().deviceSettings.nightMode;

    finishRefresh();
    activateDisplay(isLeft);
    Reset();

    initPhase1();
    initPhase2();
    displaysPoweredOn = true;
    DisplayPowerTimer = esp_timer_get_time();
}

void Epd::InitPartialBoth() {
    panelUp[0] = panelUp[1] = true;
    upNight[0] = upNight[1] = Device::getInstance().deviceSettings.nightMode;

    finishRefresh();
    activateDisplay(true);
    
    Reset();
    initPhase1();
   

    activateDisplay(false);
    Reset();
    initPhase1();

    activateDisplay(true);
    initPhase2();
    activateDisplay(false);
    initPhase2();
    displaysPoweredOn = true;
    DisplayPowerTimer = esp_timer_get_time();
}

void Epd::InitNormal(bool isLeft) {
    panelUp[isLeft] = true;
    upNight[isLeft] = Device::getInstance().deviceSettings.nightMode;

    finishRefresh();
    activateDisplay(isLeft);
    Reset();

    initPhase1();
    DelayMs(10);
    WaitUntilIdle();
    initPhase2();  
    SetFullLUT(); 
    displaysPoweredOn = true;
    DisplayPowerTimer = esp_timer_get_time();
}

void Epd::initPhase1()
{
   SendCommand(0x01); // POWER SETTING
   SendData(0x03);
   SendData(0x17); // VGH=20V,VGL=-20V
   SendData(0x3f); // VDH=15V
   SendData(0x3f); // VDL=-15V
    SendData(0x03);
	

    if(reset_pin == reset_pin_left)
    {
        SendCommand(0x82); // vcom_DC setting
        SendData(Device::getInstance().deviceSettings.vcomLeft);
    }
    else
    {    
        SendCommand(0x82); // vcom_DC setting
        SendData(Device::getInstance().deviceSettings.vcomRight);
    }

    SendCommand(0x06); // BOOSTER SOFT START: each phase's period, drive strength, and off time
    SendData(0x17);
    SendData(0x17);
    SendData(0x3D);
    SendData(0x3C);

    SendCommand(0x30); // PLL: the frame rate; gray updates may change it
    SendData(NORMAL_PLL);

    SendCommand(0x52); //changed, added 
    SendData(0x02);//CONSIDER CHANGING

    SendCommand(0xE3); //changed, added 
    SendData(0x88);//CONSIDER CHANGING

    SendCommand(0x41); //set temperature offset so it doesn't slow down to a crawl when it's a bit cold
    SendData(0x07);

    SendCommand(0x04); // POWER ON
    DelayMs(10);
}

void Epd::initPhase2()
{
    SendCommand(0x00); // PANEL SETTING
    SendData(0x3F);
    SendData(0x09);

    SendCommand(0x61); // TRES
    SendData(0x02);    // source 648
    SendData(0x88);
    SendData(0x01);    // gate 480
    SendData(0xE0);

    SendCommand(0x15);
    SendData(0x00);

    SendCommand(0x50); // VCOM AND DATA INTERVAL SETTING
    if(Device::getInstance().deviceSettings.nightMode) SendData(0x38);
    else SendData(0x18);
    SendData(0x07);

    SendCommand(0x60); // TCON SETTING
    SendData(0x22);
}

void Epd::InitNormalBoth() {
    panelUp[0] = panelUp[1] = true;
    upNight[0] = upNight[1] = Device::getInstance().deviceSettings.nightMode;

    finishRefresh();
    activateDisplay(true);
    
    Reset();
    initPhase1();
   

    activateDisplay(false);
    Reset();
    initPhase1();


    WaitUntilIdleBoth();

    activateDisplay(true);
    initPhase2();
    SetFullLUT();
    activateDisplay(false);
    initPhase2();
    SetFullLUT();

    displaysPoweredOn = true;
    DisplayPowerTimer = esp_timer_get_time();
}

void Epd::recordShown(bool isLeft, const unsigned char *image)
{
    (isLeft ? lastLeftBuffer : lastRightBuffer) = image;
    updates++;
    briefHold = false;
}

// A panel's update is a gray turn of that panel (runGray).
void Epd::DisplayPicture(bool isLeft, const UBYTE *blackimage) {
    finishRefresh();
    Job job(*this);
    recordShown(isLeft, blackimage);
    displayGray(isLeft ? blackimage : nullptr, isLeft ? nullptr : blackimage, false);
}

// Send a frame, rotated half a turn for a flipped panel and inverted in dark mode, a chunk of
// rows at a time through tmpBuf.
void Epd::sendScreenBuffer(const unsigned char *screenBuffer, bool isFlipped)
{
    sendScreenBuffer(screenBuffer, isFlipped, Device::getInstance().deviceSettings.nightMode);
}

void Epd::sendScreenBuffer(const unsigned char *screenBuffer, bool isFlipped, bool invert)
{
    const int rowBytes = (int)width, rowCount = (int)height;
    const int chunkRows = std::max(1, (int)SEND_CHUNK / rowBytes);
    DigitalWrite(dc_pin, 1);
    for (int first = 0; first < rowCount; first += chunkRows) {
        int rows = std::min(chunkRows, rowCount - first);
        for (int r = 0; r < rows; r++) {
            int j = first + r;
            uint8_t *out = tmpBuf + r * rowBytes;
            if (isFlipped) {
                const unsigned char *in = screenBuffer + (rowCount - 1 - j) * rowBytes;
                for (int i = 0; i < rowBytes; i++) out[i] = reverseByte(in[rowBytes - 1 - i]);
            }
            else memcpy(out, screenBuffer + j * rowBytes, rowBytes);
            if (invert)
                for (int i = 0; i < rowBytes; i++) out[i] = ~out[i];
        }
        SpiTransfer(tmpBuf, cs_pin, rows * rowBytes * 8); // length in bits
    }
}

bool Epd::uiActive() const
{
    Device &device = Device::getInstance();
    return device.state == Device::State::Menu || device.reader->state == Reader::State::BookMarkMenu;
}

// Whether this update of both panels is full. It is when the count of turns runs out or a
// full update was forced, unless full updates are deferred, and in sunlight mode outside
// books when its setting asks. While the interface is active, one that comes due is put
// off, owed to the first update after the interface (a book page).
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

// Wait for the display task to finish the last update.
void Epd::finishRefresh()
{
    waitJobs();
}

void Epd::forceRefresh(void)
{
    forcedFullRefresh = true;
    partialUpdatesRemaining = 0;
}

void Epd::DisplayPictureBoth(const unsigned char *leftScreenBuffer, const unsigned char *rightScreenBuffer)
{
    finishRefresh();
    Job job(*this);
    recordShown(true, leftScreenBuffer);
    recordShown(false, rightScreenBuffer);
    bool full = chooseFullRefresh(true);
    if (full) {
        partialUpdatesRemaining = Device::getInstance().deviceSettings.displayRefresh;
        forcedFullRefresh = false;
    } else if (partialUpdatesRemaining > 0) partialUpdatesRemaining--;
    displayGray(leftScreenBuffer, rightScreenBuffer, full);
}

void Epd::WaitUntilIdleBoth(std::function<void()> callback)
{
    callback();
    WaitUntilIdleBoth();
}



void Epd::WaitUntilIdleBoth(void)
{
    if (EpdIf::recording()) { EpdIf::recordWait(BUSY_PIN_LEFT, BUSY_PIN_RIGHT, 3); return; }
    waitIdle(BUSY_PIN_LEFT, BUSY_PIN_RIGHT, 3);
}


// Only the pixels that change are driven, so a window needs no handling of its own.
void Epd::DisplayPicturePartial(bool isLeft, const UBYTE *blackimage,
                                int partialMinX, int partialMinY,
                                int partialMaxX, int partialMaxY) {
    DisplayPicture(isLeft, blackimage);
}

void Epd::draftPicture(bool isLeft, const unsigned char *page)
{
    // Without a page known to be shown, a draft has nothing to go from: a gray turn instead.
    if (!grayShown[isLeft] || !grayKnown[isLeft]) {
        DisplayPicture(isLeft, page);
        return;
    }
    // A draft that drives no pixel need not wait for the update in flight: in a menu move the
    // other page's draft waited out this one's whole update (about 300 ms) to send nothing, and
    // held the next press as long. A pixel whose gray that update may yet skip (grayPending,
    // left white) counts as changed if it is to be on the black side.
    if (updating()) {
        uint32_t invert = Device::getInstance().deviceSettings.nightMode ? ~0u : 0;
        const Word *pg = words(page), *ph = pg + PLANE_WORDS;
        const Word *sg = words(grayShown[isLeft]), *sh = sg + PLANE_WORDS;
        const Word *pending = skippableInJob & (isLeft ? 1 : 2) && grayPending[isLeft] ? words(grayPending[isLeft]) : nullptr;
        uint32_t drives = 0, differ = 0;
        for (size_t i = 0; i < PLANE_WORDS && !drives; i++) {
            uint32_t want = pg[i] ^ invert, wantHigh = ph[i] ^ invert;
            drives = (want ^ sg[i]) | (pending ? want & pending[i] : 0);
            differ |= wantHigh ^ sh[i];
        }
        bool driven = drives != 0, differs = differ != 0;
        if (!driven) {
            recordShown(isLeft, page);
            if (!draftPage[isLeft]) draftPage[isLeft] = (unsigned char *)heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_SPIRAM);
            if (draftPage[isLeft]) memcpy(draftPage[isLeft], page, FRAME_BYTES);
            if (!intended[isLeft]) intended[isLeft] = (unsigned char *)heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_SPIRAM);
            if (intended[isLeft]) memcpy(intended[isLeft], page, FRAME_BYTES);
            draftedAny[isLeft] |= differs;
            lastDraftAt = esp_timer_get_time();
            return;
        }
    }
    finishRefresh();
    Job job(*this);
    recordShown(isLeft, page);
    static unsigned char *old = nullptr, *fresh = nullptr, *inverted = nullptr;
    if (!old) old = (unsigned char *)heap_caps_malloc(PLANE_BYTES, MALLOC_CAP_SPIRAM);
    if (!fresh) fresh = (unsigned char *)heap_caps_malloc(PLANE_BYTES, MALLOC_CAP_SPIRAM);
    if (!draftMask[isLeft]) draftMask[isLeft] = (unsigned char *)heap_caps_calloc(1, PLANE_BYTES, MALLOC_CAP_SPIRAM);
    if (!old || !fresh || !draftMask[isLeft]) return;
    if (!draftPage[isLeft]) draftPage[isLeft] = (unsigned char *)heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_SPIRAM);
    if (draftPage[isLeft]) memcpy(draftPage[isLeft], page, FRAME_BYTES);
    // The drafted page is now the one the panel is to show: grays owed from an update a press
    // cut short are finished to it (finishGrays), not to the page that update was drawing,
    // which put an in-book menu's selection back where it had been two presses before.
    if (!intended[isLeft]) intended[isLeft] = (unsigned char *)heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_SPIRAM);
    if (intended[isLeft]) memcpy(intended[isLeft], page, FRAME_BYTES);
    // In dark mode the levels are inverted here, as runGray inverts them.
    if (Device::getInstance().deviceSettings.nightMode) {
        if (!inverted) inverted = (unsigned char *)heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_SPIRAM);
        if (!inverted) return;
        for (size_t i = 0; i < 2 * PLANE_WORDS; i++) words(inverted)[i] = ~words(page)[i];
        page = inverted;
    }
    // Black for black and dark gray (the low plane), white for white and light gray. A pixel
    // already on the same side of that line is left; the others are driven to black or white
    // and recorded so, and marked for the next gray update.
    const Word *pg = words(page), *ph = pg + PLANE_WORDS;
    Word *sg = words(grayShown[isLeft]), *sh = sg + PLANE_WORDS, *mask = words(draftMask[isLeft]);
    Word *o = words(old), *f = words(fresh);
    bool ui = uiActive();
    uint32_t anyChanged = 0, anyDiffers = 0;
    long changedBits = 0;
    for (size_t i = 0; i < PLANE_WORDS; i++) {
        uint32_t want = pg[i];
        uint32_t changed = want ^ sg[i];
        uint32_t blacken = changed & want, whiten = changed & ~want;
        o[i] = whiten;
        f[i] = whiten | blacken;
        sg[i] = want;   // (sg & ~changed) | blacken
        sh[i] = (sh[i] & ~changed) | blacken;
        mask[i] |= changed;
        anyChanged |= changed;
        if (ui && changed) changedBits += bitCount(changed);
        // A gray level a draft leaves standing (a pixel on the same side whose level
        // differs) is the gray update's to set as well.
        anyDiffers |= ph[i] ^ sh[i];
    }
    uiChanged += changedBits;
    bool driven = anyChanged != 0, differs = anyDiffers != 0;
    draftedAny[isLeft] |= driven || differs;
    lastDraftAt = esp_timer_get_time();
    if (!driven) return;
    initSPI();
    bool powered = panelReady(isLeft);
    if (!powered) InitPartial(isLeft);
    activateDisplay(isLeft);
    DisplayPowerTimer = esp_timer_get_time();
    const GrayTiming &t = grayTiming;
    auto table = [&](unsigned char command, int frames, unsigned char level) {
        SendCommand(command);
        unsigned char row[6] = {(unsigned char)(frames ? level : 0x00), (unsigned char)std::max(frames, 1), 0x01, 0x00, 0x00, 0x01};
        for (unsigned char b : row) SendData(b);
        for (int i = 0; i < 42 - 6; i++) SendData(0x00);
    };
    SendCommand(0x30);
    SendData(NORMAL_PLL + (t.turnHz - 50) / 10);
    table(0x20, 0, 0);               // VCOM at ground
    table(0x21, 0, 0);               // undriven
    table(0x22, 0, 0);               // unused
    table(0x23, t.draftBlack, 0x40); // toward black
    table(0x24, t.draftClear, 0x80); // toward white
    SendCommand(0x10);
    sendScreenBuffer(old, isLeft, false);
    SendCommand(0x13);
    sendScreenBuffer(fresh, isLeft, false);
    if (!powered) WaitUntilIdle();   // the boosters up
    SendCommand(0x12);
    WaitUntilIdle();
}

bool Epd::panelReady(bool isLeft) const
{
    return panelUp[isLeft] && displaysPoweredOn && upNight[isLeft] == Device::getInstance().deviceSettings.nightMode;
}

// The panels stay powered a few seconds after an update, so the next comes without the
// reset and power-on; in the menus, the old ten seconds, as their updates come often.
int64_t Epd::holdUs() const
{
    if (briefHold) return 0;
    return uiActive() ? 10000000LL : 3000000LL;
}

const unsigned char *Epd::grayFrame(bool isLeft) const
{
    return grayShown[isLeft];
}


void Epd::displayGray(const unsigned char *left, const unsigned char *right, bool full)
{
    Job job(*this);
    runGray(left, right, full);
    // The panels stay powered after an update, so the next, coming soon, skips the reset and
    // power-on: the main loop powers them off once holdUs has passed without one. In
    // sunlight mode they are powered off at once, unless a button is held, as it repeats.
    Device &device = Device::getInstance();
    if (!device.buttonHeld() && device.deviceSettings.sunlightMode) powerOffBoth();
    DisplayPowerTimer = esp_timer_get_time();
}

void Epd::runGray(const unsigned char *left, const unsigned char *right, bool full)
{
    initSPI();
    DelayMs(10);
    DisplayPowerTimer = esp_timer_get_time();
    static unsigned char *old = nullptr, *fresh = nullptr;
    if (!old) old = (unsigned char *)heap_caps_malloc(PLANE_BYTES, MALLOC_CAP_SPIRAM);
    if (!fresh) fresh = (unsigned char *)heap_caps_malloc(PLANE_BYTES, MALLOC_CAP_SPIRAM);
    for (int side = 0; side < 2; side++)
        if (!grayShown[side]) {
            grayShown[side] = (unsigned char *)heap_caps_calloc(1, FRAME_BYTES, MALLOC_CAP_SPIRAM);
            full = true;
        }
    if (!old || !fresh || !grayShown[0] || !grayShown[1]) return;
    // A panel not sent a page since the firmware started shows what the last start left, not
    // grayShown's white: a turn would drive only the new page's ink over it, so its first
    // page is a full update. The boot splash used to be that update; it is drawn only
    // when loading is slow now.
    if ((left && !grayKnown[1]) || (right && !grayKnown[0])) full = true;
    // In dark mode each page's levels are inverted here, white for black and light gray for
    // dark: every pass below works from the levels the panels are to show, and sends its
    // planes as they are, since most are masks of the pixels to drive rather than pages.
    static unsigned char *inverted[2] = {nullptr, nullptr};
    if (Device::getInstance().deviceSettings.nightMode) {
        const unsigned char *given[2] = {right, left};
        for (int side = 0; side < 2; side++) {
            if (!given[side]) continue;
            if (!inverted[side]) inverted[side] = (unsigned char *)heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_SPIRAM);
            if (!inverted[side]) return;
            for (size_t i = 0; i < 2 * PLANE_WORDS; i++) words(inverted[side])[i] = ~words(given[side])[i];
        }
        if (left) left = inverted[1];
        if (right) right = inverted[0];
    }
    const GrayTiming &t = grayTiming;
    // Each table: one phase at a level (0x40 toward black, 0x80 toward white) for frames,
    // then a frame at ground.
    auto table = [&](unsigned char command, int frames, unsigned char level) {
        SendCommand(command);
        unsigned char row[6] = {(unsigned char)(frames ? level : 0x00), (unsigned char)std::max(frames, 1), 0x01, 0x00, 0x00, 0x01};
        for (unsigned char b : row) SendData(b);
        for (int i = 0; i < 42 - 6; i++) SendData(0x00);
    };
    auto tables = [&](int ww, unsigned char wwLevel, int kw, int wk, int kk, unsigned char kkLevel) {
        table(0x20, 0, 0);          // VCOM at ground
        table(0x21, ww, wwLevel);
        table(0x22, kw, 0x40);
        table(0x23, wk, 0x40);
        table(0x24, kk, kkLevel);
    };
    // A gray pulled toward black and back toward white for a few frames (lightBack,
    // darkBack) settles evenly, as the full update's grays do.
    auto pulled = [&](unsigned char command, int out, int back) {
        if (!back) return;
        SendCommand(command);
        unsigned char row[6] = {0x60, (unsigned char)std::max(out, 1), (unsigned char)back, 0x01, 0x00, 0x01};
        for (unsigned char b : row) SendData(b);
        for (int i = 0; i < 42 - 6; i++) SendData(0x00);
    };
    auto pass = [&](bool isLeft, const unsigned char *oldPlane, const unsigned char *newPlane) {
        activateDisplay(isLeft);
        SendCommand(0x10);
        sendScreenBuffer(oldPlane, isLeft, false);
        SendCommand(0x13);
        sendScreenBuffer(newPlane, isLeft, false);
        WaitUntilIdle();   // the boosters up, for a turn's first pass
        SendCommand(0x12);
    };
    // Either page may be null, for a panel left as it is.
    const unsigned char *pages[2] = {right, left};   // indexed by isLeft
    std::vector<bool> sides;
    for (bool isLeft : {true, false})
        if (pages[isLeft]) sides.push_back(isLeft);
    if (sides.empty()) return;
    auto waitSides = [&]() {
        if (sides.size() == 2) WaitUntilIdleBoth();
        else { activateDisplay(sides[0]); WaitUntilIdle(); }
    };
    // A turn that would take away dense ink, such as leaving an engraving or a large picture,
    // is a full update: a turn leaves a ghost of it. Text's ink covers far less of a panel.
    if (!full)
        for (bool isLeft : sides) {
            const Word *pg = words(pages[isLeft]), *ph = pg + PLANE_WORDS;
            const Word *sg = words(grayShown[isLeft]), *sh = sg + PLANE_WORDS;
            long leaving = 0;
            for (size_t i = 0; i < PLANE_WORDS; i++) {
                uint32_t changed = (pg[i] ^ sg[i]) | (ph[i] ^ sh[i]);
                leaving += bitCount(changed & (sg[i] | sh[i]));
            }
            if (leaving > (long)PLANE_BYTES * 8 / DENSE_INK) {
                ESP_LOGI(TAG, "gray turn leaves %ld inked pixels; updating fully", leaving);
                full = true;
            }
        }
    if (full) {
        // One refresh, each level choosing its table (the high plane as old data, the low as
        // new): first the black-and-white full waveform, black, then white, then black for
        // black and dark gray and held for white and light gray, every pixel driven alike in the
        // first two phases; then, in turn, light gray pulled toward black from white, dark gray
        // toward white from black, then each back a little the other way, which evens the
        // pixels out as Good Display's last pulses do, all else at ground in each phase. Good
        // Display's tables drive
        // neighboring pixels opposite ways at once, which a panel's source drivers could not
        // settle row to row under fine detail; here a pixel is driven at most against ground,
        // and each gray comes from the nearer of black and white.
        const int *f = grayTiming.full;   // light out, dark out, light back, dark back
        int flash = std::max(1, std::min(255, grayTiming.flash));
        auto row = [](unsigned char *t, int at, unsigned char levels, int a, int b, int c, int d) {
            unsigned char r[6] = {levels, (unsigned char)a, (unsigned char)b, (unsigned char)c, (unsigned char)d, 0x01};
            memcpy(t + 6 * at, r, 6);
        };
        static unsigned char one[5][42];
        memset(one, 0, sizeof one);
        row(one[0], 0, 0x00, flash, flash, flash, 0x01);       // VCOM at ground throughout
        row(one[0], 1, 0x00, f[0], f[1], f[2], f[3]);
        row(one[1], 0, 0x60, flash, flash, flash, 0x01);       // white: black, white, held
        row(one[1], 1, 0x00, f[0], f[1], f[2], f[3]);
        row(one[2], 0, 0x60, flash, flash, flash, 0x01);       // light gray: as white, then
        row(one[2], 1, 0x48, f[0], f[1], f[2], f[3]);       // toward black, and back
        row(one[3], 0, 0x64, flash, flash, flash, 0x01);       // dark gray: as black, then
        row(one[3], 1, 0x21, f[0], f[1], f[2], f[3]);       // toward white, and back
        row(one[4], 0, 0x64, flash, flash, flash, 0x01);       // black: black, white, black
        row(one[4], 1, 0x00, f[0], f[1], f[2], f[3]);
        if (sides.size() == 2) InitNormalBoth();
        else InitNormal(sides[0]);
        for (bool isLeft : sides) {
            activateDisplay(isLeft);
            for (int n = 0; n < 5; n++) {
                SendCommand(0x20 + n);
                for (int b = 0; b < 42; b++) SendData(one[n][b]);
            }
            SendCommand(0x30);
            SendData(NORMAL_PLL + (grayTiming.fullHz - 50) / 10);   // 10 Hz a step
            pass(isLeft, pages[isLeft] + PLANE_BYTES, pages[isLeft]);
        }
        waitSides();
        uiChanged = 0;   // every pixel driven
    } else {
        // A panel's drafted pixels are short of their levels: they are driven as if from the
        // opposite extreme, toward black from white, or toward white (then a gray) from black.
        static unsigned char *synth[2] = {nullptr, nullptr};
        for (bool isLeft : sides) {
            if (!draftedAny[isLeft] || !draftMask[isLeft]) continue;
            if (!synth[isLeft]) synth[isLeft] = (unsigned char *)heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_SPIRAM);
            if (!synth[isLeft]) continue;
            const Word *pg = words(pages[isLeft]), *ph = pg + PLANE_WORDS;
            const Word *wg = words(grayShown[isLeft]), *wh = wg + PLANE_WORDS, *mask = words(draftMask[isLeft]);
            Word *outg = words(synth[isLeft]), *outh = outg + PLANE_WORDS;
            for (size_t i = 0; i < PLANE_WORDS; i++) {
                // A drafted pixel to be black is sent as from white (both planes clear), and
                // any other as from black.
                uint32_t fromBlack = mask[i] & ~(pg[i] & ph[i]);
                outg[i] = (wg[i] & ~mask[i]) | fromBlack;
                outh[i] = (wh[i] & ~mask[i]) | fromBlack;
            }
            memcpy(grayShown[isLeft], synth[isLeft], FRAME_BYTES);
        }
        // A panel still up from an update moments ago is sent this one at once.
        bool up = true;
        for (bool isLeft : sides) up &= panelReady(isLeft);
        if (up) DisplayPowerTimer = esp_timer_get_time();
        else if (sides.size() == 2) InitPartialBoth();
        else InitPartial(sides[0]);
        // The turns' frame rate: 50 Hz, or 100 Hz for turns in half the time, half as strong.
        for (bool isLeft : sides) {
            activateDisplay(isLeft);
            SendCommand(0x30);
            SendData(NORMAL_PLL + (grayTiming.turnHz - 50) / 10);   // 10 Hz a step
        }
        // Pass 1, black and white together: pixels going black driven toward black, from
        // whatever level they were at, while pixels leaving black or a gray for white or a gray
        // are driven toward white, by as much as their old level needs (black clear frames,
        // either gray clearGray). So the new text replaces the old in one step, and only the
        // antialiasing's grays wait for pass 2. Clearing by the old level matters: driven
        // alike, grays came out whiter than white, and white pixels, driven at all, fell short
        // of black later, so the old page showed through. The controller tells three driven
        // classes from the undriven by the planes (high as old data, low as new), so the two
        // grays share one clearing time.
        bool toGray = false;
        bool ui = uiActive();
        for (bool isLeft : sides) {
            const Word *pg = words(pages[isLeft]), *ph = pg + PLANE_WORDS;
            const Word *sg = words(grayShown[isLeft]), *sh = sg + PLANE_WORDS;
            Word *o = words(old), *f = words(fresh);
            uint32_t grays = 0;
            long changedBits = 0;
            for (size_t i = 0; i < PLANE_WORDS; i++) {
                uint32_t changed = (pg[i] ^ sg[i]) | (ph[i] ^ sh[i]);
                uint32_t toBlack = pg[i] & ph[i];
                uint32_t fromBlack = sg[i] & sh[i];
                uint32_t fromGray = sg[i] ^ sh[i];
                uint32_t whitenBlack = changed & ~toBlack & fromBlack;   // both planes
                uint32_t whitenGray = changed & ~toBlack & fromGray;     // high only
                uint32_t blacken = changed & toBlack;                    // low only
                o[i] = whitenBlack | whitenGray;
                f[i] = whitenBlack | blacken;
                grays |= (pg[i] ^ ph[i]) & changed;
                if (ui && changed) changedBits += bitCount(changed);
            }
            toGray |= grays != 0;
            uiChanged += changedBits;
            activateDisplay(isLeft);
            table(0x20, 0, 0);
            table(0x21, 0, 0);
            table(0x22, t.clearGray, 0x80);
            table(0x23, t.black, 0x40);
            table(0x24, t.clear, 0x80);
            pass(isLeft, old, fresh);
        }
        // Pass 2: the pixels going to a gray, from white, each panel as soon as its first
        // pass is done.
        for (bool isLeft : sides) {
            if (!grayPending[isLeft]) grayPending[isLeft] = (unsigned char *)heap_caps_malloc(PLANE_BYTES, MALLOC_CAP_SPIRAM);
            if (grayPending[isLeft] && !toGray) memset(grayPending[isLeft], 0, PLANE_BYTES);
        }
        if (toGray)
            for (bool isLeft : sides) {
                const Word *pg = words(pages[isLeft]), *ph = pg + PLANE_WORDS;
                const Word *sg = words(grayShown[isLeft]), *sh = sg + PLANE_WORDS;
                Word *o = words(old), *f = words(fresh);
                Word *pending = grayPending[isLeft] ? words(grayPending[isLeft]) : nullptr;
                for (size_t i = 0; i < PLANE_WORDS; i++) {
                    uint32_t changed = (pg[i] ^ sg[i]) | (ph[i] ^ sh[i]);
                    uint32_t gray = changed & (pg[i] ^ ph[i]);
                    o[i] = ph[i] & gray;
                    f[i] = pg[i] & gray;
                    if (pending) pending[i] = gray;
                }
                activateDisplay(isLeft);
                WaitUntilIdle();
                // Skipped when the next screen is waiting: its text is shown, its grays wait.
                size_t skippable = EpdIf::beginSkippable(isLeft ? 1 : 2);
                skippableInJob |= isLeft ? 1 : 2;
                tables(0, 0, t.light, t.dark, 0, 0);
                pulled(0x22, t.light, t.lightBack);
                pulled(0x23, t.dark, t.darkBack);
                pass(isLeft, old, fresh);
                EpdIf::endSkippable(skippable);
            }
        waitSides();
    }
    // What the panels are to show, kept in case their grays are skipped; this update covers
    // any grays owed before it.
    for (bool isLeft : sides) {
        if (!intended[isLeft]) intended[isLeft] = (unsigned char *)heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_SPIRAM);
        if (intended[isLeft] && intended[isLeft] != pages[isLeft]) memcpy(intended[isLeft], pages[isLeft], FRAME_BYTES);
        graysOwed[isLeft] = false;
    }
    if (left) memcpy(grayShown[1], left, FRAME_BYTES);
    if (right) memcpy(grayShown[0], right, FRAME_BYTES);
    // A gray update, full or a turn, leaves every pixel at its level.
    for (bool isLeft : sides) {
        draftedAny[isLeft] = false;
        if (draftMask[isLeft]) memset(draftMask[isLeft], 0, PLANE_BYTES);
    }
    if (left) grayKnown[1] = true;
    if (right) grayKnown[0] = true;
    ESP_LOGI(TAG, "gray %s update", full ? "full" : "turn");
}

#endif // !DIPTYX_BOARD_X3
