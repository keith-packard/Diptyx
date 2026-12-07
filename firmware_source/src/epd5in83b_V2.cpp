#include <stdlib.h>
#include "epd5in83b_V2.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "device.h"

static const char *TAG = "EPD";
// What partial updates must change before the interface cleans up as it goes idle: a
// quarter of a panel. Moving a menu's selection changes about 28,000 pixels, so a move or
// two leave the screen as it is, and a third cleans it up.
static const long IDLE_CLEANUP_PIXELS = 75000;

#define T1 20
#define T2 1
#define T3 0
#define T4 0

static const unsigned char lut_20_LUTC_partial[] = { 0x00, 0x14, 0x01, 0x00, 0x00, 0x01 };
static const unsigned char lut_21_LUTWW_partial[] = { 0x00, 0x14, 0x01, 0x00, 0x00, 0x01 };
static const unsigned char lut_22_LUTKW_partial[] = { 0x80, 0x14, 0x01, 0x00, 0x00, 0x01 };
static const unsigned char lut_23_LUTWK_partial[] = { 0x40, 0x14, 0x01, 0x00, 0x00, 0x01 };
static const unsigned char lut_24_LUTKK_partial[] = { 0x00, 0x14, 0x01, 0x00, 0x00, 0x01 };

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
    tmpBuf = (uint8_t *)heap_caps_malloc(width * height, MALLOC_CAP_DMA);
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
    ESP_LOGI(TAG, "e-Paper busy...");
    int idleTimer = 0;
    while (1) {
        //SendCommand(0x71);
        if (DigitalRead(busy_pin) == 1) break;
        DelayMs(20);
        idleTimer += 20;
        if(idleTimer>100000) //if we stay in idle for more than 10 seconds, something has gone wrong and we reset
        {
            Device::getInstance().errorBlinkLED(4);
            esp_restart();
        }
    }
    ESP_LOGI(TAG, "e-Paper ready.");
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
}

void Epd::Sleep(bool isLeft) {
    finishRefresh();
    activateDisplay(isLeft);
    SendCommand(0x02); // POWER_OFF
    WaitUntilIdle();
    displaysPoweredOn = false;
    shutDownSPI();
}

void Epd::SleepBoth() {
    finishRefresh();
    ESP_LOGI("EPD", "Shutting down displays...");
    activateDisplay(true);
    SendCommand(0x02); // POWER_OFF
    activateDisplay(false);
    SendCommand(0x02); // POWER_OFF
    WaitUntilIdleBoth();
    displaysPoweredOn = false;
    shutDownSPI();
}



void Epd::DeepSleep(bool isLeft) {
    finishRefresh();
    initSPI();
    DelayMs(10);
    activateDisplay(isLeft);
    SendCommand(0x02); // POWER_OFF
    WaitUntilIdle();
    SendCommand(0x07); // DEEP_SLEEP
    SendData(0xA5);
    shutDownSPI();
}



// The partial tables drive each pixel for PARTIAL_FRAMES frames (byte 1 of each row) at
// the panels' normal 50 Hz frame rate (PLL 0x07). While a held button repeats through a
// long list in an open menu or picker, which defer full refreshes, they use a faster
// frame rate and fewer frames, so an update takes about as long as the key repeat
// interval. This scrolls faster at the cost of contrast and ghosting, which the normal
// redraw on release and the full refresh on closing the menu clear. Part of each update's
// time is a fixed number of frames, which the faster frame rate shortens.
static const int PARTIAL_FRAMES = 0x14;
static const int NORMAL_PLL = 0x07;      // 50 Hz
static const int FAST_PLL = 0x0C;        // 100 Hz
static const int FAST_FRAME_MS = 10;
static const int MIN_FAST_FRAMES = 8;    // 80 ms of drive, as 4 frames at 50 Hz
static const int MAX_FAST_FRAMES = 40;

bool Epd::wantFastPartial() const
{
    Device &device = Device::getInstance();
    if (cleanupPartial) return false; // cleanups drive at normal length
    return deferFullRefresh && (fastRepeat || (device.buttonRepeating() && device.longList));
}

int Epd::wantedPartialFrames() const
{
    if (!wantFastPartial()) return PARTIAL_FRAMES;
    // Drive for about 60% of the interval, leaving the rest for the update's fixed frames.
    int frames = Device::getInstance().deviceSettings.repeatInterval * 6 / 10 / FAST_FRAME_MS;
    return std::max(MIN_FAST_FRAMES, std::min(MAX_FAST_FRAMES, frames));
}

// The table and frame rate the next update wants, as one number to compare with
// loadedPartialFrames.
int Epd::wantedPartialMode() const
{
    return wantedPartialFrames() + (wantFastPartial() ? 1000 : 0) + (cleanupPartial ? 2000 : 0);
}

void Epd::SetPartialLUT(void) {
    // Send partial update LUTs, with the frame count and rate the current updates want.
    int frames = wantedPartialFrames();
    const unsigned char *tables[] = {lut_20_LUTC_partial, lut_21_LUTWW_partial, lut_22_LUTKW_partial, lut_23_LUTWK_partial, lut_24_LUTKK_partial};
    if (cleanupPartial) {
        // Drive pixels staying white as if turning white, and staying black as if turning black.
        tables[1] = lut_22_LUTKW_partial;
        tables[4] = lut_23_LUTWK_partial;
    }
    for (int t = 0; t < 5; t++) {
        SendCommand(0x20 + t);
        for (int i = 0; i < sizeof(lut_20_LUTC_partial); ++i) SendData(i == 1 ? frames : tables[t][i]);
        for (int i = 0; i < 42 - sizeof(lut_20_LUTC_partial); ++i) SendData(0x00);
    }
    SendCommand(0x30); // PLL: the frame rate
    SendData(wantFastPartial() ? FAST_PLL : NORMAL_PLL);
    loadedPartialFrames = wantedPartialMode();
}

void Epd::SetFullLUT(void) {
    // Send full update LUTs
    SendCommand(0x20);
    for (int i = 0; i < sizeof(lut_20_LUTC_partial); ++i) SendData(lut_20_LUTC_full[i]);
    for (int i = 0; i < 42 - sizeof(lut_20_LUTC_partial); ++i) SendData(0x00);

    SendCommand(0x21);
    for (int i = 0; i < sizeof(lut_21_LUTWW_partial); ++i) SendData(lut_21_LUTWW_full[i]);
    for (int i = 0; i < 42 - sizeof(lut_21_LUTWW_partial); ++i) SendData(0x00);

    SendCommand(0x22);
    for (int i = 0; i < sizeof(lut_22_LUTKW_partial); ++i) SendData(lut_22_LUTKW_full[i]);
    for (int i = 0; i < 42 - sizeof(lut_22_LUTKW_partial); ++i) SendData(0x00);

    SendCommand(0x23);
    for (int i = 0; i < sizeof(lut_23_LUTWK_partial); ++i) SendData(lut_23_LUTWK_full[i]);
    for (int i = 0; i < 42 - sizeof(lut_23_LUTWK_partial); ++i) SendData(0x00);

    SendCommand(0x24);
    for (int i = 0; i < sizeof(lut_24_LUTKK_partial); ++i) SendData(lut_24_LUTKK_full[i]);
    for (int i = 0; i < 42 - sizeof(lut_24_LUTKK_partial); ++i) SendData(0x00);
}

void Epd::InitPartial(bool isLeft) {
    finishRefresh();
    activateDisplay(isLeft);
    Reset();

    initPhase1();
    DelayMs(10);
    WaitUntilIdle();
    initPhase2();  
    SetPartialLUT(); 

    //SetFullLUT();
    displaysPoweredOn = true;
    DisplayPowerTimer = esp_timer_get_time();
}

void Epd::InitPartialBoth() {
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
    SetPartialLUT();
    activateDisplay(false);
    initPhase2();
    SetPartialLUT();
    displaysPoweredOn = true;
    DisplayPowerTimer = esp_timer_get_time();
}

void Epd::InitNormal(bool isLeft) {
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

    SendCommand(0x06);
    SendData(0x17);
    SendData(0x17);
    SendData(0x3D);
    SendData(0x3C);

    SendCommand(0x30); // PLL: the frame rate; SetPartialLUT may change it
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
    finishRefresh();
    loadedPartialFrames = 0;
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
    unsigned char *&copy = shown[isLeft];
    if (!copy) copy = (unsigned char *)heap_caps_calloc(1, EPD_WIDTH * EPD_HEIGHT / 8, MALLOC_CAP_SPIRAM);
    if (copy && image) {
        for (size_t i = 0; i < EPD_WIDTH * EPD_HEIGHT / 8; i++) changedSinceCleanup += __builtin_popcount(copy[i] ^ image[i]);
        memcpy(copy, image, EPD_WIDTH * EPD_HEIGHT / 8);
    }
    updates++;
}

void Epd::DisplayPicture(bool isLeft, const UBYTE *blackimage) {
    finishRefresh();
    (isLeft ? lastLeftBuffer : lastRightBuffer) = blackimage;
    recordShown(isLeft, blackimage);
    initSPI();
    DelayMs(10);

    activateDisplay(isLeft);
    bool isFlipped = isLeft;

    if(partialUpdatesRemaining[isLeft]==0)
    {
        InitNormal(isLeft);
        partialUpdatesRemaining[isLeft] = 5;
    }
    else
    {
        InitPartial(isLeft);
        partialUpdatesRemaining[isLeft]--;
    }

    SendCommand(0x13);  // New image data for B/W panel
    sendScreenBuffer(blackimage,isFlipped);
    SendCommand(0x12);  // Display refresh
    startedRefresh(isLeft, !isLeft, false, After::SleepOne);
}

void Epd::sendScreenBuffer(const unsigned char *screenBuffer, bool isFlipped)
{
    size_t bufSize = width * height; // total bytes


    if(isFlipped)
    {    
        for (int j = 0; j < height; j++) {
            for (int i = 0; i < width; i++) {
                tmpBuf[i + j * width] = reverseByte(
                    screenBuffer[(width - 1 - i) + (height - 1 - j) * width]
                );
            }
        }
    }
    else
    {
        memcpy(tmpBuf,screenBuffer,bufSize);
    }

    if(Device::getInstance().deviceSettings.nightMode)
    {
        for (int j = 0; j < height; j++) {
            for (int i = 0; i < width; i++) {
                tmpBuf[i + j * width] = ~tmpBuf[i + j * width];
            }
        }
    }

    // Send the flipped buffer in one transaction
    DigitalWrite(dc_pin, 1);
    SpiTransfer(tmpBuf,cs_pin,bufSize*4); 
    SpiTransfer(tmpBuf+bufSize/2,cs_pin,bufSize*4);
}

bool Epd::uiActive() const
{
    Device &device = Device::getInstance();
    return device.state == Device::State::Menu || device.reader->state == Reader::State::BookMarkMenu;
}

// Whether this update refreshes fully. It does when the count of partial updates runs out
// or a full refresh was forced, unless full refreshes are deferred, and in sunlight mode
// outside books when its setting asks. While the interface is active, a full refresh that
// comes due is done as a cleanup partial update instead.
bool Epd::chooseFullRefresh(bool sunlightApplies)
{
    if (autoCleanup) { cleanupPartial = false; autoCleanup = false; }
    bool full = chooseFullOrCleanup(sunlightApplies);
    if (full || cleanupPartial) changedSinceCleanup = 0;
    return full;
}

// The choice itself; chooseFullRefresh also notes when every pixel is driven.
bool Epd::chooseFullOrCleanup(bool sunlightApplies)
{
    Device &device = Device::getInstance();
    if (idleFullRefresh) return true;
    if (fullRefreshNext) {
        fullRefreshNext = false;
        idleRefreshPending = false;
        return true;
    }
    if (sunlightApplies && device.state != Device::State::Reading && device.deviceSettings.sunlightMode && device.deviceSettings.sunlightFullRefresh) return true;
    bool due = partialUpdatesRemaining[true] == 0 && !(deferFullRefresh && !forcedFullRefresh);
    if (!uiActive()) {
        // The first update after the interface, such as a book page, takes the full refresh
        // the interface owes.
        due = due || idleRefreshPending;
        if (due) idleRefreshPending = false;
        return due;
    }
    idleRefreshPending = true;
    if (due) {
        cleanupPartial = autoCleanup = true;
        partialUpdatesRemaining[true] = device.deviceSettings.displayRefresh;
        forcedFullRefresh = forcedDoubleRefresh = false;
    }
    return false;
}

// Before the displays power down, clean up what partial updates in the interface left, with
// a cleanup update rather than a full refresh's flash. A few small changes, such as moving
// the selection once, leave too little to be worth it.
void Epd::refreshIdle()
{
    if (!idleRefreshPending || !uiActive() || !lastLeftBuffer || !lastRightBuffer) return;
    bool clean = changedSinceCleanup >= IDLE_CLEANUP_PIXELS;
    ESP_LOGI(TAG, "Idle: %ld pixels changed since the last cleanup%s", changedSinceCleanup, clean ? "; cleaning up" : "");
    if (!clean) return;
    cleanupPartial = true;
    DisplayPictureBoth(lastLeftBuffer, lastRightBuffer);
    cleanupPartial = false;
    idleRefreshPending = false;
}

// Record a refresh started on the left panel, the right, or both, and what is to follow it.
void Epd::startedRefresh(bool left, bool right, bool partial, After after)
{
    refreshInFlight = true;
    inFlightLeft = left;
    inFlightRight = right;
    inFlightPartial = partial;
    afterRefresh = after;
    if (synchronous) finishRefresh();
}

// Wait for the refresh in flight to finish, then do what was to follow it.
void Epd::finishRefresh()
{
    if (!refreshInFlight) return;
    refreshInFlight = false;
    if (inFlightLeft && inFlightRight) WaitUntilIdleBoth();
    else {
        activateDisplay(inFlightLeft);
        WaitUntilIdle();
    }
    if (inFlightPartial) SendCommand(0x92); // PARTIAL OUT
    After after = afterRefresh;
    afterRefresh = After::Nothing;
    if (after == After::SleepBoth) SleepBoth();
    else if (after == After::SleepOne) Sleep(inFlightLeft);
}

void Epd::forceRefresh(void)
{
    this->forcedFullRefresh = true;
    this->partialUpdatesRemaining[0] = 0;
    this->partialUpdatesRemaining[1] = 0;
}

void Epd::forceDoubleRefresh()
{
    this->forcedDoubleRefresh = true;
    this->forcedFullRefresh = true;
    this->partialUpdatesRemaining[0] = 0;
    this->partialUpdatesRemaining[1] = 0;
}

void Epd::DisplayPictureBoth(const unsigned char *leftScreenBuffer, const unsigned char *rightScreenBuffer)
{
    finishRefresh();
    lastLeftBuffer = leftScreenBuffer;
    lastRightBuffer = rightScreenBuffer;
    recordShown(true, leftScreenBuffer);
    recordShown(false, rightScreenBuffer);
    initSPI();
    DelayMs(10);

    DisplayPowerTimer = esp_timer_get_time();
    if(Device::getInstance().state!=Device::State::Menu && Device::getInstance().reader->state!=Reader::State::BookMarkMenu) quickMode = false;
    if(chooseFullRefresh(true))
    {
        InitNormalBoth();
        if(!forcedDoubleRefresh) partialUpdatesRemaining[true] = Device::getInstance().deviceSettings.displayRefresh;
        forcedDoubleRefresh = false;
        forcedFullRefresh = false;
        quickMode = false;
    }
    else if(quickMode==false || displaysPoweredOn == false || loadedPartialFrames != wantedPartialMode())
    {
        InitPartialBoth();
        if(partialUpdatesRemaining[true]>0) partialUpdatesRemaining[true]--;
        if(Device::getInstance().state==Device::State::Menu || Device::getInstance().reader->state==Reader::State::BookMarkMenu) quickMode = true;
    }
    else if(quickMode==true)
    {
        if(partialUpdatesRemaining[true]>0) partialUpdatesRemaining[true]--;
        if(Device::getInstance().state==Device::State::Menu || Device::getInstance().reader->state==Reader::State::BookMarkMenu) quickMode = true;
    }
    
    activateDisplay(true);
    SendCommand(0x13);  // New image data for B/W panel
    sendScreenBuffer(leftScreenBuffer,true);
    SendCommand(0x12);  // Display refresh

    activateDisplay(false);
    SendCommand(0x13);  // New image data for B/W panel
    sendScreenBuffer(rightScreenBuffer,false);
    SendCommand(0x12);  // Display refresh
    bool sleep = (Device::getInstance().state!=Device::State::Menu && Device::getInstance().reader->state!=Reader::State::BookMarkMenu) || Device::getInstance().deviceSettings.sunlightMode;
    startedRefresh(true, true, false, sleep ? After::SleepBoth : After::Nothing);
}




void Epd::DisplayPictureBoth(const unsigned char *leftScreenBuffer, const unsigned char *rightScreenBuffer,std::function<void()> callback )
{
    finishRefresh();
    lastLeftBuffer = leftScreenBuffer;
    lastRightBuffer = rightScreenBuffer;
    recordShown(true, leftScreenBuffer);
    recordShown(false, rightScreenBuffer);
    initSPI();
    DelayMs(10);

    if(chooseFullRefresh(true))
    {
        InitNormalBoth();
        if(!forcedDoubleRefresh) partialUpdatesRemaining[true] = Device::getInstance().deviceSettings.displayRefresh;
        forcedDoubleRefresh = false;
        forcedFullRefresh = false;
    }
    else
    {
        InitPartialBoth();
        if(partialUpdatesRemaining[true]>0) partialUpdatesRemaining[true]--;
    }
    activateDisplay(true);
    SendCommand(0x13);  // New image data for B/W panel
    sendScreenBuffer(leftScreenBuffer,true);
    SendCommand(0x12);  // Display refresh

    activateDisplay(false);
    SendCommand(0x13);  // New image data for B/W panel
    sendScreenBuffer(rightScreenBuffer,false);
    SendCommand(0x12);  // Display refresh
    callback(); // while the panels refresh
    startedRefresh(true, true, false, After::SleepBoth);
}




void Epd::WaitUntilIdleBoth(std::function<void()> callback)
{
    callback();
    int idleTimer = 0;
    while (1) {
        //SendCommand(0x71);
        if (DigitalRead(BUSY_PIN_LEFT) == 1 && DigitalRead(BUSY_PIN_RIGHT) == 1) break;
        DelayMs(20);
        idleTimer += 20;
        if(idleTimer>100000) //if we stay in idle for more than 10 seconds, something has gone wrong and we reset
        {
            Device::getInstance().errorBlinkLED(3);
            esp_restart();
        }
    }
    DelayMs(10);
    ESP_LOGI(TAG, "e-Papers ready.");
}



void Epd::WaitUntilIdleBoth(void)
{
    ESP_LOGI(TAG, "e-Papers busy...");
    int idleTimer = 0;
    while (1) {
        //SendCommand(0x71);
        if (DigitalRead(BUSY_PIN_LEFT) == 1 && DigitalRead(BUSY_PIN_RIGHT) == 1) break;
        DelayMs(20);
        idleTimer += 20;
        if(idleTimer>100000) //if we stay in idle for more than 10 seconds, something has gone wrong and we reset
        {
            Device::getInstance().errorBlinkLED(3);
            esp_restart();
        }
    }
    DelayMs(20);
    ESP_LOGI(TAG, "e-Papers ready.");
}


void Epd::DisplayPicturePartial(bool isLeft, const UBYTE *blackimage,
                                int partialMinX, int partialMinY,
                                int partialMaxX, int partialMaxY) {
    finishRefresh();
    (isLeft ? lastLeftBuffer : lastRightBuffer) = blackimage;
    recordShown(isLeft, blackimage);
    initSPI();
    DelayMs(10);

        DisplayPowerTimer = esp_timer_get_time();
         ESP_LOGI("display", "partial updates remaining: %d",partialUpdatesRemaining[true]);
    if(Device::getInstance().state!=Device::State::Menu && Device::getInstance().reader->state!=Reader::State::BookMarkMenu) quickMode = false;
    if(chooseFullRefresh(false))
    {
        InitNormalBoth();
        if(!forcedDoubleRefresh) partialUpdatesRemaining[true] = Device::getInstance().deviceSettings.displayRefresh;
        forcedDoubleRefresh = false;
        forcedFullRefresh = false;
        quickMode = false;
    }
    else if(quickMode==false || displaysPoweredOn == false || loadedPartialFrames != wantedPartialMode())
    {
        InitPartialBoth();
        if(partialUpdatesRemaining[true]>0) partialUpdatesRemaining[true]--;
        if(Device::getInstance().state==Device::State::Menu || Device::getInstance().reader->state==Reader::State::BookMarkMenu) quickMode = true;
    }
    else if(quickMode==true)
    {
        if(partialUpdatesRemaining[true]>0) partialUpdatesRemaining[true]--;
        if(Device::getInstance().state==Device::State::Menu || Device::getInstance().reader->state==Reader::State::BookMarkMenu) quickMode = true;
    }
    
    
    activateDisplay(isLeft);
    const bool isFlipped = isLeft;      // same rule as DisplayPicture
    const int pixelWidth  = width * 8;  // width = bytes/line
    const int pixelHeight = height;

    // ---- transform coordinates for 180° flip ----
    int partialMinY_new = EPD_HEIGHT - partialMaxX;
    int partialMaxY_new = EPD_HEIGHT - partialMinX;
    partialMinX = EPD_WIDTH - partialMaxY;
    partialMaxX = EPD_WIDTH - partialMinY;
    partialMinY = partialMinY_new;
    partialMaxY = partialMaxY_new;

    // ---- clamp to valid bounds ----
    if (partialMinX < 0) partialMinX = 0;
    if (partialMinY < 0) partialMinY = 0;
    if (partialMaxX >= pixelWidth)  partialMaxX = pixelWidth  - 1;
    if (partialMaxY >= pixelHeight) partialMaxY = pixelHeight - 1;
    if (partialMinX > partialMaxX || partialMinY > partialMaxY) return;

    // ---- align X to byte boundaries ----
    int x0 = partialMinX & ~7;
    int x1 = partialMaxX | 7;
    if (x1 >= pixelWidth) x1 = pixelWidth - 1;

    // ---- map to physical coords ----
    int physX0, physX1, physY0, physY1;
    if (!isFlipped) {
        physX0 = x0;                         physX1 = x1;
        physY0 = partialMinY;                physY1 = partialMaxY;
    } else {
        physX0 = (pixelWidth  - 1) - x1;     physX1 = (pixelWidth  - 1) - x0;
        physY0 = (pixelHeight - 1) - partialMaxY;
        physY1 = (pixelHeight - 1) - partialMinY;
    }

    // ---- enter partial mode & set window ----
    SendCommand(0x91); // PARTIAL IN
    SendCommand(0x90); // PARTIAL WINDOW
    SendData(physX0 >> 8); SendData(physX0 & 0xFF);
    SendData(physX1 >> 8); SendData(physX1 & 0xFF);
    SendData(physY0 >> 8); SendData(physY0 & 0xFF);
    SendData(physY1 >> 8); SendData(physY1 & 0xFF);
    SendData(0x01);

    // ---- Send the window a few kilobytes at a time, since DMA memory for a whole page
    // is often unavailable. ----
    const int nBytesPerLine = (physX1 - physX0 + 1) / 8;
    const int nLines        = (physY1 - physY0 + 1);
    const int chunkLines    = std::max(1, std::min(nLines, 4096 / nBytesPerLine));

    uint8_t *tmpBuf = (uint8_t *)heap_caps_malloc(chunkLines * nBytesPerLine, MALLOC_CAP_DMA);
    if (!tmpBuf) {
        ESP_LOGE("epd", "Out of memory in DisplayPicturePartial");
        SendCommand(0x92); // PARTIAL OUT
        return;
    }

    SendCommand(0x13); // write B/W RAM
    DigitalWrite(dc_pin, 1);
    for (int first = 0; first < nLines; first += chunkLines) {
        int lines = std::min(chunkLines, nLines - first);
        // ---- copy + flip into tmpBuf ----
        for (int line = 0; line < lines; ++line) {
            int yPhys = physY0 + first + line;
            if (!isFlipped) {
                int ySrc = yPhys;
                int xByteSrc0 = x0 / 8;
                memcpy(&tmpBuf[line * nBytesPerLine],
                       &blackimage[ySrc * width + xByteSrc0],
                       nBytesPerLine);
            } else {
                int ySrc = (pixelHeight - 1) - yPhys;
                int xByteSrcStart = x1 / 8;
                for (int k = 0; k < nBytesPerLine; ++k) {
                    UBYTE b = blackimage[ySrc * width + (xByteSrcStart - k)];
                    tmpBuf[line * nBytesPerLine + k] = reverseByte(b);
                }
            }
        }
        SpiTransfer(tmpBuf, cs_pin, lines * nBytesPerLine * 8); // length in bits
    }
    free(tmpBuf);

    // ---- refresh ----
    SendCommand(0x12); // REFRESH
    bool sleep = Device::getInstance().state!=Device::State::Menu && Device::getInstance().reader->state!=Reader::State::BookMarkMenu;
    startedRefresh(isLeft, !isLeft, true, sleep ? After::SleepBoth : After::Nothing);
}

void Epd::DisplayPicturePartialFast(bool isLeft, const UBYTE *blackimage,
                                    int partialMinX, int partialMinY,
                                    int partialMaxX, int partialMaxY) {
    finishRefresh();
    (isLeft ? lastLeftBuffer : lastRightBuffer) = blackimage;
    recordShown(isLeft, blackimage);
    initSPI();
    DelayMs(10);

    activateDisplay(isLeft);

    const bool isFlipped = isLeft;      // same rule as DisplayPicture
    const int pixelWidth  = width * 8;  // width = bytes/line
    const int pixelHeight = height;

    // ---- transform coordinates for 180° flip ----
    int partialMinY_new = EPD_HEIGHT - partialMaxX;
    int partialMaxY_new = EPD_HEIGHT - partialMinX;
    partialMinX = EPD_WIDTH - partialMaxY;
    partialMaxX = EPD_WIDTH - partialMinY;
    partialMinY = partialMinY_new;
    partialMaxY = partialMaxY_new;

    // ---- clamp to valid bounds ----
    if (partialMinX < 0) partialMinX = 0;
    if (partialMinY < 0) partialMinY = 0;
    if (partialMaxX >= pixelWidth)  partialMaxX = pixelWidth  - 1;
    if (partialMaxY >= pixelHeight) partialMaxY = pixelHeight - 1;
    if (partialMinX > partialMaxX || partialMinY > partialMaxY) return;

    // ---- align X to byte boundaries ----
    int x0 = partialMinX & ~7;
    int x1 = partialMaxX | 7;
    if (x1 >= pixelWidth) x1 = pixelWidth - 1;

    // ---- map to physical coords ----
    int physX0, physX1, physY0, physY1;
    if (!isFlipped) {
        physX0 = x0;                         physX1 = x1;
        physY0 = partialMinY;                physY1 = partialMaxY;
    } else {
        physX0 = (pixelWidth  - 1) - x1;     physX1 = (pixelWidth  - 1) - x0;
        physY0 = (pixelHeight - 1) - partialMaxY;
        physY1 = (pixelHeight - 1) - partialMinY;
    }

    // ---- enter partial mode & set window ----
    SendCommand(0x91); // PARTIAL IN
    SendCommand(0x90); // PARTIAL WINDOW
    SendData(physX0 >> 8); SendData(physX0 & 0xFF);
    SendData(physX1 >> 8); SendData(physX1 & 0xFF);
    SendData(physY0 >> 8); SendData(physY0 & 0xFF);
    SendData(physY1 >> 8); SendData(physY1 & 0xFF);
    SendData(0x01);

    // ---- Send the window a few kilobytes at a time, since DMA memory for a whole page
    // is often unavailable. ----
    const int nBytesPerLine = (physX1 - physX0 + 1) / 8;
    const int nLines        = (physY1 - physY0 + 1);
    const int chunkLines    = std::max(1, std::min(nLines, 4096 / nBytesPerLine));

    uint8_t *tmpBuf = (uint8_t *)heap_caps_malloc(chunkLines * nBytesPerLine, MALLOC_CAP_DMA);
    if (!tmpBuf) {
        ESP_LOGE("epd", "Out of memory in DisplayPicturePartial");
        SendCommand(0x92); // PARTIAL OUT
        return;
    }

    SendCommand(0x13); // write B/W RAM
    DigitalWrite(dc_pin, 1);
    for (int first = 0; first < nLines; first += chunkLines) {
        int lines = std::min(chunkLines, nLines - first);
        // ---- copy + flip into tmpBuf ----
        for (int line = 0; line < lines; ++line) {
            int yPhys = physY0 + first + line;
            if (!isFlipped) {
                int ySrc = yPhys;
                int xByteSrc0 = x0 / 8;
                memcpy(&tmpBuf[line * nBytesPerLine],
                       &blackimage[ySrc * width + xByteSrc0],
                       nBytesPerLine);
            } else {
                int ySrc = (pixelHeight - 1) - yPhys;
                int xByteSrcStart = x1 / 8;
                for (int k = 0; k < nBytesPerLine; ++k) {
                    UBYTE b = blackimage[ySrc * width + (xByteSrcStart - k)];
                    tmpBuf[line * nBytesPerLine + k] = reverseByte(b);
                }
            }
        }
        SpiTransfer(tmpBuf, cs_pin, lines * nBytesPerLine * 8); // length in bits
    }
    free(tmpBuf);

    // ---- refresh ----
    SendCommand(0x12); // REFRESH
    startedRefresh(isLeft, !isLeft, true, After::Nothing);
}
