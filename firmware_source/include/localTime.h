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

#include <ctime>
#include <string>

// Local time by a POSIX TZ rule ("PST8PDT,M3.2.0,M11.1.0", "<+0530>-5:30", "CET-1CEST,
// M3.5.0,M10.5.0/3"), without the C library's time zone, which stays UTC: FatFS stamps and
// reads FAT's times in the C library's zone, and the card's times are UTC, as Linux writes
// them, so the same file has the same time whatever zone is shown and however long since
// boot. Only what shows a time to a person converts to the local zone, here.
//
// localTimeByRule fills out with t in the rule's zone and returns true; false (out left as
// it was) when the rule cannot be read.
bool localTimeByRule(time_t t, const std::string &rule, struct tm &out);
