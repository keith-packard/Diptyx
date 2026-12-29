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

#include "menuTitle.h"
#include "cardFolder.h"
#include "renderer.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <vector>

static const char *TAG = "menuTitle";

// The pictures, each a file named by its key's hash: the magic, the text's width, the
// picture's margin and ascent (16 bits each, least significant byte first), then the picture
// in the art's form. A few hundred bytes each; the folder is kept within a budget.
static const char *TITLE_DIR = "/sdcard/book_data/titles";
static const uint64_t TITLE_BUDGET = 256 * 1024;
static const char TITLE_MAGIC[8] = {'D', 'X', 'T', 'T', 'L', ' ', '1', '\n'};
static const size_t TITLE_HEADER = sizeof TITLE_MAGIC + 6;
// The most a picture's file may hold: a title across the page, at the largest menu text.
static const size_t TITLE_MOST = 32 * 1024;

static uint16_t word(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

// The file for the heading's text, sizes, and room, in the titles' face, named in the key: the
// face is built in, and a firmware with another (Twin Sans SemiBold's, before Didymus Bold)
// would otherwise draw the last one's pictures.
static std::string titlePath(const std::string &text, int pixels, int smaller, int room)
{
    uint32_t hash = 2166136261u;   // FNV-1a
    auto add = [&](const void *data, size_t n) {
        for (size_t i = 0; i < n; i++) hash = (hash ^ static_cast<const uint8_t *>(data)[i]) * 16777619u;
    };
    add(FontHandler::TITLE_FAMILY, strlen(FontHandler::TITLE_FAMILY));
    // And its bytes, so a new build of the same face makes them anew.
    uint32_t bytes = (uint32_t)FontHandler::titleFaceBytes();
    add(&bytes, sizeof bytes);
    add(text.data(), text.size());
    int sizes[] = {pixels, smaller, room};
    add(sizes, sizeof sizes);
    char name[32];
    snprintf(name, sizeof name, "/%08lx-%d", (unsigned long)hash, pixels);
    return std::string(TITLE_DIR) + name;
}

static bool readTitle(Renderer &renderer, const std::string &path, MenuTitle &title)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return false;
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    std::vector<uint8_t> data;
    bool ok = (size_t)st.st_size > TITLE_HEADER + 4 && (size_t)st.st_size <= TITLE_MOST;
    if (ok) {
        data.resize(st.st_size);
        ok = fread(data.data(), 1, data.size(), f) == data.size() && memcmp(data.data(), TITLE_MAGIC, sizeof TITLE_MAGIC) == 0;
    }
    fclose(f);
    if (!ok) return false;
    title.width = word(&data[sizeof TITLE_MAGIC]);
    title.margin = word(&data[sizeof TITLE_MAGIC + 2]);
    title.ascent = word(&data[sizeof TITLE_MAGIC + 4]);
    title.picture = renderer.holdPicture(std::vector<uint8_t>(data.begin() + TITLE_HEADER, data.end()));
    return true;
}

static void writeTitle(const std::string &path, const MenuTitle &title, const std::vector<uint8_t> &runs)
{
    mkdir("/sdcard/book_data", 0777);
    mkdir(TITLE_DIR, 0777);
    trimCardFolder(TITLE_DIR, TITLE_BUDGET);
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) return;
    uint8_t header[TITLE_HEADER];
    memcpy(header, TITLE_MAGIC, sizeof TITLE_MAGIC);
    int values[] = {title.width, title.margin, title.ascent};
    for (int i = 0; i < 3; i++) {
        header[sizeof TITLE_MAGIC + 2 * i] = (uint8_t)values[i];
        header[sizeof TITLE_MAGIC + 2 * i + 1] = (uint8_t)(values[i] >> 8);
    }
    bool ok = fwrite(header, 1, sizeof header, f) == sizeof header && fwrite(runs.data(), 1, runs.size(), f) == runs.size();
    if (fclose(f) != 0 || !ok) {
        ESP_LOGW(TAG, "%s: not written", path.c_str());
        remove(path.c_str());
    }
}

bool menuTitle(Renderer &renderer, const std::string &text, int pixels, int smaller, int room, MenuTitle &title)
{
    std::string path = titlePath(text, pixels, smaller, room);
    if (readTitle(renderer, path, title)) return true;
    // Set once in the titles' face, captured rather than drawn, and kept.
    FontHandler::TextStyle style = renderer.titleStyle(pixels);
    if (renderer.textWidthIn(text, style) > room) style = renderer.titleStyle(smaller);
    std::string shown = renderer.fitText(text, style, room);
    title.width = renderer.textWidthIn(shown, style);
    title.margin = std::max(2, style.pixels / 8);   // for glyphs that pass their advances
    title.ascent = style.pixels + 2;
    int descent = style.pixels / 2 + 2;
    int baseline = 0;
    std::vector<uint8_t> runs = renderer.capture(-title.margin, baseline + title.ascent - 1, title.width + 2 * title.margin,
                                                 title.ascent + descent, [&] { renderer.drawTextIn(0, baseline, shown, style); });
    if (runs.size() + TITLE_HEADER > TITLE_MOST) return false;
    writeTitle(path, title, runs);
    title.picture = renderer.holdPicture(std::move(runs));
    return true;
}
