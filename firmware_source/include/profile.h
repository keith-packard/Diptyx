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

// Where a layout's time goes on the device: time and calls added up per component, logged
// per phase of opening a book (profileReport), with the phases' times (PROFILE_LOG). Spans
// nest: a picture's time includes the zip reads it makes, a zip read the card reads, and the
// parser's visits all that they do. Built only with -D DIPTYX_PROFILE (in platformio.ini's
// build_flags), as each span costs about 2 us, and measuring alone is 33,000 spans in a
// long chapter; otherwise the spans and reports compile to nothing.
#pragma once
#include <stdint.h>
#include "esp_timer.h"
#include "esp_log.h"

#ifdef __cplusplus
extern "C" {
#endif
enum {
    PROFILE_CARD,       // reads from a book's zip on the card (miniz's file reads)
    PROFILE_ZIP,        // zip entries read whole or streamed: card reads and inflating
    PROFILE_FONT_READ,  // reads from a font file on the card (FreeType's stream)
    PROFILE_GLYPH,      // glyphs loaded and rendered (cache misses), with their font reads
    PROFILE_TEXT,       // characters drawn into the frame, with any glyphs they load
    PROFILE_STYLE,      // style sheets matched against an element
    PROFILE_IMAGE,      // pictures read, decoded, resized, and dithered
    PROFILE_IMAGE_SIZE, // pictures' sizes read from their headers
    PROFILE_VISIT,      // the layout's visits of each element and text node
    PROFILE_MEASURE,    // characters measured for line breaking
    PROFILE_HYPHEN,     // words hyphenated to fit a line
    PROFILE_LINE,       // lines finished: set, justified, and drawn (with their text)
    PROFILE_CHAPTER,    // chapters' files read from the book (with their zip reads)
    PROFILE_PARSE,      // chapters parsed and laid out (with their visits)
    PROFILE_ENGRAVING,  // engravings decoded and drawn, for notices
    PROFILE_COUNT
};
extern int64_t profileUs[PROFILE_COUNT];
extern uint32_t profileCalls[PROFILE_COUNT];
#ifdef DIPTYX_PROFILE
#define PROFILE_ADD(which, from) (profileUs[which] += esp_timer_get_time() - (from), profileCalls[which]++)
#define PROFILE_NOW() esp_timer_get_time()
#define PROFILE_LOG(tag, ...) ESP_LOGI(tag, __VA_ARGS__)
#else
#define PROFILE_ADD(which, from) ((void)(from))
#define PROFILE_NOW() ((int64_t)0)
#define PROFILE_LOG(tag, ...) do { if (0) ESP_LOGI(tag, __VA_ARGS__); } while (0) // its values still used
#endif
#ifdef __cplusplus
}

#ifdef DIPTYX_PROFILE
struct ProfileSpan {
    int which;
    int64_t from;
    explicit ProfileSpan(int which) : which(which), from(esp_timer_get_time()) {}
    ~ProfileSpan()
    {
        profileUs[which] += esp_timer_get_time() - from;
        profileCalls[which]++;
    }
};

// Log the time each component took since the last report, as phase.
void profileReport(const char *phase);
#else
struct ProfileSpan {
    explicit ProfileSpan(int) {}
};
static inline void profileReport(const char *) {}
#endif
#endif
