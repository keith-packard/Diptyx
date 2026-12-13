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
#include <stddef.h>
#include <string>
#include <vector>

// OPDS 1.2 catalogs: Atom feeds whose entries lead either to other feeds (navigation) or
// to books, with links to download them (acquisition). Parsing needs only tinyxml2, so it
// is tested on the host (tools/opds-check).
namespace Opds {
    struct Link {
        std::string href; // absolute, resolved against the feed's address
        std::string type; // media type, such as application/epub+zip
        std::string rel;
        std::string title;
        long length = 0;  // bytes, when the feed says
    };

    struct Entry {
        std::string id;
        std::string title;
        std::string author;  // the first author's name
        std::string summary; // the summary, or else the content, as plain text
        std::string feed;    // a navigation entry: the feed it leads to
        std::vector<Link> acquisitions; // a book: the files it can be downloaded as
        std::vector<Link> related;      // feeds of related books, such as by the same author
        bool isBook() const { return !acquisitions.empty(); }
        // The files the device can read, EPUB first, then CBZ, then plain text, each in
        // the feed's order.
        std::vector<const Link *> downloads() const;
    };

    struct Feed {
        std::string title;
        std::vector<Entry> entries;
        std::string next;   // the next page of this feed, or empty
        std::string start;  // the catalog's first feed, or empty
        std::string search; // an OpenSearch description document, or a template with {searchTerms}
        std::string error;  // why the feed could not be read, or empty
    };

    // Parse a feed fetched from url; relative links are resolved against it. On failure,
    // the feed's error says why.
    Feed parse(const char *xml, size_t length, const std::string &url);
    // The search template in an OpenSearch description document, preferring an Atom
    // result type, resolved against url; or empty.
    std::string searchTemplate(const char *xml, size_t length, const std::string &url);
    // The address that searches for terms with a template from searchTemplate.
    std::string searchUrl(const std::string &searchTemplate, const std::string &terms);
    // Resolve a reference against a base URL, as RFC 3986 section 5.2 does.
    std::string resolve(const std::string &base, const std::string &reference);
}
