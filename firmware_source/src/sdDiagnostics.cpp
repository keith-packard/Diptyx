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

#include "sdDiagnostics.h"
#include "esp_log.h"
#include "nvs.h"
#include "esp_system.h"

static const char *TAG = "SD_DIAG";

#define SD_DIAG_EVENTS 16

struct SdDiagEvent {
    uint32_t boot;      // value of SdDiagStats::boots when this happened
    int32_t firstError; // esp_err_t of the first attempt
    int32_t result;     // esp_err_t of the last attempt
    uint8_t wakeup;     // esp_sleep_wakeup_cause_t
    uint8_t reset;      // esp_reset_reason_t
    uint8_t attempts;
};

struct SdDiagStats {
    uint32_t version;
    uint32_t boots;             // mount calls at boot
    uint32_t sleepWakeBoots;    // of those, boots out of deep sleep
    uint32_t retried;           // mounts that succeeded after more than one attempt
    uint32_t failed;            // mounts that never succeeded
    uint32_t resets[ESP_RST_CPU_LOCKUP + 1]; // boots by esp_reset_reason_t
    uint32_t nextEvent;
    SdDiagEvent events[SD_DIAG_EVENTS]; // ring of retried or failed mounts
};

static const uint32_t SD_DIAG_VERSION = 3;

static bool load(nvs_handle_t handle, SdDiagStats *stats)
{
    size_t size = sizeof(*stats);
    if(nvs_get_blob(handle, "stats", stats, &size) == ESP_OK && size == sizeof(*stats) && stats->version == SD_DIAG_VERSION) return true;
    *stats = {};
    stats->version = SD_DIAG_VERSION;
    return false;
}

void sdDiagRecordMount(esp_sleep_wakeup_cause_t wakeupReason, int attempts, esp_err_t firstError, esp_err_t result)
{
    nvs_handle_t handle;
    if(nvs_open("sddiag", NVS_READWRITE, &handle) != ESP_OK) return;
    SdDiagStats stats;
    load(handle, &stats);
    stats.boots++;
    esp_reset_reason_t reset = esp_reset_reason();
    if(reset <= ESP_RST_CPU_LOCKUP) stats.resets[reset]++;
    if(wakeupReason != ESP_SLEEP_WAKEUP_UNDEFINED) stats.sleepWakeBoots++;
    if(result != ESP_OK) stats.failed++;
    else if(attempts > 1) stats.retried++;
    if(result != ESP_OK || attempts > 1)
    {
        SdDiagEvent &event = stats.events[stats.nextEvent++ % SD_DIAG_EVENTS];
        event.boot = stats.boots;
        event.firstError = firstError;
        event.result = result;
        event.wakeup = wakeupReason;
        event.reset = reset;
        event.attempts = attempts;
    }
    nvs_set_blob(handle, "stats", &stats, sizeof(stats));
    nvs_commit(handle);
    nvs_close(handle);
}

void sdDiagPrint()
{
    nvs_handle_t handle;
    if(nvs_open("sddiag", NVS_READONLY, &handle) != ESP_OK)
    {
        ESP_LOGI(TAG, "no SD mount record");
        return;
    }
    SdDiagStats stats;
    load(handle, &stats);
    nvs_close(handle);
    ESP_LOGI(TAG, "boots %lu, from deep sleep %lu, retried %lu, failed %lu",
             stats.boots, stats.sleepWakeBoots, stats.retried, stats.failed);
    for(int reason = 0; reason <= ESP_RST_CPU_LOCKUP; reason++)
    {
        if(stats.resets[reason]) ESP_LOGI(TAG, "reset reason %d: %lu boots", reason, stats.resets[reason]);
    }
    uint32_t count = stats.nextEvent < SD_DIAG_EVENTS ? stats.nextEvent : SD_DIAG_EVENTS;
    for(uint32_t i = stats.nextEvent - count; i < stats.nextEvent; i++)
    {
        const SdDiagEvent &event = stats.events[i % SD_DIAG_EVENTS];
        ESP_LOGI(TAG, "boot %lu: reset %u, wakeup %u, %u attempts, first %s, last %s", event.boot, event.reset,
                 event.wakeup, event.attempts, esp_err_to_name(event.firstError), esp_err_to_name(event.result));
    }
}
