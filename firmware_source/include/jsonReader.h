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

#include <cstddef>
#include <string>

#include "cJSON.h"

// A JSON value parsed as its bytes arrive, into a cJSON tree, so that only what is kept takes
// memory: never the text whole, as cJSON_Parse needs it. A string longer than maxString is
// read and dropped, null in its place (calibre's covers and comments, which nothing here
// uses); a tree of more than maxNodes values, or nested deeper than maxDepth, is refused.
class JsonReader {
public:
    struct Limits {
        size_t maxString = 16 * 1024;
        size_t maxNodes = 100000;
        int maxDepth = 64;
    };

    // The bytes: the next one, or -1 at the end of the input or on failure.
    class Source {
    public:
        virtual ~Source() = default;
        virtual int next() = 0;
    };

    JsonReader(Source &source, Limits limits) : source(source), limits(limits) {}
    JsonReader(Source &source) : source(source) {}

    // The next value in the input, or null when it is malformed or over the limits (error()
    // says which). Nothing after the value is read but the character that ends a number.
    cJSON *parse();
    const char *error() const { return failure; }
    // Strings dropped for their length while parsing.
    size_t dropped() const { return droppedStrings; }

private:
    Source &source;
    Limits limits;
    int peeked = -2;  // the next byte, read ahead; -2 when none
    size_t nodes = 0;
    size_t droppedStrings = 0;
    const char *failure = nullptr;

    int peek();
    int get();
    int skipSpace();
    cJSON *value(int depth);
    cJSON *object(int depth);
    cJSON *array(int depth);
    bool string(std::string &out, bool &kept);
    cJSON *number();
    cJSON *literal(const char *word, cJSON *(*make)());
    bool count();
    cJSON *fail(const char *why);
};

// Bytes of a FILE, for reading a JSON file a value at a time.
class JsonFileSource : public JsonReader::Source {
public:
    explicit JsonFileSource(FILE *file) : file(file) {}
    int next() override { return fgetc(file); }
private:
    FILE *file;
};
