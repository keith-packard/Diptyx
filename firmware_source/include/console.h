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

#pragma once

#include <cstdint>

// The console's commands that drive the interface, shared by the firmware and the simulator,
// so a host's tests (duodecimo.harness) drive either the same way: "press NAME", "open PATH",
// "library", "chapter N", "screen", "set NAME[=VALUE]", "select NAME", "show NAME", "type
// TEXT", "key NAME", "wifi examples on|off", "cache stats|reset|budget|forget", "profile", and
// "ping". Each line is taken where it arrives (the device's USB task, the simulator's console
// thread); what the main loop must do is asked of it and done in serve. The device's own
// commands (its hardware, radios, and card) are the firmware's, in main.cpp.
namespace Console {
// A line from the host: true if it is one of these commands, answered or asked of the main
// loop, false for the platform to take.
bool line(const char *text);
// The main loop's part, in each pass: the requests lines left, done. Whether any was, which
// owes the host a "ready" once its drawing is shown; a notice drawn or ended is noted in
// noticeShown, which the main loop keeps.
bool serve(bool &noticeShown);
// Whether a request waits that needs the library listed first.
bool needsLibrary();
// When the last line came, for standby's wake and the idle timeout (esp_timer's clock).
int64_t lastLineAt();
// Set by the main loop as it starts: "screen" before then says the device is starting.
extern volatile bool mainLoopRunning;
} // namespace Console
