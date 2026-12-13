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

#include "bluetooth.h"

#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "store/config/ble_store_config.h"

extern "C" void ble_store_config_init(void);

// Keyboards and remotes are HID over GATT (HOGP) devices: a HID service whose report map
// describes the reports, a Report characteristic for each report with a Report Reference
// descriptor giving its ID and type, and a notification for each input report sent.

static const char *TAG = "BT";
static const uint16_t HID_SERVICE = 0x1812;
static const uint16_t REPORT_MAP = 0x2A4B;
static const uint16_t REPORT = 0x2A4D;
static const uint16_t REPORT_REFERENCE = 0x2908;
static const uint16_t CLIENT_CONFIGURATION = 0x2902;
static const int CONNECT_TIMEOUT_MS = 30000;

static bool started = false;
static volatile bool synced = false;
static uint8_t ownAddressType = BLE_OWN_ADDR_PUBLIC;
static SemaphoreHandle_t stopped;  // given as the host task ends

// What the last scan found, for "bt connect N".
struct Found {
    ble_addr_t address;
    std::string name;
    int rssi;
};
static std::vector<Found> found;
static volatile uint32_t changeCount = 0;
static void (*wakeHook)() = nullptr;
// Something the main loop shows or acts on changed: it is woken to look.
static void changed()
{
    changeCount++;
    if (wakeHook) wakeHook();
}
// When a key last went down, or Bluetooth started: the main loop stops Bluetooth once it has
// been idle for the reader's chosen time.
static volatile int64_t lastKeyAt = 0;
static void reconnectLater();
static volatile bool passkeyPending = false;
static volatile uint32_t passkeyShown = 0;
static const char *NVS_NAMES = "bluetooth";  // each paired device's name, by its address
static std::string connectingName;            // the name of the device being connected to

// A field of a report, from the report map: count values of size bits each, from bit offset.
// An array field's values are usages (or nothing, 0); a variable field's values each stand
// for one usage, pressed when not 0.
struct Field {
    uint8_t reportId;
    uint16_t page;
    uint16_t offset, size, count;
    bool array;
    int32_t logicalMin;
    uint16_t usageMin, usageMax;
    std::vector<uint16_t> usages;  // listed usages, when not a range
};

// The usages an input report holds down: a page and a usage each, at most the 14 a keyboard
// report holds (8 modifiers and 6 keys).
struct Held {
    uint8_t id;
    uint8_t count = 0;
    uint32_t usages[14];  // page << 16 | usage
    bool holds(uint32_t u) const { return std::find(usages, usages + count, u) != usages + count; }
};

struct Report {
    uint16_t valueHandle;
    uint16_t endHandle = 0;  // the last handle of its characteristic, where its descriptors end
    uint16_t referenceHandle = 0, configurationHandle = 0;
    uint8_t id = 0, type = 0;  // type 1 input, 2 output, 3 feature
};

// A connected device, and how far its setup has come.
struct Peer {
    uint16_t conn = BLE_HS_CONN_HANDLE_NONE;
    std::string name;
    uint16_t start = 0, end = 0;  // the HID service's handles
    uint16_t mapHandle = 0;
    std::vector<uint16_t> definitions;  // each characteristic's first handle, to bound the one before
    std::vector<uint8_t> map;
    std::vector<Report> reports;
    std::vector<Field> fields;
    std::vector<Held> held;  // what each input report holds down
    size_t step = 0;  // the report whose reference or configuration is being dealt with
    bool ready = false;
};
static Peer peer;

static void logMemory(const char *when)
{
    ESP_LOGI(TAG, "memory %s: internal %u free, %u largest; PSRAM %u free", when,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static std::string addressText(const ble_addr_t &address)
{
    char text[32];
    const uint8_t *a = address.val;
    snprintf(text, sizeof text, "%02x:%02x:%02x:%02x:%02x:%02x", a[5], a[4], a[3], a[2], a[1], a[0]);
    return text;
}

// A paired device's name is kept in NVS under its address, as the bond store keeps only keys.
static std::string nameKey(const ble_addr_t &address)
{
    char key[16];
    const uint8_t *a = address.val;
    snprintf(key, sizeof key, "%02x%02x%02x%02x%02x%02x", a[5], a[4], a[3], a[2], a[1], a[0]);
    return key;
}

static std::string savedName(const ble_addr_t &address)
{
    nvs_handle_t nvs;
    std::string name;
    if (nvs_open(NVS_NAMES, NVS_READONLY, &nvs) == ESP_OK) {
        char text[64];
        size_t length = sizeof text;
        if (nvs_get_str(nvs, nameKey(address).c_str(), text, &length) == ESP_OK) name = text;
        nvs_close(nvs);
    }
    return name;
}

static void saveName(const ble_addr_t &address, const std::string &name, bool erase = false)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMES, NVS_READWRITE, &nvs) != ESP_OK) return;
    if (erase) nvs_erase_key(nvs, nameKey(address).c_str());
    else nvs_set_str(nvs, nameKey(address).c_str(), name.substr(0, 60).c_str());
    nvs_commit(nvs);
    nvs_close(nvs);
}

// The report map, read as the HID specification's items: global items set the usage page,
// logical range, report size, count, and ID; local items list usages for the next main
// item; each Input main item adds a field at the report's next bit.
static void parseMap(Peer &p)
{
    p.fields.clear();
    struct Globals { uint16_t page = 0; int32_t logicalMin = 0; uint16_t size = 0, count = 0; uint8_t id = 0; };
    Globals g;
    std::vector<Globals> stack;
    std::vector<uint16_t> usages;
    uint32_t usageMin = 0, usageMax = 0;
    uint16_t offsets[256] = {};
    const std::vector<uint8_t> &m = p.map;
    for (size_t i = 0; i < m.size();) {
        uint8_t prefix = m[i++];
        if (prefix == 0xFE) {  // a long item: skip it
            if (i + 1 >= m.size()) break;
            i += 2 + m[i];
            continue;
        }
        int length = (prefix & 3) == 3 ? 4 : (prefix & 3);
        if (i + length > m.size()) break;
        uint32_t value = 0;
        for (int b = 0; b < length; b++) value |= (uint32_t)m[i + b] << (8 * b);
        int32_t signedValue = length == 1 ? (int8_t)value : length == 2 ? (int16_t)value : (int32_t)value;
        i += length;
        int type = (prefix >> 2) & 3, tag = prefix >> 4;
        if (type == 1) {  // global
            switch (tag) {
            case 0: g.page = value; break;
            case 1: g.logicalMin = signedValue; break;
            case 7: g.size = value; break;
            case 8: g.id = value; break;
            case 9: g.count = value; break;
            case 10: stack.push_back(g); break;
            case 11: if (!stack.empty()) { g = stack.back(); stack.pop_back(); } break;
            }
        }
        else if (type == 2) {  // local
            switch (tag) {
            case 0: usages.push_back(value & 0xFFFF); break;
            case 1: usageMin = value; break;
            case 2: usageMax = value; break;
            }
        }
        else if (type == 0) {  // main
            if (tag == 8 || tag == 9 || tag == 11) {  // input, output, feature
                uint16_t &offset = offsets[g.id];
                if (tag == 8 && !(value & 1)) {  // an input that is not constant
                    Field f;
                    f.reportId = g.id;
                    f.page = g.page;
                    f.offset = offset;
                    f.size = g.size;
                    f.count = g.count;
                    f.array = !(value & 2);
                    f.logicalMin = g.logicalMin;
                    f.usageMin = usageMin & 0xFFFF;
                    f.usageMax = usageMax & 0xFFFF;
                    f.usages = usages;
                    p.fields.push_back(f);
                }
                if (tag == 8) offset += g.size * g.count;
            }
            usages.clear();
            usageMin = usageMax = 0;
        }
    }
    ESP_LOGI(TAG, "report map: %u bytes, %u input fields", (unsigned)m.size(), (unsigned)p.fields.size());
}

static uint32_t bits(const uint8_t *data, size_t length, unsigned offset, unsigned size)
{
    uint32_t value = 0;
    for (unsigned b = 0; b < size && b < 32; b++) {
        unsigned at = offset + b;
        if (at / 8 >= length) break;
        if (data[at / 8] & (1 << (at % 8))) value |= 1u << b;
    }
    return value;
}

// An input report: the usages it holds pressed, compared with those it held before.
static void (*eventHandler)(const Bluetooth::KeyEvent &) = nullptr;
// The keyboard page's keys the connected device's reports hold down now, a bit each, for
// keyHeld.
static portMUX_TYPE heldLock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t keysDown[8];

void Bluetooth::setEventHandler(void (*handler)(const KeyEvent &event))
{
    eventHandler = handler;
}

void Bluetooth::deliver(const KeyEvent &event)
{
    if (event.down) lastKeyAt = esp_timer_get_time();
    if (eventHandler) eventHandler(event);
}

int64_t Bluetooth::lastKey()
{
    return lastKeyAt;
}

// The connection's pace. A keyboard asks for an event every 7.5 to 15 ms, and the central
// must attend every one (only the keyboard may skip some, by its latency), which leaves the
// chip no gap long enough to light-sleep in: on battery every sleep was refused. After a pause
// in typing the link is slowed to an event every 100 to 150 ms, and the first key down speeds
// it up again, so that key arrives up to about 150 ms late and the rest at once.
static bool linkSlow = false;
static const int64_t LINK_SLOW_AFTER_US = 5000000;

// The last few link events, for "status": what each was, when, and its detail.
struct LinkEvent { int64_t at; char what; int detail; };
static LinkEvent linkEvents[8];
static int linkEventCount = 0;
static void noteLink(char what, int detail)
{
    linkEvents[linkEventCount % 8] = {esp_timer_get_time(), what, detail};
    linkEventCount++;
}

void Bluetooth::printHistory()
{
    if (!linkEventCount) return;
    printf("bt:");
    int64_t now = esp_timer_get_time();
    for (int i = std::max(0, linkEventCount - 8); i < linkEventCount; i++) {
        const LinkEvent &e = linkEvents[i % 8];
        const char *name = e.what == 'd' ? "disconnected 0x" : e.what == 'c' ? "connected " : e.what == 's' ? "slow asked " : e.what == 'f' ? "fast asked " : "link interval ";
        printf(" %s%x %llds ago%s", name, e.detail, (long long)((now - e.at) / 1000000), i + 1 < linkEventCount ? "," : "");
    }
    printf("\n");
}

static void setLinkPace(bool slow)
{
    if (peer.conn == BLE_HS_CONN_HANDLE_NONE || linkSlow == slow) return;
    ble_gap_upd_params params = {};
    params.itvl_min = slow ? 80 : 6;     // in 1.25 ms
    params.itvl_max = slow ? 120 : 12;
    params.latency = slow ? 0 : 30;      // events the keyboard may skip while nothing changes
    params.supervision_timeout = 600;    // 6 s, in 10 ms
    int rc = ble_gap_update_params(peer.conn, &params);
    if (rc == 0) linkSlow = slow;
    noteLink(slow ? 's' : 'f', rc);
    ESP_LOGI(TAG, "asking for a %s link: %d", slow ? "slow" : "fast", rc);
}

void Bluetooth::setWakeHook(void (*hook)())
{
    wakeHook = hook;
}

static int64_t reconnectCheckedAt = 0;

int64_t Bluetooth::nextDue()
{
    if (!running()) return INT64_MAX;
    if (peer.conn != BLE_HS_CONN_HANDLE_NONE)
        return !linkSlow && peer.ready ? lastKeyAt + LINK_SLOW_AFTER_US + 1000 : INT64_MAX;
    return reconnectCheckedAt + 3000000;
}

void Bluetooth::maintain()
{
    if (running() && !linkSlow && peer.conn != BLE_HS_CONN_HANDLE_NONE && peer.ready &&
        esp_timer_get_time() - lastKeyAt > LINK_SLOW_AFTER_US)
        setLinkPace(true);
    // Nothing connected and nothing waiting (an attempt that ended without an event, or
    // the host reset): wait for the bonded device again, at most every few seconds.
    int64_t now = esp_timer_get_time();
    if (!running() || now - reconnectCheckedAt < 3000000) return;
    reconnectCheckedAt = now;
    if (peer.conn == BLE_HS_CONN_HANDLE_NONE && !ble_gap_conn_active() && !ble_gap_disc_active()) {
        ESP_LOGI(TAG, "not waiting for a device: waiting again");
        reconnectLater();
    }
}

int Bluetooth::character(const KeyEvent &e)
{
    if (e.page != 7 || (e.modifiers & (CTRL | ALT | GUI))) return 0;
    bool shift = e.modifiers & SHIFT;
    uint16_t u = e.usage;
    if (u >= 0x04 && u <= 0x1D) return (shift ? 'A' : 'a') + u - 0x04;
    static const char digits[] = "1234567890", shifted[] = "!@#$%^&*()";
    if (u >= 0x1E && u <= 0x27) return (shift ? shifted : digits)[u - 0x1E];
    static const struct { uint16_t usage; char plain, shifted; } keys[] = {
        {0x2C, ' ', ' '}, {0x2D, '-', '_'}, {0x2E, '=', '+'}, {0x2F, '[', '{'}, {0x30, ']', '}'}, {0x31, '\\', '|'},
        {0x33, ';', ':'}, {0x34, '\'', '"'}, {0x35, '`', '~'}, {0x36, ',', '<'}, {0x37, '.', '>'}, {0x38, '/', '?'},
        {0x54, '/', '/'}, {0x55, '*', '*'}, {0x56, '-', '-'}, {0x57, '+', '+'},
    };
    for (const auto &k : keys)
        if (k.usage == u) return shift ? k.shifted : k.plain;
    if (u >= 0x59 && u <= 0x61) return '1' + u - 0x59;  // the keypad's digits
    if (u == 0x62) return '0';
    return 0;
}

// The button a usage stands for: arrows, Enter, and the keys and remote buttons that turn
// pages (Page Up and Down, Space and Backspace, volume, and next and previous track).
bool Bluetooth::keyFor(const KeyEvent &event, Key &key)
{
    uint32_t usage = (uint32_t)event.page << 16 | event.usage;
    // Escape is Back, and so is ` (0x35), which compact keyboards put on Escape's key, some
    // sending Escape only with Fn and Shift; text boxes and notes, which are given keys
    // first, still type it. The consumer page's AC Home and AC Back (0x223, 0x224) are Back
    // too: one such keyboard sends AC Home for Fn and Escape.
    static const struct { uint32_t usage; Key key; } keys[] = {
        {0x07004F, Key::Right}, {0x070050, Key::Left}, {0x070051, Key::Down}, {0x070052, Key::Up},
        {0x070028, Key::Middle}, {0x070058, Key::Middle}, {0x070029, Key::Back}, {0x070035, Key::Back}, {0x0C0223, Key::Back}, {0x0C0224, Key::Back},
        {0x07004B, Key::PageUp}, {0x07004E, Key::PageDown}, {0x07002A, Key::PageLeft}, {0x07002C, Key::PageRight},
        {0x0C00E9, Key::PageLeft}, {0x0C00EA, Key::PageRight}, {0x0C00B6, Key::PageLeft}, {0x0C00B5, Key::PageRight},
    };
    for (const auto &k : keys)
        if (k.usage == usage) { key = k.key; return true; }
    return false;
}

static void inputReport(Peer &p, uint8_t id, const uint8_t *data, size_t length)
{
    Held now;
    now.id = id;
    auto hold = [&now](uint16_t page, uint16_t usage) {
        uint32_t u = (uint32_t)page << 16 | usage;
        if (now.count < sizeof now.usages / sizeof now.usages[0] && !now.holds(u)) now.usages[now.count++] = u;
    };
    for (const Field &f : p.fields) {
        if (f.reportId != id) continue;
        for (unsigned n = 0; n < f.count; n++) {
            uint32_t value = bits(data, length, f.offset + n * f.size, f.size);
            if (f.array) {
                if (value == 0) continue;
                int32_t index = (int32_t)value - f.logicalMin;
                uint16_t usage = !f.usages.empty() ? (index >= 0 && index < (int32_t)f.usages.size() ? f.usages[index] : 0)
                                                   : f.usageMin + index;
                if (usage) hold(f.page, usage);
            }
            else if (f.size == 1 && value) {
                uint16_t usage = n < f.usages.size() ? f.usages[n] : f.usageMin + n;
                hold(f.page, usage);
            }
        }
    }
    auto before = std::find_if(p.held.begin(), p.held.end(), [id](const Held &h) { return h.id == id; });
    if (before == p.held.end()) { p.held.push_back(Held()); before = p.held.end() - 1; before->id = id; }
    const Held previous = *before;
    // The modifier keys are the keyboard page's usages E0 to E7, in order, as the report's bits,
    // held in any of the keyboard's reports: some send Home, End, and the other keys of a Fn
    // layer in a report of their own, while Shift stays in the keyboard report.
    uint8_t modifiers = 0;
    for (const Held &h : p.held) {
        const Held &keys = h.id == id ? now : h;
        for (int i = 0; i < keys.count; i++)
            if (keys.usages[i] >= 0x0700E0 && keys.usages[i] <= 0x0700E7) modifiers |= 1 << (keys.usages[i] - 0x0700E0);
    }
    auto modifier = [](uint32_t u) { return u >= 0x0700E0 && u <= 0x0700E7; };
    // Every key going up or down is handed on, in the order the report changed them, to go
    // with the buttons into the device's input events; modifier keys too, so a tap of one
    // alone can be told from it held with another. Where each goes is the main loop's choice.
    for (int i = 0; i < previous.count; i++) {
        uint32_t u = previous.usages[i];
        if (now.holds(u)) continue;
        Bluetooth::KeyEvent event = {(uint16_t)(u >> 16), (uint16_t)u, modifiers, false};
        if (eventHandler) eventHandler(event);
    }
    // The keys held, for keyHeld, read by the main loop as this host task changes them.
    *before = now;
    uint32_t down[8] = {};
    for (const Held &h : p.held)
        for (int i = 0; i < h.count; i++)
            if ((h.usages[i] >> 16) == 7 && (h.usages[i] & 0xFFFF) < 256) down[(h.usages[i] & 0xFF) / 32] |= 1u << (h.usages[i] & 31);
    portENTER_CRITICAL(&heldLock);
    memcpy(keysDown, down, sizeof keysDown);
    portEXIT_CRITICAL(&heldLock);
    for (int i = 0; i < now.count; i++) {
        uint32_t u = now.usages[i];
        if (std::find(previous.usages, previous.usages + previous.count, u) != previous.usages + previous.count) continue;
        lastKeyAt = esp_timer_get_time();
        if (linkSlow) setLinkPace(false);
        if (!modifier(u)) ESP_LOGI(TAG, "key down %02x:%04x, report %u, modifiers %02x", (unsigned)(u >> 16), (unsigned)(u & 0xFFFF),
                                   (unsigned)id, (unsigned)modifiers);
        Bluetooth::KeyEvent event = {(uint16_t)(u >> 16), (uint16_t)u, modifiers, true};
        if (eventHandler) eventHandler(event);
    }
}

bool Bluetooth::keyHeld(uint16_t page, uint16_t usage)
{
    if (page != 7 || usage >= 256) return false;
    portENTER_CRITICAL(&heldLock);
    bool held = keysDown[usage / 32] & (1u << (usage & 31));
    portEXIT_CRITICAL(&heldLock);
    return held;
}

// A device gone lets go of its keys: their releases are handed on, or a key held as the
// connection dropped would repeat for good.
static void releaseAll(Peer &p)
{
    portENTER_CRITICAL(&heldLock);
    memset(keysDown, 0, sizeof keysDown);
    portEXIT_CRITICAL(&heldLock);
    for (const Held &h : p.held)
        for (int i = 0; i < h.count; i++) {
            Bluetooth::KeyEvent event = {(uint16_t)(h.usages[i] >> 16), (uint16_t)h.usages[i], 0, false};
            if (eventHandler) eventHandler(event);
        }
}

static void reconnectLater();

static void setupFailed(Peer &p, const char *what, int status)
{
    ESP_LOGW(TAG, "%s failed: %d (0x%x)", what, status, status);
    ble_gap_terminate(p.conn, BLE_ERR_REM_USER_CONN_TERM);
}

static void nextStep(Peer &p);

// The device's own name, from its GAP service, kept as its paired name.
static int nameRead(uint16_t conn, const ble_gatt_error *error, ble_gatt_attr *attr, void *)
{
    if (error->status != 0 || !attr) return 0;
    char name[64] = {};
    uint16_t length = std::min<uint16_t>(OS_MBUF_PKTLEN(attr->om), sizeof name - 1);
    ble_hs_mbuf_to_flat(attr->om, name, length, nullptr);
    if (!name[0]) return 0;
    peer.name = name;
    ble_gap_conn_desc desc;
    if (ble_gap_conn_find(conn, &desc) == 0 && desc.sec_state.bonded) saveName(desc.peer_id_addr, peer.name);
    changed();
    ESP_LOGI(TAG, "named %s", name);
    return 0;
}

static int configured(uint16_t conn, const ble_gatt_error *error, ble_gatt_attr *, void *)
{
    if (error->status != 0) {
        setupFailed(peer, "subscribing", error->status);
        return 0;
    }
    peer.step++;
    nextStep(peer);
    return 0;
}

static int referenceRead(uint16_t conn, const ble_gatt_error *error, ble_gatt_attr *attr, void *)
{
    if (error->status != 0) {
        setupFailed(peer, "reading a report reference", error->status);
        return 0;
    }
    uint8_t reference[2] = {};
    ble_hs_mbuf_to_flat(attr->om, reference, sizeof reference, nullptr);
    peer.reports[peer.step].id = reference[0];
    peer.reports[peer.step].type = reference[1];
    peer.step++;
    nextStep(peer);
    return 0;
}

static int mapRead(uint16_t conn, const ble_gatt_error *error, ble_gatt_attr *attr, void *)
{
    if (error->status == 0 && attr) {
        size_t at = peer.map.size(), length = OS_MBUF_PKTLEN(attr->om);
        peer.map.resize(at + length);
        ble_hs_mbuf_to_flat(attr->om, peer.map.data() + at, length, nullptr);
        return 0;
    }
    if (error->status != BLE_HS_EDONE) {
        setupFailed(peer, "reading the report map", error->status);
        return 0;
    }
    parseMap(peer);
    peer.step = 0;
    nextStep(peer);
    return 0;
}

// After the map: read each report's reference, then subscribe to each input report.
static void nextStep(Peer &p)
{
    size_t n = p.reports.size();
    if (p.step < n) {
        Report &r = p.reports[p.step];
        if (!r.referenceHandle) { p.step++; nextStep(p); return; }
        int rc = ble_gattc_read(p.conn, r.referenceHandle, referenceRead, nullptr);
        if (rc) setupFailed(p, "reading a report reference", rc);
        return;
    }
    while (p.step < 2 * n && !(p.reports[p.step - n].type == 1 && p.reports[p.step - n].configurationHandle)) p.step++;
    if (p.step < 2 * n) {
        static const uint8_t notify[2] = {1, 0};
        int rc = ble_gattc_write_flat(p.conn, p.reports[p.step - n].configurationHandle, notify, sizeof notify, configured, nullptr);
        if (rc) setupFailed(p, "subscribing", rc);
        return;
    }
    p.ready = true;
    for (const Report &r : p.reports)
        ESP_LOGI(TAG, "report %d, type %d, handle %d%s", r.id, r.type, r.valueHandle, r.configurationHandle ? ", notifies" : "");
    ESP_LOGI(TAG, "ready for keys");
    changed();
    ble_uuid16_t deviceName = BLE_UUID16_INIT(0x2A00);
    ble_gattc_read_by_uuid(p.conn, 1, 0xFFFF, &deviceName.u, nameRead, nullptr);
}

static void findDescriptors(Peer &p);

// A report's descriptors, found one characteristic at a time: NimBLE reports each
// descriptor against the start of the range it was asked about.
static int descriptorFound(uint16_t conn, const ble_gatt_error *error, uint16_t valueHandle, const ble_gatt_dsc *dsc, void *)
{
    if (error->status == 0) {
        uint16_t uuid = ble_uuid_u16(&dsc->uuid.u);
        Report &r = peer.reports[peer.step];
        if (uuid == REPORT_REFERENCE) r.referenceHandle = dsc->handle;
        if (uuid == CLIENT_CONFIGURATION) r.configurationHandle = dsc->handle;
        return 0;
    }
    if (error->status != BLE_HS_EDONE && error->status != BLE_HS_ATT_ERR(BLE_ATT_ERR_ATTR_NOT_FOUND)) {
        setupFailed(peer, "finding descriptors", error->status);
        return 0;
    }
    peer.step++;
    findDescriptors(peer);
    return 0;
}

static void findDescriptors(Peer &p)
{
    while (p.step < p.reports.size() && p.reports[p.step].endHandle <= p.reports[p.step].valueHandle) p.step++;
    if (p.step < p.reports.size()) {
        Report &r = p.reports[p.step];
        int rc = ble_gattc_disc_all_dscs(p.conn, r.valueHandle, r.endHandle, descriptorFound, nullptr);
        if (rc) setupFailed(p, "finding descriptors", rc);
        return;
    }
    if (!p.mapHandle) {
        setupFailed(p, "finding the report map", 0);
        return;
    }
    p.map.clear();
    int rc = ble_gattc_read_long(p.conn, p.mapHandle, 0, mapRead, nullptr);
    if (rc) setupFailed(p, "reading the report map", rc);
}

static int characteristicFound(uint16_t conn, const ble_gatt_error *error, const ble_gatt_chr *chr, void *)
{
    if (error->status == 0) {
        uint16_t uuid = ble_uuid_u16(&chr->uuid.u);
        peer.definitions.push_back(chr->def_handle);
        if (uuid == REPORT_MAP) peer.mapHandle = chr->val_handle;
        if (uuid == REPORT) {
            Report r;
            r.valueHandle = chr->val_handle;
            peer.reports.push_back(r);
        }
        return 0;
    }
    if (error->status != BLE_HS_EDONE) {
        setupFailed(peer, "finding characteristics", error->status);
        return 0;
    }
    for (Report &r : peer.reports) {
        r.endHandle = peer.end;
        for (uint16_t d : peer.definitions)
            if (d > r.valueHandle && d - 1 < r.endHandle) r.endHandle = d - 1;
    }
    peer.step = 0;
    findDescriptors(peer);
    return 0;
}

static int serviceFound(uint16_t conn, const ble_gatt_error *error, const ble_gatt_svc *service, void *)
{
    if (error->status == 0) {
        if (!peer.start) {
            peer.start = service->start_handle;
            peer.end = service->end_handle;
        }
        return 0;
    }
    if (error->status != BLE_HS_EDONE || !peer.start) {
        setupFailed(peer, "finding the HID service", error->status);
        return 0;
    }
    int rc = ble_gattc_disc_all_chrs(conn, peer.start, peer.end, characteristicFound, nullptr);
    if (rc) setupFailed(peer, "finding characteristics", rc);
    return 0;
}

// Once encrypted, the HID service is found and set up; the report map, and the reports
// themselves, may be read only over an encrypted link.
static void encrypted(Peer &p)
{
    p.start = p.end = p.mapHandle = 0;
    p.reports.clear();
    p.definitions.clear();
    ble_uuid16_t hid = BLE_UUID16_INIT(HID_SERVICE);
    int rc = ble_gattc_disc_svc_by_uuid(p.conn, &hid.u, serviceFound, nullptr);
    if (rc) setupFailed(p, "finding the HID service", rc);
}

static int connectionEvent(struct ble_gap_event *event, void *)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status != 0) {
            // Cancelled (BLE_HS_EAPP) when a scan or a chosen device takes the controller,
            // which starts what follows itself; otherwise the attempt failed, and the wait
            // for the device starts again.
            if (event->connect.status != BLE_HS_EAPP) {
                ESP_LOGW(TAG, "connection failed: %d", event->connect.status);
                reconnectLater();
            }
            return 0;
        }
        peer = Peer();
        peer.conn = event->connect.conn_handle;
        {
            ble_gap_conn_desc desc;
            ble_gap_conn_find(peer.conn, &desc);
            std::string saved = savedName(desc.peer_id_addr);
            peer.name = !connectingName.empty() ? connectingName : !saved.empty() ? saved : "Bluetooth device";
        }
        changed();
        noteLink('c', 0);
        ESP_LOGI(TAG, "connected to %s", peer.name.c_str());
        // A bonded device encrypts with the key it keeps; a new one pairs.
        ble_gap_security_initiate(peer.conn);
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnected: reason 0x%x", event->disconnect.reason);
        noteLink('d', event->disconnect.reason);
        releaseAll(peer);
        peer = Peer();
        linkSlow = false;
        changed();
        reconnectLater();
        return 0;
    case BLE_GAP_EVENT_CONN_UPDATE: {
        ble_gap_conn_desc desc;
        if (ble_gap_conn_find(event->conn_update.conn_handle, &desc) == 0)
            ESP_LOGI(TAG, "link: status %d, interval %d, latency %d", event->conn_update.status, desc.conn_itvl, desc.conn_latency);
        noteLink('u', ble_gap_conn_find(event->conn_update.conn_handle, &desc) == 0 ? desc.conn_itvl : -1);
        return 0;
    }
    case BLE_GAP_EVENT_ENC_CHANGE: {
        ble_gap_conn_desc desc;
        ble_gap_conn_find(event->enc_change.conn_handle, &desc);
        ESP_LOGI(TAG, "encryption: %d, bonded %d", event->enc_change.status, desc.sec_state.bonded);
        if (event->enc_change.status == 0 && desc.sec_state.bonded) saveName(desc.peer_id_addr, peer.name);
        passkeyPending = false;
        if (event->enc_change.status == 0) encrypted(peer);
        else ble_gap_terminate(event->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        return 0;
    }
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        // The device forgot the bond it had: forget ours too, and pair again.
        ble_gap_conn_desc desc;
        ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc);
        ble_store_util_delete_peer(&desc.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    case BLE_GAP_EVENT_PASSKEY_ACTION:
        if (event->passkey.params.action == BLE_SM_IOACT_DISP) {
            // A keyboard pairs by passkey entry: the Diptyx shows six digits to type on it.
            ble_sm_io io = {};
            io.action = BLE_SM_IOACT_DISP;
            io.passkey = esp_random() % 1000000;
            ble_sm_inject_io(event->passkey.conn_handle, &io);
            passkeyShown = io.passkey;
            passkeyPending = true;
            if (wakeHook) wakeHook();
            ESP_LOGI(TAG, "passkey %06u: type it on the keyboard, then Enter", (unsigned)io.passkey);
        }
        return 0;
    case BLE_GAP_EVENT_NOTIFY_RX: {
        if (!peer.ready) return 0;
        uint8_t data[64];
        size_t length = std::min<size_t>(OS_MBUF_PKTLEN(event->notify_rx.om), sizeof data);
        ble_hs_mbuf_to_flat(event->notify_rx.om, data, length, nullptr);
        for (const Report &r : peer.reports)
            if (r.valueHandle == event->notify_rx.attr_handle && r.type == 1) inputReport(peer, r.id, data, length);
        return 0;
    }
    default:
        return 0;
    }
}

static void onSync()
{
    if (ble_hs_util_ensure_addr(0) != 0 || ble_hs_id_infer_auto(0, &ownAddressType) != 0) {
        ESP_LOGE(TAG, "no address to use");
        return;
    }
    synced = true;
    ESP_LOGI(TAG, "ready");
    reconnectLater();
}

static void onReset(int reason)
{
    ESP_LOGW(TAG, "host reset, reason %d", reason);
    synced = false;
}

static void hostTask(void *)
{
    nimble_port_run();  // returns once nimble_port_stop is called
    nimble_port_freertos_deinit();
    xSemaphoreGive(stopped);
}

bool Bluetooth::start()
{
    if (started) return true;
    logMemory("before starting");
    if (!stopped) stopped = xSemaphoreCreateBinary();
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init: %s", esp_err_to_name(err));
        return false;
    }
    ble_hs_cfg.sync_cb = onSync;
    ble_hs_cfg.reset_cb = onReset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    // Pair with a displayed passkey when the device asks for one, else by Just Works; bond,
    // keeping the keys that encrypt later connections and recognize a device whose address
    // changes.
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_DISPLAY_ONLY;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_store_config_init();
    nimble_port_freertos_init(hostTask);
    started = true;
    lastKeyAt = esp_timer_get_time();
    changed();
    for (int i = 0; i < 50 && !synced; i++) vTaskDelay(pdMS_TO_TICKS(20));
    logMemory("running");
    return synced;
}

void Bluetooth::stop()
{
    if (!started) return;
    if (nimble_port_stop() == 0) xSemaphoreTake(stopped, pdMS_TO_TICKS(2000));
    nimble_port_deinit();
    started = false;
    synced = false;
    peer = Peer();
    changed();
    logMemory("stopped");
}

bool Bluetooth::running()
{
    return started && synced;
}

bool Bluetooth::keyboardConnected()
{
    if (!running() || !peer.ready) return false;
    for (const Field &f : peer.fields)
        if (f.page == 7) return true;
    return false;
}

static int scanEvent(struct ble_gap_event *event, void *)
{
    if (event->type == BLE_GAP_EVENT_DISC_COMPLETE) {
        ESP_LOGI(TAG, "scan done");
        changed();
        reconnectLater();
        return 0;
    }
    if (event->type != BLE_GAP_EVENT_DISC) return 0;
    const ble_gap_disc_desc &d = event->disc;
    ble_hs_adv_fields fields;
    if (ble_hs_adv_parse_fields(&fields, d.data, d.length_data) != 0) return 0;
    bool hid = fields.appearance_is_present && (fields.appearance >> 6) == 0x0F;  // the HID category
    for (int i = 0; i < fields.num_uuids16; i++)
        if (ble_uuid_u16(&fields.uuids16[i].u) == HID_SERVICE) hid = true;
    if (!hid) return 0;
    std::string name = fields.name ? std::string((const char *)fields.name, fields.name_len) : "";
    size_t n = 0;
    while (n < found.size() && ble_addr_cmp(&found[n].address, &d.addr) != 0) n++;
    if (n == found.size()) { found.push_back({d.addr, name, d.rssi}); changed(); }
    else if (!name.empty() && found[n].name != name) { found[n].name = name; changed(); }
    ESP_LOGI(TAG, "found %u: %s \"%s\" appearance 0x%04x, %d dBm", (unsigned)n, addressText(d.addr).c_str(), name.c_str(),
             fields.appearance_is_present ? fields.appearance : 0, d.rssi);
    return 0;
}

void Bluetooth::scan(int seconds)
{
    if (!running() && !start()) return;
    if (ble_gap_conn_active()) ble_gap_conn_cancel();  // a scan and a connection cannot both wait
    found.clear();
    ble_gap_disc_params params = {};
    params.filter_duplicates = 1;
    int rc = ble_gap_disc(ownAddressType, seconds * 1000, &params, scanEvent, nullptr);
    if (rc != 0) ESP_LOGE(TAG, "scan failed: %d", rc);
    else ESP_LOGI(TAG, "scanning for %d s", seconds);
}

// Connect to an address; the controller waits for the device to advertise.
static void connectTo(const ble_addr_t &address)
{
    if (ble_gap_disc_active()) ble_gap_disc_cancel();
    if (ble_gap_conn_active()) ble_gap_conn_cancel();
    ESP_LOGI(TAG, "connecting to %s", addressText(address).c_str());
    int rc = ble_gap_connect(ownAddressType, &address, CONNECT_TIMEOUT_MS, nullptr, connectionEvent, nullptr);
    if (rc) ESP_LOGW(TAG, "connect: %d", rc);
}

// While nothing is connected, wait for the bonded device, which advertises when a key wakes
// it, listening 30 ms in every 1.28 s, so it is connected within about a second and a
// quarter while the radio listens 2% of the time. The key that woke it is sent once
// connected.
static void reconnectLater()
{
    if (!synced || peer.conn != BLE_HS_CONN_HANDLE_NONE || ble_gap_conn_active() || ble_gap_disc_active()) return;
    connectingName.clear();  // a paired device has its saved name
    ble_addr_t peers[1];
    int count = 0;
    if (ble_store_util_bonded_peers(peers, &count, 1) != 0 || count == 0) return;
    ble_gap_conn_params params = {};
    params.scan_itvl = 0x0800;   // 1.28 s, in 0.625 ms units
    params.scan_window = 0x0030; // 30 ms
    params.itvl_min = 24;        // 30 ms, in 1.25 ms units
    params.itvl_max = 40;        // 50 ms
    params.latency = 0;
    params.supervision_timeout = 400;  // 4 s, in 10 ms units
    int rc = ble_gap_connect(ownAddressType, &peers[0], BLE_HS_FOREVER, &params, connectionEvent, nullptr);
    if (rc) ESP_LOGW(TAG, "waiting for %s: %d", addressText(peers[0]).c_str(), rc);
    else ESP_LOGI(TAG, "waiting for %s", addressText(peers[0]).c_str());
}

static void reconnect()
{
    if (ble_gap_conn_active()) ble_gap_conn_cancel();
    reconnectLater();
}

static void dump()
{
    if (peer.conn == BLE_HS_CONN_HANDLE_NONE) {
        ESP_LOGI(TAG, "not connected");
        return;
    }
    ble_gap_conn_desc desc;
    if (ble_gap_conn_find(peer.conn, &desc) == 0)
        ESP_LOGI(TAG, "connected to %s: encrypted %d, bonded %d, interval %d, latency %d", addressText(desc.peer_id_addr).c_str(),
                 desc.sec_state.encrypted, desc.sec_state.bonded, desc.conn_itvl, desc.conn_latency);
    ESP_LOGI(TAG, "report map %u bytes, %s", (unsigned)peer.map.size(), peer.ready ? "ready" : "setting up");
    for (const Report &r : peer.reports)
        ESP_LOGI(TAG, "report %d, type %d, handle %d%s", r.id, r.type, r.valueHandle, r.configurationHandle ? ", notifies" : "");
    for (const Field &f : peer.fields)
        ESP_LOGI(TAG, "field: report %d, page %02x, bits %d+%dx%d, %s, usages %04x-%04x (%u listed)", f.reportId, f.page,
                 f.offset, f.count, f.size, f.array ? "array" : "variable", f.usageMin, f.usageMax, (unsigned)f.usages.size());
}

std::string Bluetooth::connectedName()
{
    return peer.conn != BLE_HS_CONN_HANDLE_NONE ? peer.name : "";
}

uint32_t Bluetooth::changes()
{
    return changeCount;
}

bool Bluetooth::scanning()
{
    return running() && ble_gap_disc_active();
}

std::vector<std::string> Bluetooth::foundNames()
{
    std::vector<std::string> names;
    for (const Found &f : found) names.push_back(f.name.empty() ? addressText(f.address) : f.name);
    return names;
}

void Bluetooth::connectFound(int n)
{
    if (n < 0 || n >= (int)found.size()) return;
    connectingName = found[n].name;
    connectTo(found[n].address);
}

std::vector<Bluetooth::Paired> Bluetooth::paired()
{
    std::vector<Paired> out;
    if (!running()) return out;
    ble_addr_t peers[4];
    int count = 0;
    if (ble_store_util_bonded_peers(peers, &count, 4) != 0) return out;
    for (int i = 0; i < count; i++) {
        std::string name = savedName(peers[i]);
        out.push_back({addressText(peers[i]), name.empty() ? "Bluetooth device" : name});
    }
    return out;
}

void Bluetooth::forget(const std::string &address)
{
    ble_addr_t peers[4];
    int count = 0;
    if (!running() || ble_store_util_bonded_peers(peers, &count, 4) != 0) return;
    for (int i = 0; i < count; i++) {
        if (addressText(peers[i]) != address) continue;
        ble_gap_conn_desc desc;
        if (peer.conn != BLE_HS_CONN_HANDLE_NONE && ble_gap_conn_find(peer.conn, &desc) == 0 &&
            ble_addr_cmp(&desc.peer_id_addr, &peers[i]) == 0)
            ble_gap_terminate(peer.conn, BLE_ERR_REM_USER_CONN_TERM);
        if (ble_gap_conn_active()) ble_gap_conn_cancel();  // no longer waiting for it
        ble_store_util_delete_peer(&peers[i]);
        saveName(peers[i], "", true);
        ESP_LOGI(TAG, "forgot %s", address.c_str());
    }
    changed();
}

bool Bluetooth::takePasskey(uint32_t &passkey)
{
    if (!passkeyPending) return false;
    passkeyPending = false;
    passkey = passkeyShown;
    return true;
}

void Bluetooth::console(const char *command)
{
    if (strcmp(command, "start") == 0) start();
    else if (strcmp(command, "stop") == 0) stop();
    else if (strcmp(command, "scan") == 0) scan(10);
    else if (strncmp(command, "connect", 7) == 0) {
        size_t n = atoi(command + 7);
        if (n < found.size()) connectTo(found[n].address);
        else ESP_LOGW(TAG, "no device %u: scan first (bt scan)", (unsigned)n);
    }
    else if (strcmp(command, "reconnect") == 0) reconnect();
    else if (strcmp(command, "dump") == 0) dump();
    else if (strcmp(command, "forget") == 0) { ble_store_clear(); ESP_LOGI(TAG, "bonds forgotten"); }
    else if (strcmp(command, "memory") == 0) logMemory("now");
    else ESP_LOGW(TAG, "bt %s: no such command (start, stop, scan, connect N, reconnect, dump, forget, memory)", command);
}
