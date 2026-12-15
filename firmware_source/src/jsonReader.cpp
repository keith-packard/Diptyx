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
#include "jsonReader.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

// A tree being built, deleted should parsing fail or throw before it is complete.
struct Tree {
    cJSON *item;
    explicit Tree(cJSON *item) : item(item) {}
    ~Tree() { cJSON_Delete(item); }
    cJSON *release()
    {
        cJSON *kept = item;
        item = nullptr;
        return kept;
    }
};

} // namespace

int JsonReader::peek()
{
    if (peeked == -2) peeked = source.next();
    return peeked;
}

int JsonReader::get()
{
    int c = peek();
    peeked = -2;
    return c;
}

int JsonReader::skipSpace()
{
    int c;
    while ((c = peek()) == ' ' || c == '\t' || c == '\n' || c == '\r') get();
    return c;
}

cJSON *JsonReader::fail(const char *why)
{
    if (!failure) failure = why;
    return nullptr;
}

bool JsonReader::count()
{
    if (++nodes > limits.maxNodes) {
        fail("too many values");
        return false;
    }
    return true;
}

cJSON *JsonReader::parse()
{
    failure = nullptr;
    nodes = 0;
    return value(0);
}

cJSON *JsonReader::value(int depth)
{
    if (depth > limits.maxDepth) return fail("nested too deeply");
    if (!count()) return nullptr;
    int c = skipSpace();
    switch (c) {
    case '{':
        return object(depth);
    case '[':
        return array(depth);
    case '"': {
        std::string text;
        bool kept;
        if (!string(text, kept)) return nullptr;
        cJSON *item = kept ? cJSON_CreateString(text.c_str()) : cJSON_CreateNull();
        return item ? item : fail("out of memory");
    }
    case 't':
        return literal("true", cJSON_CreateTrue);
    case 'f':
        return literal("false", cJSON_CreateFalse);
    case 'n':
        return literal("null", cJSON_CreateNull);
    case -1:
        return fail("ended early");
    default:
        if (c == '-' || (c >= '0' && c <= '9')) return number();
        return fail("unexpected character");
    }
}

cJSON *JsonReader::literal(const char *word, cJSON *(*make)())
{
    for (const char *w = word; *w; w++)
        if (get() != *w) return fail("unexpected character");
    cJSON *item = make();
    return item ? item : fail("out of memory");
}

cJSON *JsonReader::number()
{
    // At most a few dozen characters in any number cJSON would print; longer is refused.
    char text[64];
    size_t n = 0;
    int c;
    while ((c = peek()) == '-' || c == '+' || c == '.' || c == 'e' || c == 'E' || (c >= '0' && c <= '9')) {
        if (n + 1 >= sizeof text) return fail("number too long");
        text[n++] = (char)get();
    }
    text[n] = 0;
    char *end;
    double value = strtod(text, &end);
    if (end == text || *end) return fail("malformed number");
    cJSON *item = cJSON_CreateNumber(value);
    return item ? item : fail("out of memory");
}

static void appendUtf8(std::string &out, unsigned long code)
{
    if (code < 0x80) {
        out += (char)code;
    } else if (code < 0x800) {
        out += (char)(0xc0 | (code >> 6));
        out += (char)(0x80 | (code & 0x3f));
    } else if (code < 0x10000) {
        out += (char)(0xe0 | (code >> 12));
        out += (char)(0x80 | ((code >> 6) & 0x3f));
        out += (char)(0x80 | (code & 0x3f));
    } else {
        out += (char)(0xf0 | (code >> 18));
        out += (char)(0x80 | ((code >> 12) & 0x3f));
        out += (char)(0x80 | ((code >> 6) & 0x3f));
        out += (char)(0x80 | (code & 0x3f));
    }
}

// A string, its opening quote next; over maxString bytes, it is read to its end and not
// kept. Escapes are decoded as cJSON decodes them, a \u surrogate pair into one character.
bool JsonReader::string(std::string &out, bool &kept)
{
    get();
    kept = true;
    out.clear();
    auto hex4 = [&](unsigned long &code) {
        code = 0;
        for (int i = 0; i < 4; i++) {
            int c = get();
            int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (digit < 0) return false;
            code = code << 4 | digit;
        }
        return true;
    };
    std::string piece;
    while (true) {
        int c = get();
        if (c == -1) return fail("ended early"), false;
        if (c == '"') break;
        piece.clear();
        if (c != '\\') {
            piece += (char)c;
        } else {
            switch (c = get()) {
            case '"': case '\\': case '/': piece += (char)c; break;
            case 'b': piece += '\b'; break;
            case 'f': piece += '\f'; break;
            case 'n': piece += '\n'; break;
            case 'r': piece += '\r'; break;
            case 't': piece += '\t'; break;
            case 'u': {
                unsigned long code;
                if (!hex4(code)) return fail("malformed escape"), false;
                if (code >= 0xdc00 && code <= 0xdfff) return fail("malformed escape"), false;
                if (code >= 0xd800 && code <= 0xdbff) {
                    unsigned long low;
                    if (get() != '\\' || get() != 'u' || !hex4(low) || low < 0xdc00 || low > 0xdfff)
                        return fail("malformed escape"), false;
                    code = 0x10000 + (((code & 0x3ff) << 10) | (low & 0x3ff));
                }
                appendUtf8(piece, code);
                break;
            }
            default:
                return fail("malformed escape"), false;
            }
        }
        if (!kept) continue;
        if (out.size() + piece.size() > limits.maxString) {
            kept = false;
            droppedStrings++;
            std::string().swap(out);
            continue;
        }
        out += piece;
    }
    return true;
}

cJSON *JsonReader::array(int depth)
{
    get();
    Tree items(cJSON_CreateArray());
    if (!items.item) return fail("out of memory");
    if (skipSpace() == ']') {
        get();
        return items.release();
    }
    while (true) {
        Tree item(value(depth + 1));
        if (!item.item) return nullptr;
        if (!cJSON_AddItemToArray(items.item, item.item)) return fail("out of memory");
        item.release();
        int c = skipSpace();
        get();
        if (c == ']') return items.release();
        if (c != ',') return fail("expected , or ]");
    }
}

cJSON *JsonReader::object(int depth)
{
    get();
    Tree members(cJSON_CreateObject());
    if (!members.item) return fail("out of memory");
    if (skipSpace() == '}') {
        get();
        return members.release();
    }
    std::string key;
    while (true) {
        bool kept;
        if (skipSpace() != '"') return fail("expected a name");
        if (!string(key, kept)) return nullptr;
        if (!kept) return fail("name too long");
        if (skipSpace() != ':') return fail("expected :");
        get();
        Tree item(value(depth + 1));
        if (!item.item) return nullptr;
        if (!cJSON_AddItemToObject(members.item, key.c_str(), item.item)) return fail("out of memory");
        item.release();
        int c = skipSpace();
        get();
        if (c == '}') return members.release();
        if (c != ',') return fail("expected , or }");
    }
}
