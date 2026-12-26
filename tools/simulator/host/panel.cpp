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
// The panels, as the firmware's own driver (epd5in83b_V2.cpp, edpif.cpp) drives them: its
// chip selects and data/command lines, and the bytes it sends over SPI, are read as the
// panels' controllers read them (panelDecoder.h), so each refresh's waveform is known, and
// with the modeled time (--model) each panel's busy line stays low for as long as the
// device's does: a refresh by its waveform's frames at its PLL's rate, the boosters coming up
// at power on. Transfers take the bus's time. Without --model, the panels are never busy.
//
// The times are fitted to the device's (2026-12-19, its "panel wait" and job lines with
// -D DIPTYX_PROFILE): 27 us a transaction and 0.478 us a byte at the bus's 20 MHz; a refresh's
// waits, less the driver's 20 ms polling, by the frames seen, else 10 ms a frame at 100 Hz
// and 60 ms more; and 150 ms for the boosters.
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "epdif.h"
#include "panelDecoder.h"
#include "clock.h"
#include "device.h"
#include "paths.h"
#include "renderer.h"
#include "sim.h"

#include <condition_variable>
#include <mutex>
#include <thread>

namespace {

struct Panel {
    PanelDecoder decoder;
    bool selected = false;
    int64_t busyUntil = 0;
};
Panel panels[2];   // left, right
std::mutex lock;

const double TRANSACTION_US = 27, BYTE_US = 0.478;
const int64_t POWER_ON_US = 150000, POWER_OFF_US = 40000;

int64_t refreshUs(int frames, int hertz)
{
    // Measured on the device, by the frames the waveform computes to (at 100 Hz).
    static const struct { int frames; int64_t us; } MEASURED[] = {
        {15, 218000}, {17, 238000}, {36, 377000}, {118, 1204000},
    };
    if (hertz == 100)
        for (const auto &m : MEASURED)
            if (m.frames == frames) return m.us;
    return (int64_t)frames * 1000000 / std::max(hertz, 1) + 60000;
}

int sideOf(int pin)
{
    if (pin == CS_PIN_LEFT || pin == DC_PIN_LEFT || pin == BUSY_PIN_LEFT || pin == RST_PIN_LEFT) return 0;
    if (pin == CS_PIN_RIGHT || pin == DC_PIN_RIGHT || pin == BUSY_PIN_RIGHT || pin == RST_PIN_RIGHT) return 1;
    return -1;
}

// The busy lines' interrupts (with --model): each panel's line rises when its busyUntil comes,
// which a model thread of its own (edges) waits for on the clock, calling the handler the
// firmware added if its interrupt is enabled for a rising edge. All of it is under the clock's
// lock.
struct Edge {
    gpio_isr_t handler = nullptr;
    void *argument = nullptr;
    bool rising = false, enabled = false;
    int64_t at = INT64_MAX;   // the next rise, or INT64_MAX
};
Edge edges[2];
void *edgeWaiters = nullptr;
int64_t edgeGivenAt = 0;
bool edgesChanged = false;

void watchEdges()
{
    for (;;) {
        std::unique_lock<std::mutex> held = Clock::lock();
        int64_t at = std::min(edges[0].at, edges[1].at);
        edgesChanged = false;
        if (Clock::wait(held, [] { return edgesChanged; }, at, edgeWaiters, edgeGivenAt)) continue;
        std::pair<gpio_isr_t, void *> fire[2];
        int fired = 0;
        for (Edge &e : edges)
            if (e.at <= at) {
                e.at = INT64_MAX;
                if (e.handler && e.rising && e.enabled) fire[fired++] = {e.handler, e.argument};
            }
        held.unlock();
        for (int i = 0; i < fired; i++) fire[i].first(fire[i].second);
    }
}

// A panel's line falls now, rising at until.
void busyFrom(int side, int64_t until)
{
    if (!Clock::modeled) return;
    std::unique_lock<std::mutex> held = Clock::lock();
    edges[side].at = until;
    edgesChanged = true;
    edgeGivenAt = Clock::give(held, edgeWaiters);
}

int busySide(gpio_num_t pin)
{
    return pin == BUSY_PIN_LEFT ? 0 : pin == BUSY_PIN_RIGHT ? 1 : -1;
}

}

esp_err_t gpio_isr_handler_add(gpio_num_t pin, gpio_isr_t handler, void *argument)
{
    int side = busySide(pin);
    if (side < 0 || !Clock::modeled) return ESP_OK;
    static bool started = false;
    {
        std::unique_lock<std::mutex> held = Clock::lock();
        edges[side].handler = handler;
        edges[side].argument = argument;
        if (started) return ESP_OK;
        started = true;
    }
    // A model thread from its start, as a task is (host/freertos.cpp).
    std::mutex startLock;
    std::condition_variable startCv;
    bool joined = false;
    std::thread([&] {
        Sim::hostThread();
        Clock::joinModel();
        {
            std::lock_guard<std::mutex> g(startLock);
            joined = true;
            startCv.notify_all();
        }
        watchEdges();
    }).detach();
    std::unique_lock<std::mutex> g(startLock);
    startCv.wait(g, [&] { return joined; });
    return ESP_OK;
}

esp_err_t gpio_set_intr_type(gpio_num_t pin, gpio_int_type_t type)
{
    int side = busySide(pin);
    if (side < 0 || !Clock::modeled) return ESP_OK;
    std::unique_lock<std::mutex> held = Clock::lock();
    edges[side].rising = type == GPIO_INTR_POSEDGE || type == GPIO_INTR_ANYEDGE;
    return ESP_OK;
}

static esp_err_t enableEdge(gpio_num_t pin, bool on)
{
    int side = busySide(pin);
    if (side < 0 || !Clock::modeled) return ESP_OK;
    std::unique_lock<std::mutex> held = Clock::lock();
    edges[side].enabled = on;
    return ESP_OK;
}

esp_err_t gpio_intr_enable(gpio_num_t pin) { return enableEdge(pin, true); }
esp_err_t gpio_intr_disable(gpio_num_t pin) { return enableEdge(pin, false); }

esp_err_t gpio_set_level(gpio_num_t pin, uint32_t level)
{
    int side = sideOf(pin);
    if (side < 0) return ESP_OK;
    std::lock_guard<std::mutex> g(lock);
    Panel &p = panels[side];
    if (pin == CS_PIN_LEFT || pin == CS_PIN_RIGHT) p.selected = level == 0;
    else if (pin == DC_PIN_LEFT || pin == DC_PIN_RIGHT) p.decoder.data = level != 0;
    return ESP_OK;
}

namespace Panels {
// A panel's busy line, as gpio_get_level reads it (host/platform.cpp): low while busy; -1
// for a pin that is not one.
int busyLevel(gpio_num_t pin)
{
    if (pin != BUSY_PIN_LEFT && pin != BUSY_PIN_RIGHT) return -1;
    if (!Clock::modeled) return 1;
    std::lock_guard<std::mutex> g(lock);
    return Clock::now() >= panels[sideOf(pin)].busyUntil ? 1 : 0;
}
}

esp_err_t spi_bus_initialize(spi_host_device_t, const spi_bus_config_t *, int) { return ESP_OK; }
esp_err_t spi_bus_add_device(spi_host_device_t, const spi_device_interface_config_t *, spi_device_handle_t *handle)
{
    static int device;
    *handle = reinterpret_cast<spi_device_handle_t>(&device);
    return ESP_OK;
}
esp_err_t spi_bus_remove_device(spi_device_handle_t) { return ESP_OK; }
esp_err_t spi_bus_free(spi_host_device_t) { return ESP_OK; }

esp_err_t spi_device_transmit(spi_device_handle_t, spi_transaction_t *t)
{
    size_t bytes = (t->length + 7) / 8;
    const uint8_t *data = static_cast<const uint8_t *>(t->tx_buffer);
    int64_t at = Clock::now();
    // Every byte sent, with the panel and data/command line it went to
    // ($DUODECIMO_PANEL_TRACE), for comparing what two builds of the driver send.
    static const char *tracePath = Paths::environment("PANEL_TRACE");
    static FILE *trace = tracePath ? fopen(tracePath, "wb") : nullptr;
    if (trace) {
        Clock::Uncounted uncounted;
        std::lock_guard<std::mutex> g(lock);
        for (int side = 0; side < 2; side++)
            if (panels[side].selected) {
                uint8_t head[2] = {(uint8_t)side, (uint8_t)panels[side].decoder.data};
                fwrite(head, 1, 2, trace);
                fwrite(data, 1, bytes, trace);
            }
        fflush(trace);
    }
    bool shown[2] = {false, false};
    int64_t busy[2] = {0, 0};
    {
        std::lock_guard<std::mutex> g(lock);
        for (int side = 0; side < 2; side++) {
            Panel &p = panels[side];
            if (!p.selected) continue;
            int64_t before = p.busyUntil;
            for (size_t i = 0; i < bytes; i++) {
                switch (p.decoder.byte(data[i])) {
                case PanelDecoder::REFRESH:
                    p.busyUntil = at + refreshUs(p.decoder.frames(), p.decoder.hertz());
                    shown[side] = true;
                    break;
                case PanelDecoder::POWER_ON: p.busyUntil = at + POWER_ON_US; break;
                case PanelDecoder::POWER_OFF: p.busyUntil = at + POWER_OFF_US; break;
                default: break;
                }
            }
            if (p.busyUntil != before) busy[side] = p.busyUntil;
        }
    }
    for (int side = 0; side < 2; side++)
        if (busy[side]) busyFrom(side, busy[side]);
    // A refresh shows the page the driver records as shown on that panel.
    for (int side = 0; side < 2; side++)
        if (shown[side])
            if (Renderer *r = Device::getInstance().renderer)
                if (const unsigned char *page = r->epd.shown(side == 0)) Sim::showPage(side == 0, page);
    Clock::spend((int64_t)(TRANSACTION_US + BYTE_US * bytes));
    return ESP_OK;
}
