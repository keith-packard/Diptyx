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
// The simulator's stand-ins for the hardware and system calls the firmware makes: pins,
// the battery's ADC, the heap's sizes, the firmware's description, restarting, and the
// log, which goes to standard error.
#include "paths.h"
#include "sim.h"

#include "cardFs.h"
#include "device.h"
#include "driver/gpio.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "board.h"
#ifdef HAVE_TLSF
#include "tlsfHeap.h"
#endif
#include "esp_timer.h"
#include "mtp.h"
#include "ninep.h"
#include "clock.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/statvfs.h>
#endif
#include <unistd.h>

namespace Panels {
int busyLevel(gpio_num_t pin);
}

// The buttons read released (high: they pull to ground when pressed), USB power absent, and
// the power button up; presses arrive through Device's queue (host/sim.cpp). The panels' busy
// lines are their model's (host/panel.cpp).
int gpio_get_level(gpio_num_t pin)
{
    int busy = Panels::busyLevel(pin);
    if (busy >= 0) return busy;
    return pin == GPIO_NUM_16 || pin == GPIO_NUM_42 ? 0 : 1;
}

// The battery reads as a full one: 2.1 V at the divider, 4.2 V at the cell.
// Handles the firmware only checks are set: it reads nothing through a null one.
static int adcUnit, adcScheme;
esp_err_t adc_oneshot_new_unit(const adc_oneshot_unit_init_cfg_t *, adc_oneshot_unit_handle_t *unit)
{
    *unit = reinterpret_cast<adc_oneshot_unit_handle_t>(&adcUnit);
    return ESP_OK;
}
esp_err_t adc_oneshot_config_channel(adc_oneshot_unit_handle_t, adc_channel_t, const adc_oneshot_chan_cfg_t *) { return ESP_OK; }
esp_err_t adc_oneshot_read(adc_oneshot_unit_handle_t, adc_channel_t, int *raw) { *raw = 2600; return ESP_OK; }
esp_err_t adc_cali_create_scheme_curve_fitting(const adc_cali_curve_fitting_config_t *, adc_cali_handle_t *h)
{
    *h = reinterpret_cast<adc_cali_handle_t>(&adcScheme);
    return ESP_OK;
}
esp_err_t adc_cali_raw_to_voltage(adc_cali_handle_t, int, int *voltage) { *voltage = 2100; return ESP_OK; }

// As the device has: plenty of PSRAM, its internal RAM after startup; or with the emulated
// heap (--tlsf), what it holds, for the memory that heap stands for: PSRAM on a board with
// it, all of a board's memory without (the X3's).
#ifdef HAVE_TLSF
static bool emulated(unsigned caps) { return tlsfHeapActive() && (!BOARD_PSRAM || !(caps & MALLOC_CAP_INTERNAL)); }
#endif
size_t heap_caps_get_free_size(unsigned caps)
{
#ifdef HAVE_TLSF
    if (emulated(caps)) {
        size_t free, largest;
        long failures;
        tlsfHeapInfo(free, largest, failures);
        return free;
    }
#endif
    return caps & MALLOC_CAP_INTERNAL ? 160 * 1024 : 6 * 1024 * 1024;
}
size_t heap_caps_get_largest_free_block(unsigned caps)
{
#ifdef HAVE_TLSF
    if (emulated(caps)) {
        size_t free, largest;
        long failures;
        tlsfHeapInfo(free, largest, failures);
        return largest;
    }
#endif
    return caps & MALLOC_CAP_INTERNAL ? 100 * 1024 : 5 * 1024 * 1024;
}

const esp_app_desc_t *esp_app_get_description(void)
{
    static esp_app_desc_t description = {};
    if (!description.version[0]) {
        snprintf(description.version, sizeof description.version, "%s", SIM_VERSION);
        strcpy(description.project_name, "ereader");
    }
    return &description;
}

// A restart starts the program again, as the device's does (choosing a language, say).
void esp_restart(void)
{
    Sim::restart();
}

esp_err_t esp_vfs_fat_info(const char *, uint64_t *total, uint64_t *free)
{
    // $DUODECIMO_CARD_FREE_MB: a card of 32 GB with that much free, whatever the disk the
    // card's folder is on has: the firmware sizes its font cache by the card, and keeps
    // nothing on one nearly full, as a test machine's disk may be.
    if (const char *freeMb = getenv("DUODECIMO_CARD_FREE_MB")) {
        *total = 32ull << 30;
        *free = strtoull(freeMb, nullptr, 10) << 20;
        return ESP_OK;
    }
#ifdef _WIN32
    ULARGE_INTEGER available, size;
    if (!GetDiskFreeSpaceExA(Paths::card.c_str(), &available, &size, nullptr)) return ESP_FAIL;
    *total = size.QuadPart;
    *free = available.QuadPart;
    return ESP_OK;
#else
    struct statvfs st;
    if (statvfs(Paths::card.c_str(), &st) != 0) return ESP_FAIL;
    *total = (uint64_t)st.f_blocks * st.f_frsize;
    *free = (uint64_t)st.f_bavail * st.f_frsize;
    return ESP_OK;
#endif
}

extern "C" void host_log(char level, const char *tag, const char *fmt, ...)
{
    Clock::Uncounted simulators;   // the device's log costs it little; the host's is not its
    // With a console (--console), the log goes there as the device's goes to its port, its
    // lines formatted as ESP-IDF formats them, which a host reads (duodecimo.harness); debug
    // lines are left out, as the device's log level leaves them out.
    if (Sim::console && level != 'D') {
        // Written whole, as one line, so lines from other threads do not run into it.
        char text[1024];
        va_list ap;
        va_start(ap, fmt);
        int n = snprintf(text, sizeof text, "%c (%lld) %s: ", level, (long long)(esp_timer_get_time() / 1000), tag);
        vsnprintf(text + n, sizeof text - n, fmt, ap);
        va_end(ap);
        printf("%s\n", text);
        if (!Sim::verbose) return;
    }
    if (!Sim::verbose && level != 'E' && level != 'W') return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "%c %s: ", level, tag);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

void Device::startupProgress(const char *) {}

// The card is a folder: there is no FAT to check.
bool CardFs::check(bool, CardCheck::Report &, std::string &why)
{
    why = "the simulator's card is a folder";
    return false;
}

bool Mtp::inUse() { return false; }
bool Ninep::inUse() { return false; }
