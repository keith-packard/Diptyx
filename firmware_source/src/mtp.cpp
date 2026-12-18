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

#include "mtp.h"
#include "cardFs.h"
#include "device.h"
#include "ninep.h"
#include "SDCard.h"
#include "wifi.h"
#include <algorithm>
#include <atomic>
#include <deque>
#include <mutex>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "allocation.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tusb.h"
#include "device/usbd_pvt.h"

static const char *TAG = "MTP";
static const char *ROOT = "/sdcard";

// --- Codes (ISO 15740 and MTP 1.1) ---

enum : uint16_t {
    CONTAINER_COMMAND = 1, CONTAINER_DATA = 2, CONTAINER_RESPONSE = 3, CONTAINER_EVENT = 4,
    EVENT_OBJECT_ADDED = 0x4002, EVENT_OBJECT_REMOVED = 0x4003, EVENT_STORE_INFO_CHANGED = 0x400C,
    EVENT_OBJECT_INFO_CHANGED = 0x4007,
};

enum : uint16_t {
    OP_GET_DEVICE_INFO = 0x1001, OP_OPEN_SESSION = 0x1002, OP_CLOSE_SESSION = 0x1003,
    OP_GET_STORAGE_IDS = 0x1004, OP_GET_STORAGE_INFO = 0x1005, OP_GET_NUM_OBJECTS = 0x1006,
    OP_GET_OBJECT_HANDLES = 0x1007, OP_GET_OBJECT_INFO = 0x1008, OP_GET_OBJECT = 0x1009,
    OP_DELETE_OBJECT = 0x100B, OP_SEND_OBJECT_INFO = 0x100C, OP_SEND_OBJECT = 0x100D,
    OP_GET_DEVICE_PROP_DESC = 0x1014, OP_GET_DEVICE_PROP_VALUE = 0x1015, OP_MOVE_OBJECT = 0x1019,
    OP_GET_PARTIAL_OBJECT = 0x101B, OP_GET_PARTIAL_OBJECT_64 = 0x95C1,
    OP_GET_OBJECT_PROPS_SUPPORTED = 0x9801, OP_GET_OBJECT_PROP_DESC = 0x9802,
    OP_GET_OBJECT_PROP_VALUE = 0x9803, OP_SET_OBJECT_PROP_VALUE = 0x9804,
    OP_GET_OBJECT_PROP_LIST = 0x9805,
};

enum : uint16_t {
    RC_OK = 0x2001, RC_GENERAL_ERROR = 0x2002, RC_SESSION_NOT_OPEN = 0x2003,
    RC_OPERATION_NOT_SUPPORTED = 0x2005, RC_INCOMPLETE_TRANSFER = 0x2007,
    RC_INVALID_STORAGE_ID = 0x2008, RC_INVALID_OBJECT_HANDLE = 0x2009,
    RC_DEVICE_PROP_NOT_SUPPORTED = 0x200A, RC_STORE_FULL = 0x200C,
    RC_OBJECT_WRITE_PROTECTED = 0x200D, RC_ACCESS_DENIED = 0x200F,
    RC_NO_VALID_OBJECT_INFO = 0x2015, RC_DEVICE_BUSY = 0x2019, RC_INVALID_PARENT_OBJECT = 0x201A,
    RC_INVALID_PARAMETER = 0x201D, RC_SESSION_ALREADY_OPEN = 0x201E, RC_TRANSACTION_CANCELLED = 0x201F,
    RC_INVALID_OBJECT_PROP_CODE = 0xA801, RC_INVALID_OBJECT_PROP_VALUE = 0xA803,
    RC_SPECIFICATION_BY_GROUP_UNSUPPORTED = 0xA807, RC_SPECIFICATION_BY_DEPTH_UNSUPPORTED = 0xA808,
    RC_OBJECT_PROP_NOT_SUPPORTED = 0xA80A,
};

enum : uint16_t {
    FORMAT_UNDEFINED = 0x3000, FORMAT_ASSOCIATION = 0x3001, FORMAT_TEXT = 0x3004,
    FORMAT_JPEG = 0x3801, FORMAT_PNG = 0x380B,
};

enum : uint16_t {
    PROP_STORAGE_ID = 0xDC01, PROP_OBJECT_FORMAT = 0xDC02, PROP_PROTECTION_STATUS = 0xDC03,
    PROP_OBJECT_SIZE = 0xDC04, PROP_OBJECT_FILE_NAME = 0xDC07, PROP_DATE_CREATED = 0xDC08,
    PROP_DATE_MODIFIED = 0xDC09, PROP_PARENT_OBJECT = 0xDC0B, PROP_PERSISTENT_UID = 0xDC41,
    PROP_NAME = 0xDC44,
    DEVICE_PROP_BATTERY_LEVEL = 0x5001, DEVICE_PROP_FRIENDLY_NAME = 0xD402,
};

enum : uint16_t {
    TYPE_UINT8 = 0x0002, TYPE_UINT16 = 0x0004, TYPE_UINT32 = 0x0006, TYPE_UINT64 = 0x0008,
    TYPE_UINT128 = 0x000A, TYPE_STRING = 0xFFFF,
};

static const uint32_t STORAGE = 0x00010001;
static const uint32_t ROOT_HANDLE = 0xFFFFFFFF;  // "the root" in requests; 0 in ObjectInfo's parent

static const uint16_t OPERATIONS[] = {
    OP_GET_DEVICE_INFO, OP_OPEN_SESSION, OP_CLOSE_SESSION, OP_GET_STORAGE_IDS, OP_GET_STORAGE_INFO,
    OP_GET_NUM_OBJECTS, OP_GET_OBJECT_HANDLES, OP_GET_OBJECT_INFO, OP_GET_OBJECT, OP_DELETE_OBJECT,
    OP_SEND_OBJECT_INFO, OP_SEND_OBJECT, OP_GET_DEVICE_PROP_DESC, OP_GET_DEVICE_PROP_VALUE,
    OP_MOVE_OBJECT, OP_GET_PARTIAL_OBJECT, OP_GET_PARTIAL_OBJECT_64, OP_GET_OBJECT_PROPS_SUPPORTED,
    OP_GET_OBJECT_PROP_DESC, OP_GET_OBJECT_PROP_VALUE, OP_SET_OBJECT_PROP_VALUE, OP_GET_OBJECT_PROP_LIST,
};
static const uint16_t FORMATS[] = {FORMAT_UNDEFINED, FORMAT_ASSOCIATION, FORMAT_TEXT, FORMAT_JPEG, FORMAT_PNG};
static const uint16_t OBJECT_PROPS[] = {
    PROP_STORAGE_ID, PROP_OBJECT_FORMAT, PROP_PROTECTION_STATUS, PROP_OBJECT_SIZE, PROP_OBJECT_FILE_NAME,
    PROP_DATE_CREATED, PROP_DATE_MODIFIED, PROP_PARENT_OBJECT, PROP_PERSISTENT_UID, PROP_NAME,
};

// --- Transport ---
//
// As the 9P port's (ninep.cpp): transfers go through internal bounce buffers, since the
// controller's DMA reaches only internal RAM, and each waits for the class driver's transfer
// callback. A data phase whose length is a whole number of packets ends with a zero-length
// packet, as PTP over USB asks.

static const uint32_t PACKET = 64;
static const uint32_t CHUNK = 4096;

static uint8_t epOut, epIn, epEvent;
static std::atomic<uint32_t> generation;
static SemaphoreHandle_t received, sentSem;
static std::atomic<uint32_t> receivedBytes;
static uint8_t *rxBounce, *txBounce;
static volatile bool isAttached = false;
static volatile bool inTransaction = false;
static volatile bool cancelled = false;
static volatile int64_t lastRequestTime = 0;
static volatile bool dtr = false;     // CDC's DTR: the host has the port open (9P)
// The OUT endpoint's transfer, in one value that the USB task (driverXfer) and the serve
// task (Mtp::receive) each change whole: none armed, one armed, or the bytes one received,
// in rxBounce, not yet taken. Two flags let the serve task see a transfer finished before
// its bytes were recorded, arm the next into the same buffer, and lose the first's data.
static constexpr int32_t RX_IDLE = -2, RX_ARMED = -1;
static std::atomic<int32_t> rxState{RX_IDLE};
static volatile bool txBusy = false;   // a transfer started on the IN endpoint, not waited for
static volatile bool eventBusy = false;  // an event on the interrupt endpoint, not yet taken
static volatile bool idleWait = false;
   // the serve task waits for a command (events may go)
static uint8_t *eventBounce;
static TaskHandle_t serveTask;
static void sendEvents();

static void driverInit() {}

static void driverReset(uint8_t)
{
    epOut = epIn = epEvent = 0;
    dtr = false;
    rxState = RX_IDLE;
    txBusy = false;
    eventBusy = false;
    isAttached = false;
    Ninep::connectionReset();
    generation++;
    if (received) xSemaphoreGive(received);
    if (sentSem) xSemaphoreGive(sentSem);
    Device::wake();
}

static uint16_t driverOpen(uint8_t rhport, const tusb_desc_interface_t *itf, uint16_t maxLen)
{
    if (itf->bInterfaceClass != 0x06 || itf->bInterfaceSubClass != 0x01 || itf->bInterfaceProtocol != 0x01) return 0;
    uint16_t len = sizeof(tusb_desc_interface_t);
    const uint8_t *p = tu_desc_next(itf);
    for (int i = 0; i < itf->bNumEndpoints; i++) {
        while (tu_desc_type(p) != TUSB_DESC_ENDPOINT && len < maxLen) {
            len += tu_desc_len(p);
            p = tu_desc_next(p);
        }
        if (len >= maxLen) return 0;
        const tusb_desc_endpoint_t *ep = (const tusb_desc_endpoint_t *)p;
        if (!usbd_edpt_open(rhport, ep)) return 0;
        if (ep->bmAttributes.xfer == TUSB_XFER_INTERRUPT) epEvent = ep->bEndpointAddress;
        else if (tu_edpt_dir(ep->bEndpointAddress) == TUSB_DIR_IN) epIn = ep->bEndpointAddress;
        else epOut = ep->bEndpointAddress;
        len += tu_desc_len(p);
        p = tu_desc_next(p);
    }
    rxState = RX_IDLE;
    txBusy = false;
    generation++;
    if (received) xSemaphoreGive(received);
    return len;
}

// The Still Image class's requests: Cancel (0x64) ends the transaction in progress, and
// Get Device Status (0x67) tells the host whether one is (Windows asks after a cancel).
// And CDC's, as Linux's cdc_acm makes them of the interface when the host package binds it
// for 9P (the interface's CDC header descriptor lets it): the line coding is kept, and the
// control line state's DTR says whether the host has the port open, its 9P mount: when it
// falls, the 9P session ends, its files closed, as at a reset.
static uint8_t lineCoding[7] = {0x00, 0xC2, 0x01, 0x00, 0, 0, 8};  // 115200 8N1
static bool driverControl(uint8_t rhport, uint8_t stage, const tusb_control_request_t *request)
{
    if (request->bmRequestType_bit.type != TUSB_REQ_TYPE_CLASS || request->wIndex != Mtp::INTERFACE) return false;
    static uint8_t data[8];
    switch (request->bRequest) {
    case 0x20: // CDC Set Line Coding
    case 0x21: // CDC Get Line Coding
        if (stage == CONTROL_STAGE_SETUP) return tud_control_xfer(rhport, request, lineCoding, sizeof lineCoding);
        return true;
    case 0x22: // CDC Set Control Line State
        if (stage == CONTROL_STAGE_SETUP) {
            bool now = request->wValue & 1;
            if (dtr && !now) {
                generation++;  // the transfers waiting end, and the 9P session with them
                if (received) xSemaphoreGive(received);
                if (sentSem) xSemaphoreGive(sentSem);
                Ninep::connectionReset();
            }
            dtr = now;
            tud_control_status(rhport, request);
        }
        return true;
    case 0x64: // Cancel: its data is the cancellation code and the transaction's id
        if (stage == CONTROL_STAGE_SETUP) return tud_control_xfer(rhport, request, data, std::min<uint16_t>(request->wLength, 6));
        if (stage == CONTROL_STAGE_DATA) {
            cancelled = true;
            generation++;  // the transfers waiting end
            if (received) xSemaphoreGive(received);
            if (sentSem) xSemaphoreGive(sentSem);
        }
        return true;
    case 0x66: // Device Reset
        if (stage == CONTROL_STAGE_SETUP) {
            cancelled = true;
            tud_control_status(rhport, request);
        }
        return true;
    case 0x67: { // Get Device Status
        uint16_t code = inTransaction ? RC_DEVICE_BUSY : RC_OK;
        data[0] = 4; data[1] = 0; data[2] = code & 0xFF; data[3] = code >> 8;
        if (stage == CONTROL_STAGE_SETUP) return tud_control_xfer(rhport, request, data, std::min<uint16_t>(request->wLength, 4));
        return true;
    }
    default:
        return false;
    }
}

static bool driverXfer(uint8_t, uint8_t ep, xfer_result_t, uint32_t bytes)
{
    if (ep == epOut) {
        receivedBytes = bytes;
        rxState = (int32_t)bytes;
        xSemaphoreGive(received);
    } else if (ep == epIn) {
        xSemaphoreGive(sentSem);
    } else if (ep == epEvent) {
        eventBusy = false;
        xSemaphoreGive(received);   // the serve task sends the next
    }
    return true;
}

static const usbd_class_driver_t driver = {
    .name = "MTP",
    .init = driverInit,
    .deinit = nullptr,
    .reset = driverReset,
    .open = driverOpen,
    .control_xfer_cb = driverControl,
    .xfer_cb = driverXfer,
    .xfer_isr = nullptr,    // every transfer is finished in TinyUSB's task
    .sof = nullptr,
};

// TinyUSB's application drivers: this one alone, for the MTP interface (which carries 9P
// too); the console's port is TinyUSB's own CDC class.
extern "C" const usbd_class_driver_t *usbd_app_driver_get_cb(uint8_t *count)
{
    *count = 1;
    return &driver;
}

uint32_t Mtp::generation() { return ::generation; }

// Microsoft's OS descriptors (1.0), which tell Windows that the MTP interface wants its MTP
// driver: the OS string descriptor (index 0xEE) names a vendor request, which Windows then
// makes for the Extended Compat ID descriptor, giving interface 2 the compatible ID "MTP".
// Without them Windows may take the Still Image class for a camera. Windows remembers a
// device's answer by its vendor, product, and release number (bcdDevice), so a release
// that changes them raises the number.
static const uint8_t OS_VENDOR_CODE = 0x20;

extern "C" uint16_t const *tinyusb_os_string_descriptor(void)
{
    static const uint16_t descriptor[9] = {
        0x0312, 'M', 'S', 'F', 'T', '1', '0', '0', OS_VENDOR_CODE,
    };
    return descriptor;
}

extern "C" bool tud_vendor_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const *request)
{
    static const uint8_t compat[40] = {
        40, 0, 0, 0,                    // its length
        0x00, 0x01,                     // version 1.00
        0x04, 0x00,                     // the Extended Compat ID descriptor
        1,                              // one function section
        0, 0, 0, 0, 0, 0, 0,
        Mtp::INTERFACE, 1,              // the interface, and a reserved 1
        'M', 'T', 'P', 0, 0, 0, 0, 0,   // compatible ID
        0, 0, 0, 0, 0, 0, 0, 0,         // sub-compatible ID
        0, 0, 0, 0, 0, 0,
    };
    if (request->bRequest != OS_VENDOR_CODE || request->wIndex != 0x0004 ||
        request->bmRequestType_bit.direction != TUSB_DIR_IN) return false;
    if (stage == CONTROL_STAGE_SETUP) return tud_control_xfer(rhport, request, (void *)compat, std::min<uint16_t>(request->wLength, sizeof compat));
    return true;
}
bool Mtp::attached() { return isAttached; }
int64_t Mtp::lastRequest() { return lastRequestTime; }

// Receive one transfer of at most want bytes (a multiple of PACKET); it ends early with a
// short packet. Returns the bytes received, or -1 when the bus was reset or the host
// cancelled.
// A transfer armed on the OUT endpoint stays armed when its reader gives up (the host
// closing the 9P port, or cancelling): TinyUSB cannot cancel it, and the next data, the next
// session's, completes it. So it is remembered (rxState), and what it received is held
// until a receive takes it, rather than another being armed and the data lost: a
// mount after an unmount waited forever for the reply to a Tversion that had gone there.
// A bus reset or configuration cancels transfers, and clears both.
// Arm a transfer on the OUT endpoint if none is armed or held: false when it could not be.
// The state is set armed before the transfer starts, so its finishing, which records its
// bytes, comes after.
static bool armOut(uint32_t want, uint32_t gen)
{
    for (;;) {
        if (gen != ::generation || !epOut) return false;
        if (rxState.load() != RX_IDLE) return true;
        if (usbd_edpt_claim(0, epOut)) break;
        vTaskDelay(1);
    }
    xSemaphoreTake(received, 0);
    int32_t idle = RX_IDLE;
    if (!rxState.compare_exchange_strong(idle, RX_ARMED)) {   // a reset or configuration came
        usbd_edpt_release(0, epOut);
        return true;
    }
    bool ok = usbd_edpt_xfer(0, epOut, rxBounce, want, false);
    usbd_edpt_release(0, epOut);
    if (!ok) rxState = RX_IDLE;
    return ok;
}

int32_t Mtp::receive(uint8_t *dst, uint32_t want, uint32_t gen)
{
    for (;;) {
        if (gen != ::generation || !epOut) return -1;
        int32_t held = rxState.load();
        if (held >= 0) {
            // Nothing is armed while bytes are held, so the buffer is still.
            int32_t n = std::min<int32_t>(held, want);
            memcpy(dst, rxBounce, n);
            if (held > n) memmove(rxBounce, rxBounce + n, held - n);
            rxState = held > n ? held - n : RX_IDLE;
            return n;
        }
        if (held == RX_IDLE && !armOut(want, gen)) return -1;
        // Waiting for a command, the serve task sends the events the card's changes made;
        // a change, or the last event's going, wakes it.
        if (idleWait) sendEvents();
        // Without USB power no host can send, and a timeout would wake the chip from light
        // sleep each second; the bus reset of the next connection gives received.
        xSemaphoreTake(received, gpio_get_level(GPIO_NUM_16) ? pdMS_TO_TICKS(1000) : portMAX_DELAY);
    }
}

// Arm the next receive's transfer now, so the host may send while the caller writes what
// it has to the card (receiveData); the next receive takes it.
bool Mtp::arm(uint32_t want, uint32_t gen)
{
    return armOut(want, gen);
}

// Sending is started and waited for apart, so a data phase reads its next piece from the
// card while this one goes out (DataOut): sendStart waits for the transfer before it,
// copies the piece to the bounce buffer, and starts it; sendWait waits for it.
bool Mtp::sendWait(uint32_t gen)
{
    if (!txBusy) return gen == ::generation;
    while (xSemaphoreTake(sentSem, pdMS_TO_TICKS(2000)) != pdTRUE)
        if (gen != ::generation) return false;
    txBusy = false;
    return gen == ::generation;
}

bool Mtp::sendStart(const uint8_t *src, uint32_t n, uint32_t gen)
{
    if (!sendWait(gen)) return false;
    memcpy(txBounce, src, n);
    for (;;) {
        if (gen != ::generation || !epIn) return false;
        if (usbd_edpt_claim(0, epIn)) break;
        vTaskDelay(1);
    }
    xSemaphoreTake(sentSem, 0);
    bool ok = usbd_edpt_xfer(0, epIn, txBounce, n, false);
    usbd_edpt_release(0, epIn);
    if (ok) txBusy = true;
    return ok;
}

bool Mtp::send(const uint8_t *src, uint32_t n, uint32_t gen)
{
    return sendStart(src, n, gen) && sendWait(gen);
}

// --- Containers ---
//
// In an unnamed namespace, as ninep.cpp has types of the same names (Out, In): with inline
// methods, two such classes are one to the linker, and one file's would run on the other's.
namespace {

struct Out {
    std::vector<uint8_t> b;
    void u8(uint8_t v) { b.push_back(v); }
    void u16(uint16_t v) { u8(v); u8(v >> 8); }
    void u32(uint32_t v) { u16(v); u16(v >> 16); }
    void u64(uint64_t v) { u32(v); u32(v >> 32); }
    // A PTP string: a count of UTF-16 units with the terminating null, then the units; an
    // empty string is a count of 0.
    void str(const std::string &s)
    {
        std::vector<uint16_t> units;
        for (size_t i = 0; i < s.size();) {
            uint32_t c = (unsigned char)s[i];
            int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
            c &= extra == 3 ? 0x07 : extra == 2 ? 0x0F : extra == 1 ? 0x1F : 0x7F;
            i++;
            for (int k = 0; k < extra && i < s.size(); k++, i++) c = c << 6 | ((unsigned char)s[i] & 0x3F);
            if (c >= 0x10000) {
                c -= 0x10000;
                units.push_back(0xD800 | (c >> 10));
                units.push_back(0xDC00 | (c & 0x3FF));
            } else {
                units.push_back(c);
            }
            if (units.size() >= 254) break;
        }
        if (units.empty()) { u8(0); return; }
        u8(units.size() + 1);
        for (uint16_t u : units) u16(u);
        u16(0);
    }
    void array16(const uint16_t *v, size_t n) { u32(n); for (size_t i = 0; i < n; i++) u16(v[i]); }
    void array32(const std::vector<uint32_t> &v) { u32(v.size()); for (uint32_t x : v) u32(x); }
};

struct In {
    const uint8_t *p, *end;
    bool ok = true;
    uint8_t u8() { if (p + 1 > end) { ok = false; return 0; } return *p++; }
    uint16_t u16() { uint16_t v = u8(); return v | u8() << 8; }
    uint32_t u32() { uint32_t v = u16(); return v | (uint32_t)u16() << 16; }
    std::string str()
    {
        int count = u8();
        std::string s;
        for (int i = 0; i < count && ok; i++) {
            uint32_t c = u16();
            if (c >= 0xD800 && c < 0xDC00 && i + 1 < count) {
                uint32_t low = u16();
                i++;
                c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
            }
            if (!c) break;
            if (c < 0x80) s += (char)c;
            else if (c < 0x800) { s += (char)(0xC0 | c >> 6); s += (char)(0x80 | (c & 0x3F)); }
            else if (c < 0x10000) { s += (char)(0xE0 | c >> 12); s += (char)(0x80 | (c >> 6 & 0x3F)); s += (char)(0x80 | (c & 0x3F)); }
            else { s += (char)(0xF0 | c >> 18); s += (char)(0x80 | (c >> 12 & 0x3F)); s += (char)(0x80 | (c >> 6 & 0x3F)); s += (char)(0x80 | (c & 0x3F)); }
        }
        return s;
    }
};

struct Command {
    uint16_t code;
    uint32_t transaction;
    uint32_t params[5];
    int count;
};

} // namespace

static uint32_t gen;  // the connection the transaction runs in

static void put32(uint8_t *b, uint32_t v) { b[0] = v; b[1] = v >> 8; b[2] = v >> 16; b[3] = v >> 24; }
static void put16(uint8_t *b, uint16_t v) { b[0] = v; b[1] = v >> 8; }

// A data phase to the host, streamed: begin with its total length (header included in the
// container's length), then send its bytes in any pieces.
static uint8_t *dataBuf;  // CHUNK bytes in PSRAM

namespace {
struct DataOut {
    uint64_t total, sent = 0;
    uint8_t *buf = dataBuf;
    uint32_t have = 0;
    bool ok = true;
    bool flush()
    {
        if (!have || !ok) return ok;
        ok = Mtp::sendStart(buf, have, gen);   // the buffer is free again at once
        sent += have;
        have = 0;
        return ok;
    }
    void begin(uint16_t code, uint32_t transaction, uint64_t length)
    {
        total = 12 + length;
        put32(buf, total > 0xFFFFFFFF ? 0xFFFFFFFF : (uint32_t)total);
        put16(buf + 4, CONTAINER_DATA);
        put16(buf + 6, code);
        put32(buf + 8, transaction);
        have = 12;
    }
    void write(const uint8_t *p, size_t n)
    {
        while (n && ok) {
            size_t take = std::min<size_t>(n, CHUNK - have);
            memcpy(buf + have, p, take);
            have += take; p += take; n -= take;
            if (have == CHUNK) flush();
        }
    }
    bool end()
    {
        flush();
        if (ok && total % PACKET == 0) ok = Mtp::send(buf, 0, gen);
        else if (ok) ok = Mtp::sendWait(gen);
        return ok;
    }
};
} // namespace

static bool sendData(const Command &c, const Out &o)
{
    DataOut d;
    d.begin(c.code, c.transaction, o.b.size());
    d.write(o.b.data(), o.b.size());
    return d.end();
}

static bool respond(const Command &c, uint16_t code, std::initializer_list<uint32_t> params = {})
{
    uint8_t b[32];
    uint32_t n = 12 + 4 * params.size();
    put32(b, n);
    put16(b + 4, CONTAINER_RESPONSE);
    put16(b + 6, code);
    put32(b + 8, c.transaction);
    int i = 0;
    for (uint32_t p : params) put32(b + 12 + 4 * i++, p);
    return Mtp::send(b, n, gen);
}

// A data phase from the host: its container's header, then its bytes, which a callback
// takes as they arrive (or which are dropped once it returns false: the host must still be
// read to the end of the phase). A transfer ends full, or at a short or zero-length packet;
// a phase that is a whole number of packets long is ended by a zero-length one.
static uint8_t *rxData;  // CHUNK bytes in PSRAM
template <typename Take>

static bool receiveData(uint64_t &length, Take take)
{
    int32_t n = Mtp::receive(rxData, CHUNK, gen);
    if (n < 12) return false;
    uint32_t total = rxData[0] | rxData[1] << 8 | rxData[2] << 16 | (uint32_t)rxData[3] << 24;
    if (rxData[4] != CONTAINER_DATA) return false;
    bool open = total == 0xFFFFFFFF;  // longer than 4 GB: until a short packet
    uint64_t got = n;                 // bytes of the container, its header's included
    bool ended = (uint32_t)n < CHUNK;
    // Each next transfer is armed before what came is written to the card, so the host
    // sends while the card writes.
    auto next = [&]() -> uint32_t {
        if (ended || (!open && got >= total)) return 0;
        uint32_t want = open ? CHUNK : std::min<uint64_t>(CHUNK, (total - got + PACKET - 1) / PACKET * PACKET);
        return Mtp::arm(want, gen) ? want : 0;
    };
    uint32_t want = next();
    bool keep = take(rxData + 12, n - 12);
    while (want) {
        n = Mtp::receive(rxData, want, gen);
        if (n < 0) return false;
        got += n;
        ended = (uint32_t)n < want;
        want = next();
        if (keep && n) keep = take(rxData, n);
    }
    if (gen != ::generation) return false;
    if (!ended && !open && total % PACKET == 0 && Mtp::receive(rxData, PACKET, gen) < 0) return false;
    length = got - 12;
    return true;
}

// --- Objects ---
//
// A handle is a file or folder's index in objects, plus one, given out as folders are
// listed (or objects made) and kept for the session; a removed object's entry is emptied.

namespace {
struct Object {
    std::string path;
    uint32_t parent;  // its folder's handle, 0 at the top
    bool dir;
    // Its size and time as its folder's listing read them, in one pass: a stat for each
    // searches the folder from its start, and a folder of 570 fonts took longer than a host
    // waits. Read again at each listing, and dropped when MTP writes the file.
    bool known = false;
    uint64_t size = 0;
    time_t modified = 0;
};
} // namespace
static std::vector<Object> objects;
static std::unordered_map<std::string, uint32_t> byPath;
static bool sessionOpen = false;

static std::string keyOf(const std::string &path)
{
    std::string key(path);
    for (char &c : key) c = tolower((unsigned char)c);
    return key;
}

static uint32_t handleFor(const std::string &path, uint32_t parent, bool dir)
{
    auto found = byPath.find(keyOf(path));
    if (found != byPath.end()) {
        Object &o = objects[found->second - 1];
        o.path = path;
        o.parent = parent;
        o.dir = dir;
        return found->second;
    }
    objects.push_back({path, parent, dir});
    uint32_t handle = objects.size();
    byPath[keyOf(path)] = handle;
    return handle;
}

static Object *objectOf(uint32_t handle)
{
    if (handle == 0 || handle > objects.size() || objects[handle - 1].path.empty()) return nullptr;
    return &objects[handle - 1];
}

static void forget(uint32_t handle)
{
    Object *o = objectOf(handle);
    if (!o) return;
    byPath.erase(keyOf(o->path));
    o->path.clear();
}

static std::string nameOf(const std::string &path)
{
    return path.substr(path.find_last_of('/') + 1);
}

static std::string folderOf(const std::string &path)
{
    return path.substr(0, path.find_last_of('/'));
}

// A folder's path from a request's parent: 0 and 0xFFFFFFFF are the top.
static bool folderPath(uint32_t parent, std::string &path)
{
    if (parent == 0 || parent == ROOT_HANDLE) {
        path = ROOT;
        return true;
    }
    Object *o = objectOf(parent);
    if (!o || !o->dir) return false;
    path = o->path;
    return true;
}

// --- Events ---
//
// Changes to the card by anything but this task (the library, Calibre, the web page, a
// note saved) are sent to the host as events while a session is open, so a file browser
// showing a folder shows them: what is new in a folder the host knows (one with a handle,
// or the top) as ObjectAdded, with a handle given it; what has a handle and is gone as
// ObjectRemoved; a file with a handle rewritten as ObjectInfoChanged. The card layer
// reports each change (CardFs::onChange) from the task making it; the serve task, which
// alone uses the handles, sends them while it waits for a command. Changes the host
// cannot be told one by one, past the queue's room, are sent as StoreInfoChanged.

namespace {
struct Change {
    std::string path;
    bool removed;
};
} // namespace
static std::mutex changesLock;
static std::deque<Change> changes;
static bool changesLost = false;
static constexpr size_t CHANGES_KEPT = 128;

static void forgetChanges()
{
    std::lock_guard<std::mutex> guard(changesLock);
    changes.clear();
    changesLost = false;
}

// Whether every part of a card path is one the host may see.
static bool shown(const std::string &path)
{
    if (path.compare(0, strlen(ROOT), ROOT) != 0 || (path.size() > strlen(ROOT) && path[strlen(ROOT)] != '/'))
        return false;
    size_t at = strlen(ROOT);
    while (at < path.size()) {
        size_t next = path.find('/', at + 1);
        if (next == std::string::npos) next = path.size();
        if (!Ninep::visible(path.substr(0, at), path.substr(at + 1, next - at - 1).c_str())) return false;
        at = next;
    }
    return true;
}

// The card layer's hook: called by the task changing the card, with the layer locked.
static void cardChanged(const std::string &path, bool removed)
{
    if (!sessionOpen || !epEvent || xTaskGetCurrentTaskHandle() == serveTask || !shown(path)) return;
    {
        std::lock_guard<std::mutex> guard(changesLock);
        if (changes.size() < CHANGES_KEPT) changes.push_back({path, removed});
        else changesLost = true;
    }
    if (received) xSemaphoreGive(received);
}

// Start an event on the interrupt endpoint: false when it cannot go now.
static bool startEvent(uint16_t code, uint32_t param)
{
    if (eventBusy || !epEvent || !usbd_edpt_claim(0, epEvent)) return false;
    put32(eventBounce, 16);
    put16(eventBounce + 4, CONTAINER_EVENT);
    put16(eventBounce + 6, code);
    put32(eventBounce + 8, 0xFFFFFFFF);   // no transaction's
    put32(eventBounce + 12, param);
    eventBusy = true;
    bool ok = usbd_edpt_xfer(0, epEvent, eventBounce, 16, false);
    usbd_edpt_release(0, epEvent);
    if (!ok) eventBusy = false;
    return ok;
}

// Forget an object, and everything below it if it is a folder.
static void forgetTree(uint32_t handle)
{
    Object *o = objectOf(handle);
    if (!o) return;
    std::string below = keyOf(o->path) + "/";
    for (size_t i = 0; i < objects.size(); i++)
        if (!objects[i].path.empty() && keyOf(objects[i].path).compare(0, below.size(), below) == 0) forget(i + 1);
    forget(handle);
}

// Send what events can go now, one at a time: each next when the last has gone.
static void sendEvents()
{
    while (!eventBusy && epEvent) {
        Change change;
        bool lost = false;
        {
            std::lock_guard<std::mutex> guard(changesLock);
            if (changes.empty()) {
                if (!changesLost) return;
                lost = true;
            } else {
                change = changes.front();   // taken off once its event has gone
            }
        }
        uint16_t code = 0;
        uint32_t param = 0;
        if (lost) {
            code = EVENT_STORE_INFO_CHANGED;
            param = STORAGE;
        } else {
            auto found = byPath.find(keyOf(change.path));
            if (change.removed) {
                if (found != byPath.end()) {
                    code = EVENT_OBJECT_REMOVED;
                    param = found->second;
                }
            } else if (found != byPath.end()) {
                objects[found->second - 1].known = false;
                code = EVENT_OBJECT_INFO_CHANGED;
                param = found->second;
            } else {
                std::string dir = folderOf(change.path);
                uint32_t parent = 0;
                auto folder = byPath.find(keyOf(dir));
                struct stat st;
                if ((dir == ROOT || folder != byPath.end()) && stat(change.path.c_str(), &st) == 0) {
                    if (dir != ROOT) parent = folder->second;
                    code = EVENT_OBJECT_ADDED;
                    param = handleFor(change.path, parent, S_ISDIR(st.st_mode));
                }
            }
        }
        if (code && !startEvent(code, param)) return;   // tried again when woken
        if (code == EVENT_OBJECT_REMOVED) forgetTree(param);
        std::lock_guard<std::mutex> guard(changesLock);
        if (lost) changesLost = false;
        else changes.pop_front();
    }
}

// The visible entries of a folder, each given a handle, with their sizes and times.
static std::vector<uint32_t> list(const std::string &dir, uint32_t parentHandle)
{
    std::vector<uint32_t> handles;
    SDCard *sd = Device::getInstance().sd;
    std::vector<SDCard::DirectoryEntry> entries;
    uint32_t cluster;
    if (sd && sd->readDirectory(dir, cluster, entries)) {
        for (const auto &e : entries) {
            if (!Ninep::visible(dir, e.name.c_str())) continue;
            uint32_t h = handleFor(dir + "/" + e.name, parentHandle, e.directory);
            Object &o = objects[h - 1];
            o.known = true;
            o.size = e.directory ? 0 : e.size;
            o.modified = e.modified;
            handles.push_back(h);
        }
        return handles;
    }
    DIR *d = opendir(dir.c_str());
    if (!d) return handles;
    while (struct dirent *e = readdir(d)) {
        if (!Ninep::visible(dir, e->d_name)) continue;
        handles.push_back(handleFor(dir + "/" + e->d_name, parentHandle, e->d_type == DT_DIR));
    }
    closedir(d);
    return handles;
}

static uint16_t formatOf(const Object &o)
{
    if (o.dir) return FORMAT_ASSOCIATION;
    const char *dot = strrchr(o.path.c_str(), '.');
    if (!dot) return FORMAT_UNDEFINED;
    if (!strcasecmp(dot, ".txt")) return FORMAT_TEXT;
    if (!strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg")) return FORMAT_JPEG;
    if (!strcasecmp(dot, ".png")) return FORMAT_PNG;
    return FORMAT_UNDEFINED;
}

// MTP's dates, in the device's zone: Windows takes a date without a zone as its own local
// time. (The card's FAT times are UTC, the C library's zone, localTime.h.)
static std::string dateOf(time_t t)
{
    struct tm tm;
    Device::getInstance().localTime(t, tm);
    char s[72];   // room for every field at its widest, which a valid time never is
    snprintf(s, sizeof s, "%04d%02d%02dT%02d%02d%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec);
    return s;
}

// An object's size and time: as listed, or looked up.
static void describe(Object &o)
{
    if (o.known) return;
    struct stat st = {};
    if (stat(o.path.c_str(), &st) == 0) {
        o.size = o.dir ? 0 : st.st_size;
        o.modified = st.st_mtime;
        o.known = true;
    }
}

static void objectInfo(Out &o, Object &obj)
{
    describe(obj);
    uint64_t size = obj.size;
    o.u32(STORAGE);
    o.u16(formatOf(obj));
    o.u16(0);                                    // protection: none
    o.u32(size > 0xFFFFFFFF ? 0xFFFFFFFF : size);
    o.u16(0); o.u32(0); o.u32(0); o.u32(0);       // no thumbnail
    o.u32(0); o.u32(0); o.u32(0);                 // no image size
    o.u32(obj.parent);
    o.u16(obj.dir ? 1 : 0);                       // a generic folder
    o.u32(0);
    o.u32(0);
    o.str(nameOf(obj.path));
    o.str(dateOf(obj.modified));
    o.str(dateOf(obj.modified));
    o.str("");
}

// --- Properties ---

static uint16_t propType(uint16_t prop)
{
    switch (prop) {
    case PROP_STORAGE_ID: case PROP_PARENT_OBJECT: return TYPE_UINT32;
    case PROP_OBJECT_FORMAT: case PROP_PROTECTION_STATUS: return TYPE_UINT16;
    case PROP_OBJECT_SIZE: return TYPE_UINT64;
    case PROP_PERSISTENT_UID: return TYPE_UINT128;
    case PROP_OBJECT_FILE_NAME: case PROP_DATE_CREATED: case PROP_DATE_MODIFIED: case PROP_NAME: return TYPE_STRING;
    default: return 0;
    }
}

static void propValue(Out &o, uint32_t handle, Object &obj, uint16_t prop)
{
    switch (prop) {
    case PROP_STORAGE_ID: o.u32(STORAGE); break;
    case PROP_OBJECT_FORMAT: o.u16(formatOf(obj)); break;
    case PROP_PROTECTION_STATUS: o.u16(0); break;
    case PROP_OBJECT_SIZE: describe(obj); o.u64(obj.size); break;
    case PROP_OBJECT_FILE_NAME: case PROP_NAME: o.str(nameOf(obj.path)); break;
    case PROP_DATE_CREATED: case PROP_DATE_MODIFIED: describe(obj); o.str(dateOf(obj.modified)); break;
    case PROP_PARENT_OBJECT: o.u32(obj.parent); break;
    case PROP_PERSISTENT_UID: {
        // The path's two 64-bit hashes: the same file keeps it across sessions.
        uint64_t a = 1469598103934665603ULL, b = 0x9E3779B97F4A7C15ULL;
        for (unsigned char c : keyOf(obj.path)) { a = (a ^ c) * 1099511628211ULL; b = (b ^ c) * 0x100000001B3ULL + 1; }
        o.u64(a); o.u64(b);
        break;
    }
    }
}

// --- Changes ---

static bool removeTree(const std::string &path, bool dir)
{
    if (dir) {
        if (DIR *d = opendir(path.c_str())) {
            std::vector<std::pair<std::string, bool>> entries;
            while (struct dirent *e = readdir(d))
                if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
                    entries.push_back({path + "/" + e->d_name, e->d_type == DT_DIR});
            closedir(d);
            for (auto &[child, childDir] : entries)
                if (!removeTree(child, childDir)) return false;
        }
        return rmdir(path.c_str()) == 0;
    }
    if (Ninep::isProtected(path)) {
        errno = EBUSY;
        return false;
    }
    if (unlink(path.c_str()) != 0) return false;
    Ninep::noteChange(path, true, false);
    return true;
}

// Rename an object, and every object under it, keeping their handles.
static bool move(uint32_t handle, const std::string &to, uint32_t newParent)
{
    Object *o = objectOf(handle);
    std::string from = o->path;
    if (Ninep::isProtected(from)) {
        errno = EBUSY;
        return false;
    }
    if (o->dir) Ninep::noteChange(from, true, true);
    if (rename(from.c_str(), to.c_str()) != 0) return false;
    if (!o->dir) Ninep::noteChange(from, true, false);
    std::string fromKey = keyOf(from) + "/";
    for (size_t i = 0; i < objects.size(); i++) {
        Object &child = objects[i];
        if (child.path.empty()) continue;
        std::string key = keyOf(child.path);
        if (i + 1 == handle || key.compare(0, fromKey.size(), fromKey) == 0) {
            byPath.erase(key);
            child.path = to + child.path.substr(from.size());
            byPath[keyOf(child.path)] = i + 1;
        }
    }
    o->parent = newParent;
    Ninep::noteChange(to, false, o->dir);
    return true;
}

// --- Transactions ---

namespace {
struct Pending {
    bool valid = false;
    std::string path;
    uint32_t handle = 0;
    uint64_t size = 0;
};
} // namespace
static Pending pending;

static void deviceInfo(Out &o)
{
    o.u16(100);                     // standard version 1.00
    o.u32(6);                       // Microsoft's vendor extension
    o.u16(100);
    o.str("microsoft.com: 1.0;");
    o.u16(0);
    o.array16(OPERATIONS, sizeof OPERATIONS / sizeof OPERATIONS[0]);
    static const uint16_t events[] = {EVENT_OBJECT_ADDED, EVENT_OBJECT_REMOVED, EVENT_OBJECT_INFO_CHANGED,
                                      EVENT_STORE_INFO_CHANGED};
    o.array16(events, sizeof events / sizeof events[0]);
    static const uint16_t props[] = {DEVICE_PROP_BATTERY_LEVEL, DEVICE_PROP_FRIENDLY_NAME};
    o.array16(props, 2);
    o.array16(nullptr, 0);          // capture formats
    o.array16(FORMATS, sizeof FORMATS / sizeof FORMATS[0]);
    o.str("Diptyx");
    o.str("Diptyx E-reader");
    o.str(esp_app_get_description()->version);
    o.str("123456");
}

// The name the reader gave the device (Wi-Fi's "Device name"), as calibre's connection
// shows it, or "Diptyx": the storage and the device are shown by it, so two Diptyxes on one
// computer are told apart. The card itself is sealed inside, so not "SD card".
static std::string ownName()
{
    std::string name = Wifi::deviceName();
    return name.empty() ? "Diptyx" : name;
}

static void storageInfo(Out &o)
{
    uint64_t total = 0, free = 0;
    esp_vfs_fat_info(CardFs::UNDER, &total, &free);
    o.u16(0x0004);                  // removable RAM: a memory card
    o.u16(0x0002);                  // a generic hierarchical file system
    o.u16(0x0000);                  // read and write
    o.u64(total);
    o.u64(free);
    o.u32(0xFFFFFFFF);
    o.str(ownName());
    o.str("");
}

static uint8_t *fileBuf;  // CHUNK bytes in PSRAM

static uint16_t sendFile(const Command &c, uint32_t handle, uint64_t offset, uint64_t length, uint64_t *sentBytes)
{
    Object *obj = objectOf(handle);
    if (!obj) return RC_INVALID_OBJECT_HANDLE;
    if (obj->dir) return RC_INVALID_OBJECT_HANDLE;
    int fd = open(obj->path.c_str(), O_RDONLY);
    if (fd < 0) return RC_ACCESS_DENIED;
    struct stat st;
    fstat(fd, &st);
    uint64_t size = st.st_size;
    if (offset > size) offset = size;
    uint64_t n = std::min<uint64_t>(length, size - offset);
    if (offset && lseek(fd, offset, SEEK_SET) < 0) { close(fd); return RC_GENERAL_ERROR; }
    DataOut d;
    d.begin(c.code, c.transaction, n);
    uint8_t *buf = fileBuf;
    uint64_t left = n;
    while (left && d.ok && !cancelled) {
        ssize_t r = read(fd, buf, std::min<uint64_t>(left, CHUNK));
        if (r <= 0) break;
        d.write(buf, r);
        left -= r;
    }
    close(fd);
    // A file that ended early is padded, so the phase is as long as it said.
    static uint8_t zeros[256] = {};
    while (left && d.ok && !cancelled) {
        size_t take = std::min<uint64_t>(left, sizeof zeros);
        d.write(zeros, take);
        left -= take;
    }
    if (!d.end() || cancelled) return 0;
    if (sentBytes) *sentBytes = n;
    return RC_OK;
}

// The open book may not be deleted or moved: refused as AccessDenied, which Windows reports
// for that file, rather than ObjectWriteProtected, which it reports as the whole storage
// being write protected.
static void handle(const Command &c)
{
    auto p = [&](int i) { return i < c.count ? c.params[i] : 0; };
    Out o;
    if (c.code != OP_GET_DEVICE_INFO && c.code != OP_OPEN_SESSION && !sessionOpen) {
        respond(c, RC_SESSION_NOT_OPEN);
        return;
    }
    switch (c.code) {
    case OP_GET_DEVICE_INFO:
        deviceInfo(o);
        if (sendData(c, o)) respond(c, RC_OK);
        return;
    case OP_OPEN_SESSION:
        if (sessionOpen) { respond(c, RC_SESSION_ALREADY_OPEN, {p(0)}); return; }
        if (!p(0)) { respond(c, RC_INVALID_PARAMETER); return; }
        objects.clear();
        byPath.clear();
        pending = Pending();
        forgetChanges();
        sessionOpen = true;
        isAttached = true;
        Device::wake();   // a computer using the card: the status line's USB mark
        ESP_LOGI(TAG, "session opened");
        respond(c, RC_OK);
        return;
    case OP_CLOSE_SESSION:
        sessionOpen = false;
        forgetChanges();
        Device::wake();   // the status line's USB mark
        respond(c, RC_OK);
        return;
    case OP_GET_STORAGE_IDS:
        o.array32({STORAGE});
        if (sendData(c, o)) respond(c, RC_OK);
        return;
    case OP_GET_STORAGE_INFO:
        if (p(0) != STORAGE) { respond(c, RC_INVALID_STORAGE_ID); return; }
        storageInfo(o);
        if (sendData(c, o)) respond(c, RC_OK);
        return;
    case OP_GET_NUM_OBJECTS:
    case OP_GET_OBJECT_HANDLES: {
        if (p(0) != STORAGE && p(0) != 0xFFFFFFFF) { respond(c, RC_INVALID_STORAGE_ID); return; }
        std::string dir;
        uint32_t parent = p(2);
        if (!folderPath(parent, dir)) { respond(c, RC_INVALID_PARENT_OBJECT); return; }
        std::vector<uint32_t> handles = list(dir, parent == ROOT_HANDLE ? 0 : parent);
        if (p(1)) {   // only objects of a format
            std::vector<uint32_t> kept;
            for (uint32_t h : handles) if (formatOf(objects[h - 1]) == p(1)) kept.push_back(h);
            handles.swap(kept);
        }
        if (c.code == OP_GET_NUM_OBJECTS) { respond(c, RC_OK, {(uint32_t)handles.size()}); return; }
        o.array32(handles);
        if (sendData(c, o)) respond(c, RC_OK);
        return;
    }
    case OP_GET_OBJECT_INFO: {
        Object *obj = objectOf(p(0));
        if (!obj) { respond(c, RC_INVALID_OBJECT_HANDLE); return; }
        objectInfo(o, *obj);
        if (sendData(c, o)) respond(c, RC_OK);
        return;
    }
    case OP_GET_OBJECT: {
        uint16_t rc = sendFile(c, p(0), 0, UINT64_MAX, nullptr);
        if (rc) respond(c, rc);
        return;
    }
    case OP_GET_PARTIAL_OBJECT: {
        uint64_t sent = 0;
        uint16_t rc = sendFile(c, p(0), p(1), p(2), &sent);
        if (rc == RC_OK) respond(c, rc, {(uint32_t)sent});
        else if (rc) respond(c, rc);
        return;
    }
    case OP_GET_PARTIAL_OBJECT_64: {
        uint64_t sent = 0;
        uint16_t rc = sendFile(c, p(0), p(1) | (uint64_t)p(2) << 32, p(3), &sent);
        if (rc == RC_OK) respond(c, rc, {(uint32_t)sent});
        else if (rc) respond(c, rc);
        return;
    }
    case OP_DELETE_OBJECT: {
        Object *obj = objectOf(p(0));
        if (p(0) == 0xFFFFFFFF) { respond(c, RC_OPERATION_NOT_SUPPORTED); return; }
        if (!obj) { respond(c, RC_INVALID_OBJECT_HANDLE); return; }
        if (!removeTree(obj->path, obj->dir)) {
            respond(c, RC_ACCESS_DENIED);
            return;
        }
        std::string prefix = keyOf(obj->path) + "/";
        forget(p(0));
        for (size_t i = 0; i < objects.size(); i++)
            if (!objects[i].path.empty() && keyOf(objects[i].path).compare(0, prefix.size(), prefix) == 0) forget(i + 1);
        respond(c, RC_OK);
        return;
    }
    case OP_SEND_OBJECT_INFO: {
        std::vector<uint8_t> info;
        uint64_t length = 0;
        if (!receiveData(length, [&](const uint8_t *b, uint32_t n) {
                if (info.size() < 1024) info.insert(info.end(), b, b + std::min<uint32_t>(n, 1024 - info.size()));
                return true;
            })) return;
        if (p(0) != STORAGE && p(0) != 0 && p(0) != 0xFFFFFFFF) { respond(c, RC_INVALID_STORAGE_ID); return; }
        std::string dir;
        uint32_t parent = p(1);
        if (!folderPath(parent, dir)) { respond(c, RC_INVALID_PARENT_OBJECT); return; }
        In in{info.data(), info.data() + info.size()};
        in.u32();
        uint16_t format = in.u16();
        in.u16();
        uint32_t size = in.u32();
        for (int i = 0; i < 7; i++) (i == 0 ? (void)in.u16() : (void)in.u32());  // thumbnail and image fields
        in.u32();                                                                // parent
        in.u16(); in.u32(); in.u32();                                            // association, sequence
        std::string name = in.str();
        if (!in.ok || name.empty() || !Ninep::visible(dir, name.c_str())) { respond(c, RC_INVALID_PARAMETER); return; }
        std::string path = dir + "/" + name;
        uint32_t parentHandle = parent == ROOT_HANDLE ? 0 : parent;
        if (format == FORMAT_ASSOCIATION) {
            if (mkdir(path.c_str(), 0777) != 0 && errno != EEXIST) { respond(c, RC_ACCESS_DENIED); return; }
            uint32_t h = handleFor(path, parentHandle, true);
            respond(c, RC_OK, {STORAGE, parentHandle ? parentHandle : 0xFFFFFFFF, h});
            return;
        }
        // An existing file is replaced, as when copying over it: the open book is moved
        // aside first, as 9P does, so the reader keeps the copy it is reading.
        if (Ninep::isProtected(path) && !Ninep::moveAside(path)) { respond(c, RC_ACCESS_DENIED); return; }
        uint64_t total = 0, free = 0;
        if (esp_vfs_fat_info(CardFs::UNDER, &total, &free) == ESP_OK && size != 0xFFFFFFFF && size > free) {
            respond(c, RC_STORE_FULL);
            return;
        }
        pending.valid = true;
        pending.path = path;
        pending.size = size;
        pending.handle = handleFor(path, parentHandle, false);
        respond(c, RC_OK, {STORAGE, parentHandle ? parentHandle : 0xFFFFFFFF, pending.handle});
        return;
    }
    case OP_SEND_OBJECT: {
        int fd = pending.valid ? open(pending.path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666) : -1;
        int error = fd < 0 ? errno : 0;
        uint64_t length = 0, written = 0;
        bool received = receiveData(length, [&](const uint8_t *b, uint32_t n) {
            if (fd < 0) return false;
            if (write(fd, b, n) != (ssize_t)n) { error = errno ? errno : ENOSPC; return false; }
            written += n;
            return true;
        });
        if (fd >= 0 && close(fd) != 0 && !error) error = errno;
        bool valid = pending.valid;
        uint64_t pendingSize = pending.size;
        std::string path = pending.path;
        pending.valid = false;
        if (!received) {
            if (fd >= 0) unlink(path.c_str());
            return;
        }
        if (!valid) { respond(c, RC_NO_VALID_OBJECT_INFO); return; }
        // A file shorter than its ObjectInfo said is not kept: the data phase ends at a
        // short packet, so a transfer lost on the way would otherwise leave the file short
        // and answered OK. (0xFFFFFFFF: 4 GB or more, its size unknown.)
        if (!error && pendingSize != 0xFFFFFFFF && length != pendingSize) {
            ESP_LOGW(TAG, "%s: %llu of %llu bytes arrived; not kept", path.c_str(), (unsigned long long)length,
                     (unsigned long long)pendingSize);
            unlink(path.c_str());
            respond(c, RC_INCOMPLETE_TRANSFER);
            return;
        }
        if (error) {
            unlink(path.c_str());
            respond(c, error == ENOSPC ? RC_STORE_FULL : RC_GENERAL_ERROR);
            return;
        }
        if (Object *sent = objectOf(pending.handle)) sent->known = false;
        Ninep::noteChange(path, false, false);
        respond(c, RC_OK);
        return;
    }
    case OP_MOVE_OBJECT: {
        Object *obj = objectOf(p(0));
        if (!obj) { respond(c, RC_INVALID_OBJECT_HANDLE); return; }
        std::string dir;
        if (!folderPath(p(2), dir)) { respond(c, RC_INVALID_PARENT_OBJECT); return; }
        if (!move(p(0), dir + "/" + nameOf(obj->path), p(2) == ROOT_HANDLE ? 0 : p(2))) {
            respond(c, RC_ACCESS_DENIED);
            return;
        }
        respond(c, RC_OK);
        return;
    }
    case OP_GET_DEVICE_PROP_DESC:
    case OP_GET_DEVICE_PROP_VALUE: {
        bool desc = c.code == OP_GET_DEVICE_PROP_DESC;
        if (p(0) == DEVICE_PROP_FRIENDLY_NAME) {
            std::string name = ownName();
            if (desc) { o.u16(DEVICE_PROP_FRIENDLY_NAME); o.u16(TYPE_STRING); o.u8(0); o.str(name); o.str(name); o.u8(0); }
            else o.str(name);
        } else if (p(0) == DEVICE_PROP_BATTERY_LEVEL) {
            uint8_t level = std::min(100, std::max(0, Device::getInstance().getBatteryPercentage()));
            if (desc) { o.u16(DEVICE_PROP_BATTERY_LEVEL); o.u16(TYPE_UINT8); o.u8(0); o.u8(0); o.u8(level); o.u8(1); o.u8(0); o.u8(100); o.u8(1); }
            else o.u8(level);
        } else {
            respond(c, RC_DEVICE_PROP_NOT_SUPPORTED);
            return;
        }
        if (sendData(c, o)) respond(c, RC_OK);
        return;
    }
    case OP_GET_OBJECT_PROPS_SUPPORTED:
        o.array16(OBJECT_PROPS, sizeof OBJECT_PROPS / sizeof OBJECT_PROPS[0]);
        if (sendData(c, o)) respond(c, RC_OK);
        return;
    case OP_GET_OBJECT_PROP_DESC: {
        uint16_t prop = p(0), type = propType(prop);
        if (!type) { respond(c, RC_INVALID_OBJECT_PROP_CODE); return; }
        o.u16(prop);
        o.u16(type);
        o.u8(prop == PROP_OBJECT_FILE_NAME ? 1 : 0);  // the name may be set: a rename
        switch (type) {
        case TYPE_UINT16: o.u16(0); break;
        case TYPE_UINT32: o.u32(0); break;
        case TYPE_UINT64: o.u64(0); break;
        case TYPE_UINT128: o.u64(0); o.u64(0); break;
        default: o.str(""); break;
        }
        o.u32(0);   // group
        o.u8(0);    // no form
        if (sendData(c, o)) respond(c, RC_OK);
        return;
    }
    case OP_GET_OBJECT_PROP_VALUE: {
        Object *obj = objectOf(p(0));
        if (!obj) { respond(c, RC_INVALID_OBJECT_HANDLE); return; }
        if (!propType(p(1))) { respond(c, RC_INVALID_OBJECT_PROP_CODE); return; }
        propValue(o, p(0), *obj, p(1));
        if (sendData(c, o)) respond(c, RC_OK);
        return;
    }
    case OP_SET_OBJECT_PROP_VALUE: {
        std::vector<uint8_t> value;
        uint64_t length = 0;
        if (!receiveData(length, [&](const uint8_t *b, uint32_t n) {
                if (value.size() < 1024) value.insert(value.end(), b, b + std::min<uint32_t>(n, 1024 - value.size()));
                return true;
            })) return;
        Object *obj = objectOf(p(0));
        if (!obj) { respond(c, RC_INVALID_OBJECT_HANDLE); return; }
        if (p(1) != PROP_OBJECT_FILE_NAME) { respond(c, propType(p(1)) ? RC_ACCESS_DENIED : RC_INVALID_OBJECT_PROP_CODE); return; }
        In in{value.data(), value.data() + value.size()};
        std::string name = in.str();
        std::string dir = folderOf(obj->path);
        if (!in.ok || name.empty() || !Ninep::visible(dir, name.c_str())) { respond(c, RC_INVALID_OBJECT_PROP_VALUE); return; }
        if (!move(p(0), dir + "/" + name, obj->parent)) {
            respond(c, RC_ACCESS_DENIED);
            return;
        }
        respond(c, RC_OK);
        return;
    }
    case OP_GET_OBJECT_PROP_LIST: {
        // For an object (depth 0) or a folder's objects (depth 1; the handle 0 or
        // 0xFFFFFFFF is the top): every property (0xFFFFFFFF) or one.
        uint32_t h = p(0), prop = p(2), group = p(3), depth = p(4);
        if (group) { respond(c, RC_SPECIFICATION_BY_GROUP_UNSUPPORTED); return; }
        if (prop != 0xFFFFFFFF && !propType(prop)) { respond(c, RC_INVALID_OBJECT_PROP_CODE); return; }
        std::vector<uint32_t> handles;
        if (depth == 0) {
            if (!objectOf(h)) { respond(c, RC_INVALID_OBJECT_HANDLE); return; }
            handles.push_back(h);
        } else if (depth == 1) {
            std::string dir;
            if (!folderPath(h, dir)) { respond(c, RC_INVALID_OBJECT_HANDLE); return; }
            handles = list(dir, h == ROOT_HANDLE ? 0 : h);
        } else {
            respond(c, RC_SPECIFICATION_BY_DEPTH_UNSUPPORTED);
            return;
        }
        if (p(1)) {
            std::vector<uint32_t> kept;
            for (uint32_t x : handles) if (formatOf(objects[x - 1]) == p(1)) kept.push_back(x);
            handles.swap(kept);
        }
        size_t props = prop == 0xFFFFFFFF ? sizeof OBJECT_PROPS / sizeof OBJECT_PROPS[0] : 1;
        o.u32(handles.size() * props);
        for (uint32_t x : handles) {
            Object &obj = objects[x - 1];
            for (size_t i = 0; i < props; i++) {
                uint16_t code = prop == 0xFFFFFFFF ? OBJECT_PROPS[i] : prop;
                o.u32(x);
                o.u16(code);
                o.u16(propType(code));
                propValue(o, x, obj, code);
            }
        }
        if (sendData(c, o)) respond(c, RC_OK);
        return;
    }
    default:
        respond(c, RC_OPERATION_NOT_SUPPORTED);
        return;
    }
}

// Each exchange begins with a transfer from the host: an MTP command container (its type,
// 1, at byte 4), or a 9P message, which hands the interface to the 9P server until an MTP
// command comes or the connection resets.
static uint8_t *firstBuf;  // CHUNK bytes in PSRAM
static void serveBody();
// Called by FreeRTOS, so nothing may be thrown back into it; the 9P server runs inside it.
// Work that ran out of memory is dropped and serving goes on, as the host resends.
static void serve(void *) noexcept
{
    for (;;) Memory::guarded("usb-files", [] { serveBody(); });
}

static void serveBody()
{
    uint32_t pending = 0;  // bytes the 9P server gave back, an MTP command's
    for (;;) {
        // Until a host opens the interface, which gives received, as a bus reset does: a
        // wait with a timeout would wake the chip from light sleep on battery each time.
        while (!epOut || !epIn) xSemaphoreTake(received, portMAX_DELAY);
        if (gen != generation) {
            pending = 0;
            Ninep::endSession();   // a 9P session's files are closed with its connection
        }
        gen = generation;
        cancelled = false;
        int32_t n = pending;
        pending = 0;
        if (!n) {
            // One packet: a transfer ends only full or at a short packet, and Linux's cdc_acm
            // sends no zero-length packet after a 9P message that fills its last one, so a
            // longer receive held a 64-byte request (a Twalk of a 45-character name) until
            // the host sent something else. An MTP command fits in a packet, and the 9P
            // server asks for the rest of its message by its length.
            idleWait = true;
            n = Mtp::receive(firstBuf, PACKET, gen);
            idleWait = false;
        }
        if (n < 0) {
            if (cancelled) { cancelled = false; inTransaction = false; }
            continue;
        }
        if (n < 6) continue;
        if (!(firstBuf[4] == CONTAINER_COMMAND && firstBuf[5] == 0)) {
            pending = Ninep::serveSession(firstBuf, n, gen, firstBuf, CHUNK);
            continue;
        }
        if (n < 12) continue;
        uint32_t length = firstBuf[0] | firstBuf[1] << 8 | firstBuf[2] << 16 | (uint32_t)firstBuf[3] << 24;
        if (length < 12 || length > 32) continue;
        Command c;
        c.code = firstBuf[6] | firstBuf[7] << 8;
        c.transaction = firstBuf[8] | firstBuf[9] << 8 | firstBuf[10] << 16 | (uint32_t)firstBuf[11] << 24;
        c.count = std::min<int>((std::min<int32_t>(n, length) - 12) / 4, 5);
        for (int i = 0; i < c.count; i++)
            c.params[i] = firstBuf[12 + 4 * i] | firstBuf[13 + 4 * i] << 8 | firstBuf[14 + 4 * i] << 16 |
                          (uint32_t)firstBuf[15 + 4 * i] << 24;
        lastRequestTime = esp_timer_get_time();
        inTransaction = true;
        handle(c);
        inTransaction = false;
        if (cancelled) {
            ESP_LOGI(TAG, "transaction %u (0x%04x) cancelled", (unsigned)c.transaction, c.code);
            cancelled = false;
        }
    }
}

bool Mtp::inUse()
{
    return sessionOpen && epEvent;
}

void Mtp::start()
{
    received = xSemaphoreCreateBinary();
    sentSem = xSemaphoreCreateBinary();
    rxBounce = (uint8_t *)heap_caps_aligned_alloc(4, CHUNK, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    txBounce = (uint8_t *)heap_caps_aligned_alloc(4, CHUNK, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    rxData = (uint8_t *)Memory::allocate(CHUNK, MALLOC_CAP_SPIRAM);
    dataBuf = (uint8_t *)Memory::allocate(CHUNK, MALLOC_CAP_SPIRAM);
    fileBuf = (uint8_t *)Memory::allocate(CHUNK, MALLOC_CAP_SPIRAM);
    firstBuf = (uint8_t *)Memory::allocate(CHUNK, MALLOC_CAP_SPIRAM);
    eventBounce = (uint8_t *)heap_caps_aligned_alloc(4, 16, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!received || !sentSem || !rxBounce || !txBounce || !rxData || !dataBuf || !fileBuf || !firstBuf || !eventBounce) {
        ESP_LOGE(TAG, "no memory for the MTP server");
        return;
    }
    // Internal RAM: the 9P server's requests run on this stack too (its own task used at
    // most 2.8 KB walking and reading the card).
    xTaskCreatePinnedToCore(serve, "usb-files", 8192, nullptr, 4, &serveTask, 0);
    CardFs::onChange(cardChanged);
    ESP_LOGI(TAG, "serving the card over MTP and 9P");
}
