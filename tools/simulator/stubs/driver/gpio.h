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
// The simulator's GPIO: buttons read released (the host queues presses instead), the USB
// power/power-button inputs read as idle, and other pins start as inputs. Writes are
// recorded and queryable, including GPIO_NUM_48, the blue LED. The trace is a bounded ring
// of changes; tests reset it and inspect it, and the simulator's own run leaves it.
#pragma once
#include <array>
#include <cstddef>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    GPIO_NUM_NC = -1, GPIO_NUM_0 = 0, GPIO_NUM_1, GPIO_NUM_2, GPIO_NUM_3, GPIO_NUM_4, GPIO_NUM_5, GPIO_NUM_6,
    GPIO_NUM_7, GPIO_NUM_8, GPIO_NUM_9, GPIO_NUM_10, GPIO_NUM_11, GPIO_NUM_12, GPIO_NUM_13, GPIO_NUM_14,
    GPIO_NUM_15, GPIO_NUM_16, GPIO_NUM_17, GPIO_NUM_18, GPIO_NUM_19, GPIO_NUM_20, GPIO_NUM_21,
    GPIO_NUM_26 = 26, GPIO_NUM_27, GPIO_NUM_28, GPIO_NUM_29, GPIO_NUM_30, GPIO_NUM_31, GPIO_NUM_32,
    GPIO_NUM_33, GPIO_NUM_34, GPIO_NUM_35, GPIO_NUM_36, GPIO_NUM_37, GPIO_NUM_38, GPIO_NUM_39,
    GPIO_NUM_40, GPIO_NUM_41, GPIO_NUM_42, GPIO_NUM_43, GPIO_NUM_44, GPIO_NUM_45, GPIO_NUM_46,
    GPIO_NUM_47, GPIO_NUM_48, GPIO_NUM_MAX,
} gpio_num_t;
typedef enum { GPIO_MODE_DISABLE, GPIO_MODE_INPUT, GPIO_MODE_OUTPUT, GPIO_MODE_INPUT_OUTPUT } gpio_mode_t;
typedef enum { GPIO_PULLUP_DISABLE, GPIO_PULLUP_ENABLE } gpio_pullup_t;
typedef enum { GPIO_PULLDOWN_DISABLE, GPIO_PULLDOWN_ENABLE } gpio_pulldown_t;
typedef enum { GPIO_INTR_DISABLE, GPIO_INTR_POSEDGE, GPIO_INTR_NEGEDGE, GPIO_INTR_ANYEDGE, GPIO_INTR_LOW_LEVEL, GPIO_INTR_HIGH_LEVEL } gpio_int_type_t;
typedef enum { GPIO_PULLUP_ONLY, GPIO_PULLDOWN_ONLY, GPIO_PULLUP_PULLDOWN, GPIO_FLOATING } gpio_pull_mode_t;
typedef struct { uint64_t pin_bit_mask; gpio_mode_t mode; gpio_pullup_t pull_up_en; gpio_pulldown_t pull_down_en; gpio_int_type_t intr_type; } gpio_config_t;
typedef void (*gpio_isr_t)(void *);

namespace simulator_gpio {
inline constexpr size_t kTraceSize = 256;
struct Change {
    gpio_num_t pin;
    uint32_t level;
};
inline std::array<uint32_t, GPIO_NUM_MAX> levels{};
inline std::array<bool, GPIO_NUM_MAX> outputs{};
inline std::array<Change, kTraceSize> trace{};
inline size_t traceCount = 0;

inline int get_level(gpio_num_t pin)
{
    if (pin == GPIO_NUM_16 || pin == GPIO_NUM_42)
        return 0;   // USB power and the power button read as idle/up
    const auto index = static_cast<size_t>(pin);
    if (index < levels.size() && outputs[index])
        return levels[index] ? 1 : 0;
    return 1;       // inputs, including the buttons, read released
}

inline esp_err_t set_level(gpio_num_t pin, uint32_t level)
{
    if (static_cast<int>(pin) < 0 || static_cast<int>(pin) >= static_cast<int>(GPIO_NUM_MAX))
        return ESP_ERR_INVALID_ARG;
    const auto index = static_cast<size_t>(pin);
    const uint32_t next = level ? 1 : 0;
    if (levels[index] == next)
        return ESP_OK;
    levels[index] = next;
    if (traceCount < kTraceSize)
        trace[traceCount++] = Change{pin, next};
    return ESP_OK;
}

inline esp_err_t set_direction(gpio_num_t pin, gpio_mode_t mode)
{
    if (static_cast<int>(pin) < 0 || static_cast<int>(pin) >= static_cast<int>(GPIO_NUM_MAX))
        return ESP_ERR_INVALID_ARG;
    outputs[static_cast<size_t>(pin)] = mode == GPIO_MODE_OUTPUT || mode == GPIO_MODE_INPUT_OUTPUT;
    return ESP_OK;
}

inline esp_err_t reset_pin(gpio_num_t pin)
{
    if (static_cast<int>(pin) < 0 || static_cast<int>(pin) >= static_cast<int>(GPIO_NUM_MAX))
        return ESP_ERR_INVALID_ARG;
    const auto index = static_cast<size_t>(pin);
    outputs[index] = false;
    levels[index] = 0;
    if (traceCount < kTraceSize)
        trace[traceCount++] = Change{pin, 0};
    return ESP_OK;
}

inline void reset_trace() { traceCount = 0; }

inline uint32_t level(gpio_num_t pin)
{
    return static_cast<int>(pin) >= 0 && static_cast<int>(pin) < static_cast<int>(GPIO_NUM_MAX)
        ? levels[static_cast<size_t>(pin)] : 0;
}

inline const Change &trace_entry(size_t index) { return trace[index]; }
}   // namespace simulator_gpio

inline int gpio_get_level(gpio_num_t pin) { return simulator_gpio::get_level(pin); }
static inline esp_err_t gpio_set_level(gpio_num_t pin, uint32_t level) { return simulator_gpio::set_level(pin, level); }
static inline esp_err_t gpio_hold_dis(gpio_num_t) { return ESP_OK; }
static inline esp_err_t gpio_hold_en(gpio_num_t) { return ESP_OK; }
static inline esp_err_t gpio_config(const gpio_config_t *) { return ESP_OK; }
static inline esp_err_t gpio_set_direction(gpio_num_t pin, gpio_mode_t mode) { return simulator_gpio::set_direction(pin, mode); }
static inline esp_err_t gpio_set_pull_mode(gpio_num_t, gpio_pull_mode_t) { return ESP_OK; }
static inline esp_err_t gpio_reset_pin(gpio_num_t pin) { return simulator_gpio::reset_pin(pin); }
static inline esp_err_t gpio_install_isr_service(int) { return ESP_OK; }
static inline esp_err_t gpio_isr_handler_add(gpio_num_t, gpio_isr_t, void *) { return ESP_OK; }
static inline esp_err_t gpio_isr_handler_remove(gpio_num_t) { return ESP_OK; }
static inline esp_err_t gpio_set_intr_type(gpio_num_t, gpio_int_type_t) { return ESP_OK; }
static inline esp_err_t gpio_intr_enable(gpio_num_t) { return ESP_OK; }
static inline esp_err_t gpio_intr_disable(gpio_num_t) { return ESP_OK; }
static inline esp_err_t gpio_wakeup_enable(gpio_num_t, gpio_int_type_t) { return ESP_OK; }
static inline esp_err_t gpio_wakeup_disable(gpio_num_t) { return ESP_OK; }
