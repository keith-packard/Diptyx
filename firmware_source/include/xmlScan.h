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
#pragma once

// Our own reader of XML's tokens, in place of Expat (the static memory plan, the notes'
// reports/2026-12-28-static-memory-plan.md): what xmlTree.cpp's Reader asked of Expat, its
// callbacks, places, and errors, in a fixed object that never allocates. It reads what the
// token bound passes (tokenBound.h), so a token is at most TokenBound::TOKEN_MOST bytes, a
// name NAME_MOST, a tag's attributes ATTRIBUTES_MOST, and elements nest DEPTH_MOST deep; its
// buffers are those sizes. A document's bytes are given in pieces (parse), in its encoding:
// UTF-8, UTF-16 (by its byte order mark), ISO-8859-1, US-ASCII, or Windows-1252, as its
// declaration says; what the handlers see is UTF-8.
//
// As Expat with an unread external DTD (XML_UseForeignDTD): an entity no DTD declares in the
// document's internal subset is passed on as written (skipped) rather than an error. With
// processEntities, text is decoded (character references, XML's five entities, the subset's
// own) and its line ends made newlines before the characters handler; without, text is given
// as written to the default handler, which also has what lies outside the root (white space,
// the DOCTYPE). Attribute values are always decoded and their white space made spaces.
//
// It mends the commonest mistakes as a browser's parser does, rather than stopping there: an
// end tag that matches an element further up closes those within it, one that matches none
// is left out, HTML's void elements (<meta>, <br>) are empty in a chapter whether closed or
// not, and HTML's named entities (htmlEntities.h) are read where XML has none. Otherwise it
// stops at what it cannot read and says so, and it does not check everything XML forbids.

#include "tokenBound.h"
#include <stddef.h>
#include <stdint.h>

namespace xml {

class Scanner {
public:
    struct Handlers {
        void (*startElement)(void *user, const char *name, const char **attributes) = nullptr;
        void (*endElement)(void *user, const char *name) = nullptr;
        void (*characters)(void *user, const char *s, int length) = nullptr;   // decoded text
        void (*defaultText)(void *user, const char *s, int length) = nullptr;  // text as written
        void (*skippedEntity)(void *user, const char *name, int parameter) = nullptr;
        void (*cdataStart)(void *user) = nullptr;
        void (*cdataEnd)(void *user) = nullptr;
        void (*comment)(void *user, const char *data) = nullptr;
        void (*instruction)(void *user, const char *target, const char *data) = nullptr;
        void (*declaration)(void *user, const char *version, const char *encoding, int standalone) = nullptr;
    };
    enum Status { OK, ERROR, STOPPED };

    // A reading of a document; encoding, if not null, the one it is in (a reading again from
    // an element's start tag, which has no declaration of its own).
    Scanner(const Handlers &handlers, void *user, bool processEntities, const char *encoding);
    // The next n bytes of the document, the last when final.
    Status parse(const char *bytes, size_t n, bool final);
    // From a handler: no more is read, and parse returns STOPPED.
    void stop() { stopped = true; }
    // The document's offset of the event being given (a start tag's "<"), in its own bytes.
    long long byteIndex() const { return eventAt; }
    // How many of the document's bytes have been read.
    long long bytesRead() const { return consumed; }
    long long line() const { return lineNumber; }
    const char *errorString() const { return errorText; }

private:
    enum State : uint8_t {
        TEXT, LESS, START_TAG, END_TAG, BANG, COMMENT, CDATA, DOCTYPE, INSTRUCTION, REFERENCE,
    };
    static constexpr size_t TOKEN = TokenBound::TOKEN_MOST + 64;
    static constexpr size_t NAME = TokenBound::NAME_MOST + 1;
    static constexpr unsigned DEPTH = TokenBound::DEPTH_MOST + 1;
    static constexpr unsigned ATTRIBUTES = TokenBound::ATTRIBUTES_MOST + 1;
    static constexpr size_t TEXT_PIECE = 256;
    static constexpr size_t ENTITY_POOL = 512;        // the internal subset's general entities

    Handlers handlers;
    void *user;
    bool processEntities;
    bool stopped = false, failed = false;
    const char *errorText = "";
    State state = TEXT;
    enum Encoding : uint8_t { UTF8, UTF16BE, UTF16LE, LATIN1, CP1252 } encoding = UTF8;
    bool started = false;      // the first bytes seen (a byte order mark, a declaration)
    bool declared = false;     // the encoding given, or the declaration read
    uint8_t pendingByte = 0;   // UTF-16's first byte of a pair, when a piece split it
    bool havePending = false;
    uint32_t surrogate = 0;    // UTF-16's high surrogate, waiting for its low one
    bool rootSeen = false, rootClosed = false;
    bool lastCR = false;       // a carriage return just given, which a line feed then joins
    long long consumed = 0;    // the document's bytes read
    long long charAt = 0;      // the document's offset of the character being read
    long long eventAt = 0;
    long long tokenAt = 0;     // where the token being gathered began
    long long lineNumber = 1;
    int dashes = 0;            // "-" or "]" in a row, toward a comment's or CDATA's end
    char quote = 0;            // in a tag or DOCTYPE: the open quote
    int brackets = 0;          // in a DOCTYPE: the internal subset's "[" open
    size_t length = 0;         // of token
    char token[TOKEN];
    size_t textLength = 0;
    char text[TEXT_PIECE + 8];
    size_t referenceLength = 0;
    char reference[NAME + 2];
    unsigned depth = 0;
    // The open elements' names, to match their end tags: each by a hash and its length, as
    // the names themselves took 4 KB at the bound's depth, which a reading has with each
    // reading nested in it.
    struct Open {
        uint32_t hash;
        uint8_t length;
    };
    Open open[DEPTH];
    // A start tag's attributes: their names and values within token, decoded where they lie.
    const char *attributes[ATTRIBUTES * 2 + 1];
    // The internal subset's general entities, each its name and value one after the other,
    // ended by nulls; rare in books, so the few that fit.
    char entityPool[ENTITY_POOL];
    size_t entityUsed = 0;
    static uint32_t nameHash(const char *name, size_t length);

    void fail(const char *why);
    void byte(uint8_t b);
    void character(uint32_t c);
    void put(uint32_t c, char *out, size_t &n, size_t most);
    void textChar(uint32_t c);
    void flushText();
    void startTag();
    void endTag();
    void comment();
    void instruction();
    void doctype();
    void referenceEnd();
    const char *entity(const char *name) const;
    size_t decode(const char *from, size_t n, char *to, size_t most, bool attribute) const;
};

}   // namespace xml
