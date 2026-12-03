#pragma once

#include "esp_err.h"
#include "esp_sleep.h"

// A persistent record of SD card mount attempts, kept in NVS so it survives the
// shutdown that follows a failed mount. A 2400 bps line coding change on the USB
// console prints it.

void sdDiagRecordMount(esp_sleep_wakeup_cause_t wakeupReason, int attempts, esp_err_t firstError, esp_err_t result);
void sdDiagPrint();
