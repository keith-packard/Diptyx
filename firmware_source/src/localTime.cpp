/*
 * SPDX-License-Identifier: MIT AND BSD-3-Clause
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
 *
 * The rule's parsing and the year's changes are adapted from picolibc's libc/time/tzset.c,
 * tzcalc_limits.c, month_lengths.c, and local.h (newlib's, from Arthur David Olson's tzcode),
 * whose notice follows; and the decision between standard and daylight time from its
 * lcltime_r.c, under Cygnus Support's notice after it.
 *
 * Copyright (c) 2002 Arthur David Olson
 * Copyright (c) 2002 Jeff Johnston <jjohnstn@redhat.com>
 *
 * Redistribution and use in source and binary forms, with or without modification, are
 * permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice, this list of
 *    conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice, this list of
 *    conditions and the following disclaimer in the documentation and/or other materials
 *    provided with the distribution.
 *
 * 3. Neither the name of the copyright holder nor the names of its contributors may be used
 *    to endorse or promote products derived from this software without specific prior
 *    written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS
 * OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
 * COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR
 * TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 * Copyright (c) 1994 Cygnus Support.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms are permitted provided that the above
 * copyright notice and this paragraph are duplicated in all such forms and that any
 * documentation, and/or other materials related to such distribution and use acknowledge
 * that the software was developed at Cygnus Support, Inc.  Cygnus Support, Inc. may not be
 * used to endorse or promote products derived from this software without specific prior
 * written permission.
 * THIS SOFTWARE IS PROVIDED ``AS IS'' AND WITHOUT ANY EXPRESS OR IMPLIED WARRANTIES,
 * INCLUDING, WITHOUT LIMITATION, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
 * PARTICULAR PURPOSE.
 */

#include "localTime.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

// picolibc's code, with the rule given rather than read from TZ, and its results in a
// structure of the caller's rather than the C library's globals, which stay UTC.
namespace {

const long SECSPERMIN = 60L;
const long SECSPERHOUR = 3600L;
const long SECSPERDAY = 86400L;
const int DAYSPERWEEK = 7;
const int YEAR_BASE = 1900;
const int EPOCH_YEAR = 1970;
const int EPOCH_WDAY = 4;
const int EPOCH_YEARS_SINCE_LEAP = 2;
const int EPOCH_YEARS_SINCE_CENTURY = 70;
const int EPOCH_YEARS_SINCE_LEAP_CENTURY = 370;
const int TZNAME_MIN = 3;
const int TZNAME_MAX = 10;

struct tzrule_t {
    char ch;
    int8_t m;       // month of year if ch is M
    int8_t n;       // week of month if ch is M
    int16_t d;      // day of week if ch is M, day of year if ch is J or D
    int32_t s;      // time of day in seconds
    time_t change;
    int32_t offset; // seconds west of UTC, as in timezone
};

struct tzinfo_t {
    int north;
    int year;
    bool daylight;
    tzrule_t rule[2];
};

const uint8_t month_lengths[2][12] = {
    {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31},
    {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31},
};

int isleap(int y)
{
    return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);
}

// tzset's parsing; false where it would bail (to GMT).
bool parseRule(const char *tzenv, tzinfo_t &info)
{
    unsigned short hh, mm, ss, m, w, d;
    int sign, n;
    int i, ch;
    bool dst_valid = false;
    char new_tzname[2][TZNAME_MAX + 2];
    tzrule_t new_tzrule[2] = {};

    if (*tzenv == ':')
        ++tzenv;

    if (*tzenv == '<') {
        ++tzenv;
        if (sscanf(tzenv, "%11[-+0-9A-Za-z]%n", new_tzname[0], &n) <= 0 || n < TZNAME_MIN ||
            TZNAME_MAX < n || '>' != tzenv[n])
            return false;
        ++tzenv;
    } else {
        if (sscanf(tzenv, "%11[A-Za-z]%n", new_tzname[0], &n) <= 0 || n < TZNAME_MIN || TZNAME_MAX < n)
            return false;
    }
    tzenv += n;

    sign = 1;
    if (*tzenv == '-') {
        sign = -1;
        ++tzenv;
    } else if (*tzenv == '+')
        ++tzenv;

    mm = 0;
    ss = 0;
    if (sscanf(tzenv, "%hu%n:%hu%n:%hu%n", &hh, &n, &mm, &n, &ss, &n) < 1)
        return false;
    new_tzrule[0].offset = sign * (ss + SECSPERMIN * mm + SECSPERHOUR * hh);
    tzenv += n;

    if (*tzenv == '<') {
        ++tzenv;
        if (sscanf(tzenv, "%11[-+0-9A-Za-z]%n", new_tzname[1], &n) <= 0 && tzenv[0] == '>')
            goto done;
        else if (n < TZNAME_MIN || TZNAME_MAX < n || '>' != tzenv[n])
            return false;
        ++tzenv;
    } else {
        if (sscanf(tzenv, "%11[A-Za-z]%n", new_tzname[1], &n) <= 0)
            goto done;
        else if (n < TZNAME_MIN || TZNAME_MAX < n)
            return false;
    }
    tzenv += n;

    sign = 1;
    if (*tzenv == '-') {
        sign = -1;
        ++tzenv;
    } else if (*tzenv == '+')
        ++tzenv;

    hh = 0;
    mm = 0;
    ss = 0;
    n = 0;
    if (sscanf(tzenv, "%hu%n:%hu%n:%hu%n", &hh, &n, &mm, &n, &ss, &n) <= 0)
        new_tzrule[1].offset = new_tzrule[0].offset - 3600;
    else
        new_tzrule[1].offset = sign * (ss + SECSPERMIN * mm + SECSPERHOUR * hh);
    dst_valid = true;
    tzenv += n;

    for (i = 0; i < 2; ++i) {
        if (*tzenv == ',')
            ++tzenv;
        if (*tzenv == 'M') {
            if (sscanf(tzenv, "M%hu%n.%hu%n.%hu%n", &m, &n, &w, &n, &d, &n) != 3 || m < 1 || m > 12 ||
                w < 1 || w > 5 || d > 6)
                return false;
            new_tzrule[i].ch = 'M';
            new_tzrule[i].m = m;
            new_tzrule[i].n = w;
            new_tzrule[i].d = d;
            tzenv += n;
        } else {
            char *end;
            if (*tzenv == 'J') {
                ch = 'J';
                ++tzenv;
            } else
                ch = 'D';
            d = strtoul(tzenv, &end, 10);
            // Unspecified: the US rules since 2007 (M3.2.0,M11.1.0).
            if (end == tzenv) {
                if (i == 0) {
                    new_tzrule[0].ch = 'M';
                    new_tzrule[0].m = 3;
                    new_tzrule[0].n = 2;
                    new_tzrule[0].d = 0;
                } else {
                    new_tzrule[1].ch = 'M';
                    new_tzrule[1].m = 11;
                    new_tzrule[1].n = 1;
                    new_tzrule[1].d = 0;
                }
            } else {
                new_tzrule[i].ch = ch;
                new_tzrule[i].d = d;
            }
            tzenv = end;
        }

        // the default time is 02:00:00; POSIX.1-2024 allows a signed time
        hh = 2;
        mm = 0;
        ss = 0;
        n = 0;
        sign = 1;
        if (*tzenv == '/') {
            ++tzenv;
            if (*tzenv == '-') {
                sign = -1;
                ++tzenv;
            } else if (*tzenv == '+')
                ++tzenv;
            if (sscanf(tzenv, "%hu%n:%hu%n:%hu%n", &hh, &n, &mm, &n, &ss, &n) <= 0)
                return false;
        }
        new_tzrule[i].s = sign * (ss + SECSPERMIN * mm + SECSPERHOUR * hh);
        tzenv += n;
    }

done:
    if (!dst_valid)
        new_tzrule[1] = new_tzrule[0];
    info.rule[0] = new_tzrule[0];
    info.rule[1] = new_tzrule[1];
    info.year = 0;
    info.daylight = new_tzrule[0].offset != new_tzrule[1].offset;
    return true;
}

// __tzcalc_limits: each rule's change in the year, in UTC.
int tzcalc_limits(tzinfo_t &info, int year)
{
    long days, year_days, years;
    int i, j;

    if (year < EPOCH_YEAR)
        return 0;
    info.year = year;
    years = (year - EPOCH_YEAR);
    year_days = years * 365 + (years - 1 + EPOCH_YEARS_SINCE_LEAP) / 4 -
                (years - 1 + EPOCH_YEARS_SINCE_CENTURY) / 100 +
                (years - 1 + EPOCH_YEARS_SINCE_LEAP_CENTURY) / 400;

    for (i = 0; i < 2; ++i) {
        if (info.rule[i].ch == 'J') {
            // The Julian day n (1 <= n <= 365), converted to yday
            days = year_days + info.rule[i].d + (isleap(year) && info.rule[i].d >= 60);
            --days;
        } else if (info.rule[i].ch == 'D')
            days = year_days + info.rule[i].d;
        else {
            const int yleap = isleap(year);
            int m_day, m_wday, wday_diff;
            const uint8_t *const ip = month_lengths[yleap];

            days = year_days;
            for (j = 1; j < info.rule[i].m; ++j)
                days += ip[j - 1];
            m_wday = (int)((EPOCH_WDAY + days) % DAYSPERWEEK);
            wday_diff = info.rule[i].d - m_wday;
            if (wday_diff < 0)
                wday_diff += DAYSPERWEEK;
            m_day = (info.rule[i].n - 1) * DAYSPERWEEK + wday_diff;
            while (m_day >= ip[j - 1])
                m_day -= DAYSPERWEEK;
            days += m_day;
        }
        // the change-over time in GMT form, by adding the offset
        info.rule[i].change = (time_t)days * SECSPERDAY + info.rule[i].s + info.rule[i].offset;
    }
    info.north = (info.rule[0].change < info.rule[1].change);
    return 1;
}

} // namespace

bool localTimeByRule(time_t t, const std::string &rule, struct tm &out)
{
    tzinfo_t info;
    if (rule.empty() || !parseRule(rule.c_str(), info))
        return false;
    struct tm utc;
    if (!gmtime_r(&t, &utc))
        return false;
    // lcltime_r's choice between standard and daylight time, by the year's changes
    int isdst = 0;
    if (info.daylight) {
        int year = utc.tm_year + YEAR_BASE;
        if (tzcalc_limits(info, year))
            isdst = info.north ? (t >= info.rule[0].change && t < info.rule[1].change)
                               : (t >= info.rule[0].change || t < info.rule[1].change);
    }
    time_t local = t - info.rule[isdst].offset;
    if (!gmtime_r(&local, &out))
        return false;
    out.tm_isdst = isdst;
    return true;
}
