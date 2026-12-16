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
// bidi-check: Unicode's conformance tests of the bidirectional algorithm, BidiTest.txt and
// BidiCharacterTest.txt (from https://www.unicode.org/Public/VERSION/ucd/, the version
// tools/bidi-tables.py generated the tables from), run against the firmware's src/bidi.cpp.
//
// Usage: bidi-check DIR    (the folder holding both files)
//
// Prints each failure (up to a limit) and a count of the cases passed; exits 1 on a failure.

#include "bidi.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

static const char *const NAMES[] = {"L", "R", "AL", "EN", "ES", "ET", "AN", "CS", "NSM", "BN", "B", "S",
                                    "WS", "ON", "LRE", "LRO", "RLE", "RLO", "PDF", "LRI", "RLI", "FSI", "PDI"};
static int failures, passed;
static const int SHOWN = 30;

static std::vector<std::string> words(const std::string &text)
{
    std::vector<std::string> out;
    std::istringstream in(text);
    std::string w;
    while (in >> w) out.push_back(w);
    return out;
}

static std::string trim(const std::string &s)
{
    size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

// Resolve a line, and compare its levels ("x" where X9 removes the character) and its visual
// order (without those) with the expected ones.
static bool check(const std::vector<Bidi::Class> &classes, const std::vector<uint32_t> *text, int direction,
                  int expectedParagraph, const std::vector<std::string> &expectedLevels,
                  const std::vector<std::string> &expectedOrder, std::string &got)
{
    size_t n = classes.size();
    std::vector<uint8_t> levels(n);
    int paragraph = Bidi::resolve(classes.data(), text ? text->data() : nullptr, n, direction, levels.data());
    Bidi::lineLevels(classes.data(), 0, n, paragraph, levels.data());
    std::vector<uint32_t> order;
    Bidi::visualOrder(levels.data(), 0, n, order);
    std::vector<std::string> gotLevels, gotOrder;
    for (size_t i = 0; i < n; i++) gotLevels.push_back(Bidi::removed(classes[i]) ? "x" : std::to_string(levels[i]));
    for (uint32_t i : order)
        if (!Bidi::removed(classes[i])) gotOrder.push_back(std::to_string(i));
    bool ok = gotLevels == expectedLevels && gotOrder == expectedOrder &&
              (expectedParagraph < 0 || paragraph == expectedParagraph);
    if (!ok) {
        got = "paragraph " + std::to_string(paragraph) + ", levels";
        for (auto &l : gotLevels) got += " " + l;
        got += ", order";
        for (auto &o : gotOrder) got += " " + o;
    }
    return ok;
}

static void bidiTest(const std::string &path)
{
    std::ifstream in(path);
    if (!in) {
        fprintf(stderr, "bidi-check: cannot read %s\n", path.c_str());
        exit(2);
    }
    std::vector<std::string> levels, order;
    std::string line;
    int lineNumber = 0;
    while (std::getline(in, line)) {
        lineNumber++;
        line = trim(line.substr(0, line.find('#')));
        if (line.empty()) continue;
        if (line.rfind("@Levels:", 0) == 0) {
            levels = words(line.substr(8));
            continue;
        }
        if (line.rfind("@Reorder:", 0) == 0) {
            order = words(line.substr(9));
            continue;
        }
        size_t semi = line.find(';');
        std::vector<Bidi::Class> classes;
        for (auto &w : words(line.substr(0, semi))) {
            int c = -1;
            for (int k = 0; k < (int)(sizeof NAMES / sizeof NAMES[0]); k++)
                if (w == NAMES[k]) c = k;
            if (c < 0) {
                fprintf(stderr, "%s:%d: unknown class %s\n", path.c_str(), lineNumber, w.c_str());
                exit(2);
            }
            classes.push_back((Bidi::Class)c);
        }
        int bits = strtol(line.substr(semi + 1).c_str(), nullptr, 16);
        // 1: auto (P2 and P3), 2: left to right, 4: right to left.
        const int directions[3] = {-1, 0, 1};
        for (int d = 0; d < 3; d++) {
            if (!(bits & (1 << d))) continue;
            std::string got;
            if (check(classes, nullptr, directions[d], -1, levels, order, got)) passed++;
            else if (failures++ < SHOWN)
                printf("BidiTest.txt:%d (paragraph %d): %s\n  expected levels %s, order %s\n  got %s\n", lineNumber,
                       directions[d], line.c_str(), trim([&] { std::string s; for (auto &l : levels) s += l + " "; return s; }()).c_str(),
                       trim([&] { std::string s; for (auto &o : order) s += o + " "; return s; }()).c_str(), got.c_str());
        }
    }
}

static void characterTest(const std::string &path)
{
    std::ifstream in(path);
    if (!in) {
        fprintf(stderr, "bidi-check: cannot read %s\n", path.c_str());
        exit(2);
    }
    std::string line;
    int lineNumber = 0;
    while (std::getline(in, line)) {
        lineNumber++;
        std::string data = trim(line.substr(0, line.find('#')));
        if (data.empty()) continue;
        std::vector<std::string> fields;
        std::istringstream split(data);
        std::string field;
        while (std::getline(split, field, ';')) fields.push_back(trim(field));
        if (fields.size() < 5) continue;
        std::vector<uint32_t> text;
        std::vector<Bidi::Class> classes;
        for (auto &w : words(fields[0])) {
            text.push_back(strtoul(w.c_str(), nullptr, 16));
            classes.push_back(Bidi::classOf(text.back()));
        }
        int direction = atoi(fields[1].c_str());
        std::string got;
        if (check(classes, &text, direction == 2 ? -1 : direction, atoi(fields[2].c_str()), words(fields[3]),
                  words(fields[4]), got))
            passed++;
        else if (failures++ < SHOWN)
            printf("BidiCharacterTest.txt:%d: %s\n  expected levels %s, order %s\n  got %s\n", lineNumber,
                   fields[0].c_str(), fields[3].c_str(), fields[4].c_str(), got.c_str());
    }
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: bidi-check DIR (holding BidiTest.txt and BidiCharacterTest.txt)\n");
        return 2;
    }
    std::string dir = argv[1];
    bidiTest(dir + "/BidiTest.txt");
    int firstFailures = failures, firstPassed = passed;
    printf("BidiTest.txt: %d passed, %d failed\n", firstPassed, firstFailures);
    characterTest(dir + "/BidiCharacterTest.txt");
    printf("BidiCharacterTest.txt: %d passed, %d failed\n", passed - firstPassed, failures - firstFailures);
    return failures ? 1 : 0;
}
