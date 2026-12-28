/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

// Our own reader of XML's tokens (xmlScan.h).
#include "xmlScan.h"
#include "htmlEntities.h"
#include <algorithm>
#include <string.h>
#include <strings.h>

namespace xml {

// Windows-1252's 0x80 to 0x9F (the rest is ISO-8859-1's), its five undefined bytes read as
// U+FFFD, as the firmware's handler for it under Expat read them.
static const uint16_t WINDOWS_1252_HIGH[32] = {
    0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD,
    0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178,
};

static bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
static bool nameChar(uint8_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == ':' || c == '-' ||
           c == '.' || c >= 0x80;
}

Scanner::Scanner(const Handlers &handlers, void *user, bool processEntities, const char *named)
    : handlers(handlers), user(user), processEntities(processEntities)
{
    if (named && *named) {
        declared = true;
        if (!strcasecmp(named, "ISO-8859-1") || !strcasecmp(named, "latin1")) encoding = LATIN1;
        else if (!strcasecmp(named, "windows-1252") || !strcasecmp(named, "cp1252") || !strcasecmp(named, "x-cp1252"))
            encoding = CP1252;
    }
}

void Scanner::fail(const char *why)
{
    if (failed) return;
    failed = true;
    errorText = why;
}

// UTF-8's bytes of c, into out (of most bytes), from n.
void Scanner::put(uint32_t c, char *out, size_t &n, size_t most)
{
    char b[4];
    size_t k;
    if (c < 0x80) b[0] = (char)c, k = 1;
    else if (c < 0x800) b[0] = (char)(0xC0 | c >> 6), b[1] = (char)(0x80 | (c & 0x3F)), k = 2;
    else if (c < 0x10000)
        b[0] = (char)(0xE0 | c >> 12), b[1] = (char)(0x80 | (c >> 6 & 0x3F)), b[2] = (char)(0x80 | (c & 0x3F)), k = 3;
    else
        b[0] = (char)(0xF0 | c >> 18), b[1] = (char)(0x80 | (c >> 12 & 0x3F)), b[2] = (char)(0x80 | (c >> 6 & 0x3F)),
        b[3] = (char)(0x80 | (c & 0x3F)), k = 4;
    if (n + k > most) return;
    memcpy(out + n, b, k);
    n += k;
}

Scanner::Status Scanner::parse(const char *bytes, size_t n, bool final)
{
    const uint8_t *b = reinterpret_cast<const uint8_t *>(bytes);
    for (size_t i = 0; i < n && !stopped && !failed; i++) {
        uint8_t u = b[i];
        long long at = consumed++;
        if (!started) {
            started = true;
            // A byte order mark: UTF-16's says which; UTF-8's is left out.
            if (i + 1 < n && ((u == 0xFE && b[i + 1] == 0xFF) || (u == 0xFF && b[i + 1] == 0xFE))) {
                encoding = u == 0xFE ? UTF16BE : UTF16LE;
                declared = true;
                consumed++;
                i++;
                continue;
            }
            if (u == 0xEF && i + 2 < n && b[i + 1] == 0xBB && b[i + 2] == 0xBF) {
                consumed += 2;
                i += 2;
                continue;
            }
        }
        switch (encoding) {
        case UTF8:
            charAt = at;
            byte(u);
            break;
        case LATIN1:
        case CP1252: {
            charAt = at;
            uint32_t c = encoding == CP1252 && u >= 0x80 && u < 0xA0 ? WINDOWS_1252_HIGH[u - 0x80] : u;
            char out[4];
            size_t k = 0;
            put(c, out, k, sizeof out);
            for (size_t j = 0; j < k; j++) byte((uint8_t)out[j]);
            break;
        }
        case UTF16BE:
        case UTF16LE: {
            if (!havePending) {
                pendingByte = u;
                havePending = true;
                charAt = at;
                break;
            }
            havePending = false;
            uint32_t c = encoding == UTF16BE ? (uint32_t)pendingByte << 8 | u : (uint32_t)u << 8 | pendingByte;
            if (c >= 0xD800 && c < 0xDC00) {
                surrogate = c;
                break;
            }
            if (c >= 0xDC00 && c < 0xE000 && surrogate) {
                c = 0x10000 + ((surrogate - 0xD800) << 10) + (c - 0xDC00);
                surrogate = 0;
            }
            char out[4];
            size_t k = 0;
            put(c, out, k, sizeof out);
            for (size_t j = 0; j < k; j++) byte((uint8_t)out[j]);
            break;
        }
        }
    }
    if (stopped) return STOPPED;
    if (failed) return ERROR;
    if (final) {
        if (state == REFERENCE) {
            // A reference never ended: what was gathered of it is text.
            state = TEXT;
            textChar('&');
            for (size_t k = 0; k < referenceLength; k++) textChar((uint8_t)reference[k]);
        }
        flushText();
        if (stopped) return STOPPED;
        if (state != TEXT) fail("unclosed token");
        else if (!rootSeen) fail("no element found");
        else if (depth > 0) fail("no element found");
        if (failed) return ERROR;
    }
    return OK;
}

// A line ends at a line feed, a carriage return, or the two together, as Expat counts them.
void Scanner::byte(uint8_t u)
{
    if (u == '\n') {
        if (!lastCR) lineNumber++;
    } else if (u == '\r') lineNumber++;
    bool cr = u == '\r';
    switch (state) {
    case TEXT:
        if (u == '<') {
            flushText();
            tokenAt = charAt;
            state = LESS;
            length = 0;
        } else if (u == '&' && processEntities) {
            state = REFERENCE;
            referenceLength = 0;
        } else
            textChar(u);
        break;
    case REFERENCE:
        if (u == ';') {
            reference[referenceLength] = 0;
            state = TEXT;
            referenceEnd();
        } else if ((nameChar(u) || u == '#') && referenceLength < NAME) {
            reference[referenceLength++] = (char)u;
        } else {
            // Not a reference after all: as written.
            state = TEXT;
            textChar('&');
            for (size_t k = 0; k < referenceLength; k++) textChar((uint8_t)reference[k]);
            lastCR = false;
            byte(u);
            return;
        }
        break;
    case LESS:
        length = 0;
        quote = 0;
        if (u == '/') state = END_TAG;
        else if (u == '!') state = BANG;
        else if (u == '?') state = INSTRUCTION;
        else {
            state = START_TAG;
            token[length++] = (char)u;
        }
        break;
    case START_TAG:
    case END_TAG:
        if (quote) {
            if (u == (uint8_t)quote) quote = 0;
        } else if (u == '"' || u == '\'') {
            quote = (char)u;
        } else if (u == '>') {
            // The tag ended: which kind it is was set by its first character ("</").
            token[length] = 0;
            State kind = state;
            state = TEXT;
            lastCR = false;
            if (kind == START_TAG) startTag();
            else endTag();
            return;
        }
        if (length + 1 >= TOKEN) {
            fail("token too long");
            break;
        }
        token[length++] = (char)u;
        break;
    case BANG:
        token[length++] = (char)u;
        if (length == 2 && token[0] == '-' && token[1] == '-') {
            state = COMMENT;
            length = 0;
            dashes = 0;
        } else if (length == 7 && !memcmp(token, "[CDATA[", 7)) {
            flushText();
            if (handlers.cdataStart) handlers.cdataStart(user);
            state = CDATA;
            length = 0;
            dashes = 0;
        } else if (length == 7 && !memcmp(token, "DOCTYPE", 7)) {
            state = DOCTYPE;
            quote = 0;
            brackets = 0;
        } else if (length >= 7 || (length == 1 && token[0] != '-' && token[0] != '[' && token[0] != 'D')) {
            fail("not well-formed (invalid token)");
        }
        break;
    case COMMENT:
        if (u == '>' && dashes >= 2) {
            length = length >= 2 ? length - 2 : 0;
            token[length] = 0;
            state = TEXT;
            comment();
            break;
        }
        dashes = u == '-' ? dashes + 1 : 0;
        // Its line ends made newlines, as XML says and Expat gives a comment.
        if (u == '\n' && lastCR) break;
        if (length + 1 < TOKEN) token[length++] = u == '\r' ? '\n' : (char)u;
        break;
    case CDATA:
        if (u == ']') {
            dashes++;
            break;
        }
        if (u == '>' && dashes >= 2) {
            for (int k = 0; k < dashes - 2; k++) textChar(']');
            flushText();
            state = TEXT;
            if (handlers.cdataEnd) handlers.cdataEnd(user);
            dashes = 0;
            break;
        }
        for (int k = 0; k < dashes; k++) textChar(']');
        dashes = 0;
        textChar(u);
        break;
    case DOCTYPE:
        if (quote) {
            if (u == (uint8_t)quote) quote = 0;
        } else if (u == '"' || u == '\'') {
            quote = (char)u;
        } else if (u == '[') {
            brackets++;
        } else if (u == ']') {
            if (brackets) brackets--;
        } else if (u == '>' && !brackets) {
            token[length] = 0;
            state = TEXT;
            doctype();
            break;
        }
        if (length + 1 < TOKEN) token[length++] = (char)u;
        break;
    case INSTRUCTION:
        if (u == '>' && length && token[length - 1] == '?') {
            token[--length] = 0;
            state = TEXT;
            instruction();
            break;
        }
        if (length + 1 >= TOKEN) {
            fail("token too long");
            break;
        }
        // Its line ends made newlines, as a comment's are.
        if (u == '\n' && lastCR) break;
        token[length++] = u == '\r' ? '\n' : (char)u;
        break;
    }
    lastCR = cr;
}

void Scanner::textChar(uint32_t c)
{
    if (processEntities) {
        // Line ends become newlines, as XML says, before the characters handler.
        if (c == '\r') {
            c = '\n';
        } else if (c == '\n' && lastCR) {
            return;
        }
    }
    if (textLength >= TEXT_PIECE) {
        // A carriage return and the line feed after it stay in one piece, as Expat gives them:
        // the Reader makes the pair one newline only within a call.
        bool heldCR = text[textLength - 1] == '\r';
        if (heldCR) textLength--;
        flushText();
        if (heldCR) text[textLength++] = '\r';
    }
    text[textLength++] = (char)c;
}

void Scanner::flushText()
{
    if (!textLength || stopped || failed) {
        textLength = 0;
        return;
    }
    size_t n = textLength;
    textLength = 0;
    if (processEntities) {
        // Outside the root there is no text, only space (Expat gives the handler none of it).
        if (depth > 0 && handlers.characters) handlers.characters(user, text, (int)n);
    } else if (handlers.defaultText) {
        handlers.defaultText(user, text, (int)n);
    }
}

const char *Scanner::entity(const char *name) const
{
    for (size_t at = 0; at < entityUsed;) {
        const char *n = entityPool + at;
        const char *v = n + strlen(n) + 1;
        if (!strcmp(n, name)) return v;
        at = (size_t)(v - entityPool) + strlen(v) + 1;
    }
    return nullptr;
}

// A reference in text ended (processEntities): a character, an entity's value, or skipped.
void Scanner::referenceEnd()
{
    const char *r = reference;
    uint32_t c = 0;
    if (r[0] == '#') {
        if (r[1] == 'x' || r[1] == 'X') {
            for (const char *p = r + 2; *p; p++)
                c = c * 16 + (uint32_t)(*p <= '9' ? *p - '0' : (*p | 0x20) - 'a' + 10);
        } else {
            for (const char *p = r + 1; *p; p++) c = c * 10 + (uint32_t)(*p - '0');
        }
        char out[4];
        size_t k = 0;
        put(c, out, k, sizeof out);
        for (size_t j = 0; j < k; j++) {
            if (textLength >= TEXT_PIECE) flushText();
            text[textLength++] = out[j];
        }
        return;
    }
    if (!strcmp(r, "amp")) c = '&';
    else if (!strcmp(r, "lt")) c = '<';
    else if (!strcmp(r, "gt")) c = '>';
    else if (!strcmp(r, "quot")) c = '"';
    else if (!strcmp(r, "apos")) c = '\'';
    if (c) {
        if (textLength >= TEXT_PIECE) flushText();
        text[textLength++] = (char)c;
        return;
    }
    if (const char *v = entity(r)) {
        for (; *v; v++) {
            if (textLength >= TEXT_PIECE) flushText();
            text[textLength++] = *v;
        }
        return;
    }
    // HTML's names, which XML lacks but books use (Pirate Cinema's &pound; in its contents),
    // read as a browser reads them, rather than left as written.
    if (int code = htmlEntity(r); code >= 0) {
        char out[4];
        size_t k = 0;
        put((uint32_t)code, out, k, sizeof out);
        for (size_t j = 0; j < k; j++) {
            if (textLength >= TEXT_PIECE) flushText();
            text[textLength++] = out[j];
        }
        return;
    }
    flushText();
    if (depth > 0 && handlers.skippedEntity && !stopped) handlers.skippedEntity(user, r, 0);
}

// An attribute's value (attribute) or an entity's, decoded into to, of most bytes: references
// replaced, an undeclared entity left out (as Expat, with a DTD it has not read, does in an
// attribute), and in an attribute white space made spaces. Returns its length.
size_t Scanner::decode(const char *from, size_t n, char *to, size_t most, bool attribute) const
{
    size_t w = 0;
    for (size_t i = 0; i < n && w + 1 < most; i++) {
        char c = from[i];
        if (c == '&') {
            size_t end = i + 1;
            while (end < n && from[end] != ';' && end - i <= NAME) end++;
            if (end >= n || from[end] != ';') {
                to[w++] = c;
                continue;
            }
            char name[NAME + 1];
            size_t len = std::min(end - i - 1, (size_t)NAME);
            memcpy(name, from + i + 1, len);
            name[len] = 0;
            i = end;
            uint32_t code = 0;
            if (name[0] == '#') {
                if (name[1] == 'x' || name[1] == 'X')
                    for (const char *p = name + 2; *p; p++)
                        code = code * 16 + (uint32_t)(*p <= '9' ? *p - '0' : (*p | 0x20) - 'a' + 10);
                else
                    for (const char *p = name + 1; *p; p++) code = code * 10 + (uint32_t)(*p - '0');
            } else if (!strcmp(name, "amp")) code = '&';
            else if (!strcmp(name, "lt")) code = '<';
            else if (!strcmp(name, "gt")) code = '>';
            else if (!strcmp(name, "quot")) code = '"';
            else if (!strcmp(name, "apos")) code = '\'';
            else if (const char *v = entity(name)) {
                // Decoded where it lies (to is from), a value longer than its reference would
                // overtake what is yet to be read: as much of it as the reference's room.
                size_t room = to == from ? end + 1 - w : most;
                for (size_t k = 0; *v && w + 1 < most && k < room; v++, k++) to[w++] = *v;
                continue;
            } else if (int html = htmlEntity(name); html >= 0) {
                code = (uint32_t)html;   // HTML's, as a browser reads it (never longer than written)
            } else
                continue;
            char out[4];
            size_t k = 0;
            const_cast<Scanner *>(this)->put(code, out, k, sizeof out);
            for (size_t j = 0; j < k && w + 1 < most; j++) to[w++] = out[j];
            continue;
        }
        if (attribute && (c == '\t' || c == '\n' || c == '\r')) {
            if (c == '\n' && i > 0 && from[i - 1] == '\r') continue;
            c = ' ';
        }
        to[w++] = c;
    }
    to[w] = 0;
    return w;
}

void Scanner::startTag()
{
    // token: the name, its attributes, perhaps a closing "/"; the "<" and ">" left out.
    size_t n = length;
    bool empty = false;
    {
        size_t e = n;
        while (e > 0 && space(token[e - 1])) e--;
        if (e > 0 && token[e - 1] == '/') {
            empty = true;
            n = e - 1;
        }
    }
    size_t i = 0;
    unsigned count = 0;
    size_t nameStart = 0;
    while (i < n && !space(token[i]) && token[i] != '/') i++;
    if (i == 0) {
        fail("not well-formed (invalid token)");
        return;
    }
    char name[NAME];
    size_t nameLength = std::min(i - nameStart, NAME - 1);
    memcpy(name, token, nameLength);
    name[nameLength] = 0;
    // Each attribute's name and value end in nulls where they lie in token, past what has
    // been read, and its value is decoded there (never longer than as written).
    while (i < n && count < ATTRIBUTES - 1) {
        while (i < n && space(token[i])) i++;
        if (i >= n) break;
        size_t a = i;
        while (i < n && token[i] != '=' && !space(token[i])) i++;
        size_t aEnd = i;
        while (i < n && space(token[i])) i++;
        if (i >= n || token[i] != '=') {
            fail("not well-formed (invalid token)");
            return;
        }
        i++;
        while (i < n && space(token[i])) i++;
        if (i >= n || (token[i] != '"' && token[i] != '\'')) {
            fail("not well-formed (invalid token)");
            return;
        }
        char q = token[i++];
        size_t v = i;
        while (i < n && token[i] != q) i++;
        if (i >= n) {
            fail("unclosed token");
            return;
        }
        size_t vEnd = i++;
        token[aEnd] = 0;
        attributes[count * 2] = token + a;
        attributes[count * 2 + 1] = token + v;
        decode(token + v, vEnd - v, token + v, vEnd - v + 1, true);
        count++;
    }
    attributes[count * 2] = nullptr;
    // In a chapter (read as written, an HTML document), HTML's void elements are empty whether
    // closed or not, as a browser takes them: Altus Metrum's <meta ...> left open held the rest
    // of its head, and its document failed at </head>.
    if (!empty && !processEntities) {
        static const char *const VOID_ELEMENTS[] = {"area", "base", "br", "col", "embed", "hr", "img", "input",
                                                    "link", "meta", "param", "source", "track", "wbr"};
        for (const char *v : VOID_ELEMENTS)
            if (!strcasecmp(name, v)) empty = true;
    }
    if (rootClosed) {
        fail("junk after document element");
        return;
    }
    rootSeen = true;
    eventAt = tokenAt;
    if (depth < DEPTH) open[depth] = {nameHash(name, nameLength), (uint8_t)nameLength};
    depth++;
    if (handlers.startElement) handlers.startElement(user, name, attributes);
    if (stopped || failed) return;
    if (empty) {
        depth--;
        if (handlers.endElement) handlers.endElement(user, name);
        if (depth == 0) rootClosed = true;
    }
}

void Scanner::endTag()
{
    size_t n = length;
    while (n > 0 && space(token[n - 1])) n--;
    token[n] = 0;
    // An end tag that matches an element further up closes those within it first, and one that
    // matches no open element is left out, as a browser's parser does (Pirate Cinema's <div>
    // never closed before </body>, Psmith in the City's stray </div>).
    size_t length = std::min(n, NAME - 1);
    uint32_t hash = nameHash(token, length);
    unsigned match = depth;
    for (unsigned i = std::min(depth, DEPTH); i > 0 && match == depth; i--)
        if (open[i - 1].length == length && open[i - 1].hash == hash) match = i - 1;
    if (match == depth) return;   // no open element of the name: left out
    eventAt = tokenAt;
    while (depth > match && !stopped && !failed) {
        depth--;
        if (handlers.endElement) handlers.endElement(user, depth == match ? token : "");
    }
    if (depth == 0) rootClosed = true;
}

uint32_t Scanner::nameHash(const char *name, size_t length)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < length; i++) h = (h ^ (uint8_t)name[i]) * 16777619u;
    return h;
}

void Scanner::comment()
{
    if (handlers.comment) handlers.comment(user, token);
}

void Scanner::instruction()
{
    size_t i = 0;
    while (i < length && !space(token[i])) i++;
    char target[NAME];
    size_t t = std::min(i, NAME - 1);
    memcpy(target, token, t);
    target[t] = 0;
    while (i < length && space(token[i])) i++;
    const char *data = token + i;
    if (!strcmp(target, "xml")) {
        // The declaration: its pseudo-attributes, and the encoding the rest is in.
        auto pseudo = [&](const char *key, char *out, size_t most) -> bool {
            const char *p = strstr(data, key);
            if (!p) return false;
            p += strlen(key);
            while (*p && space(*p)) p++;
            if (*p != '=') return false;
            p++;
            while (*p && space(*p)) p++;
            if (*p != '"' && *p != '\'') return false;
            char q = *p++;
            size_t k = 0;
            while (*p && *p != q && k + 1 < most) out[k++] = *p++;
            out[k] = 0;
            return true;
        };
        char version[16] = "", named[32] = "", standalone[8] = "";
        bool hasVersion = pseudo("version", version, sizeof version);
        bool hasEncoding = pseudo("encoding", named, sizeof named);
        bool hasStandalone = pseudo("standalone", standalone, sizeof standalone);
        if (hasEncoding && !declared) {
            if (!strcasecmp(named, "UTF-8") || !strcasecmp(named, "US-ASCII") || !strcasecmp(named, "UTF-16")) {
            } else if (!strcasecmp(named, "ISO-8859-1") || !strcasecmp(named, "latin1")) {
                encoding = LATIN1;
            } else if (!strcasecmp(named, "windows-1252") || !strcasecmp(named, "cp1252") || !strcasecmp(named, "x-cp1252")) {
                encoding = CP1252;
            } else {
                fail("unknown encoding");
                return;
            }
        }
        declared = true;
        if (handlers.declaration)
            handlers.declaration(user, hasVersion ? version : nullptr, hasEncoding ? named : nullptr,
                                 hasStandalone ? (strcmp(standalone, "yes") == 0) : -1);
        return;
    }
    if (handlers.instruction) handlers.instruction(user, target, data);
}

// A DOCTYPE read: its internal subset's general entities kept (<!ENTITY name "value">), and,
// reading as written, the declaration given to the default handler, as Expat gives it.
void Scanner::doctype()
{
    for (const char *p = strstr(token, "<!ENTITY"); p; p = strstr(p + 1, "<!ENTITY")) {
        const char *q = p + 8;
        while (*q && space(*q)) q++;
        if (*q == '%') continue;   // a parameter entity, never read
        const char *n = q;
        while (*q && !space(*q)) q++;
        size_t nameLength = std::min((size_t)(q - n), NAME - 1);
        while (*q && space(*q)) q++;
        if (*q != '"' && *q != '\'') continue;   // an external entity, never read
        char quoteChar = *q++;
        const char *v = q;
        while (*q && *q != quoteChar) q++;
        char value[TOKEN];
        size_t valueLength = decode(v, (size_t)(q - v), value, sizeof value, false);
        if (entityUsed + nameLength + valueLength + 2 > ENTITY_POOL) break;
        memcpy(entityPool + entityUsed, n, nameLength);
        entityPool[entityUsed + nameLength] = 0;
        memcpy(entityPool + entityUsed + nameLength + 1, value, valueLength + 1);
        entityUsed += nameLength + valueLength + 2;
    }
    if (!processEntities && handlers.defaultText) {
        handlers.defaultText(user, "<!", 2);   // its name is the token's start
        if (!stopped) handlers.defaultText(user, token, (int)length);
        if (!stopped) handlers.defaultText(user, ">", 1);
    }
}

}   // namespace xml
