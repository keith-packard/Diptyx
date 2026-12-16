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
// The simulator's FreeRTOS: tasks are threads, semaphores and notifications condition
// variables, critical sections one recursive lock (host/freertos.cpp).
#pragma once
#include <stdint.h>
#include "esp_heap_caps.h"
typedef uint32_t TickType_t;
typedef int BaseType_t;
typedef unsigned UBaseType_t;
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define pdTICKS_TO_MS(t) ((uint32_t)(t))
#define portTICK_PERIOD_MS 1
#define portMAX_DELAY ((TickType_t)0xffffffff)
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define pdFAIL 0
#define IRAM_ATTR
#define RTC_NOINIT_ATTR
#define RTC_DATA_ATTR
#define EXT_RAM_BSS_ATTR
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
void hostEnterCritical(void);
void hostExitCritical(void);
#define taskENTER_CRITICAL(mux) hostEnterCritical()
#define taskEXIT_CRITICAL(mux) hostExitCritical()
#define taskENTER_CRITICAL_ISR(mux) hostEnterCritical()
#define taskEXIT_CRITICAL_ISR(mux) hostExitCritical()
#define portENTER_CRITICAL(mux) hostEnterCritical()
#define portEXIT_CRITICAL(mux) hostExitCritical()
#define portYIELD_FROM_ISR(x) ((void)(x))
