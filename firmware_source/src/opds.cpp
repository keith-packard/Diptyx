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

#include "opds.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "cJSON.h"
#include "tinyxml2.h"

using tinyxml2::XMLDocument;
using tinyxml2::XMLElement;

// Elements and attributes are matched by local name, as feeds bind the Atom, OPDS, and
// Dublin Core namespaces to prefixes of their choosing.
static const char *localName(const char *name)
{
    const char *colon = strchr(name, ':');
    return colon ? colon + 1 : name;
}

static bool named(const XMLElement *element, const char *name)
{
    return strcmp(localName(element->Name()), name) == 0;
}

static std::vector<const XMLElement *> children(const XMLElement *parent, const char *name)
{
    std::vector<const XMLElement *> found;
    for (auto child = parent->FirstChildElement(); child; child = child->NextSiblingElement())
        if (named(child, name)) found.push_back(child);
    return found;
}

static const XMLElement *child(const XMLElement *parent, const char *name)
{
    for (auto element = parent->FirstChildElement(); element; element = element->NextSiblingElement())
        if (named(element, name)) return element;
    return nullptr;
}

// The text of an element and its descendants, with runs of white space made one space.
// Atom text may be XHTML, whose markup is dropped; HTML escaped as text keeps its tags,
// which are dropped too.
static std::string text(const XMLElement *element)
{
    if (!element) return "";
    std::string raw;
    struct Collector : tinyxml2::XMLVisitor {
        std::string &out;
        explicit Collector(std::string &out) : out(out) {}
        bool Visit(const tinyxml2::XMLText &node) override { out += node.Value(); out += ' '; return true; }
    } collector(raw);
    element->Accept(&collector);
    std::string out;
    bool inTag = false, space = false;
    bool html = element->Attribute("type") && strcmp(element->Attribute("type"), "html") == 0;
    for (char c : raw) {
        if (html && c == '<') { inTag = true; continue; }
        if (html && inTag) { if (c == '>') { inTag = false; space = true; } continue; }
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') { space = true; continue; }
        if (space && !out.empty()) out += ' ';
        space = false;
        out += c;
    }
    return out;
}

// Remove "." and ".." segments from a path (RFC 3986 section 5.2.4).
static std::string removeDots(const std::string &path)
{
    std::vector<std::string> segments;
    size_t start = 0;
    bool absolute = !path.empty() && path[0] == '/';
    if (absolute) start = 1;
    while (start <= path.size()) {
        size_t end = path.find('/', start);
        if (end == std::string::npos) end = path.size();
        std::string segment = path.substr(start, end - start);
        bool last = end == path.size();
        if (segment == "..") {
            if (!segments.empty()) segments.pop_back();
            if (last) segments.push_back("");
        }
        else if (segment == ".") {
            if (last) segments.push_back("");
        }
        else segments.push_back(segment);
        start = end + 1;
    }
    std::string out = absolute ? "/" : "";
    for (size_t i = 0; i < segments.size(); i++) out += (i ? "/" : "") + segments[i];
    return out;
}

std::string Opds::resolve(const std::string &base, const std::string &reference)
{
    if (reference.empty()) return base;
    // A reference with a scheme is already absolute.
    size_t colon = reference.find(':');
    if (colon != std::string::npos && reference.find_first_of("/?#") > colon) return reference;
    size_t schemeEnd = base.find("://");
    if (schemeEnd == std::string::npos) return reference;
    if (reference.compare(0, 2, "//") == 0) return base.substr(0, schemeEnd + 1) + reference;
    size_t pathStart = base.find('/', schemeEnd + 3);
    std::string authority = base.substr(0, pathStart);
    std::string path = pathStart == std::string::npos ? "/" : base.substr(pathStart);
    path = path.substr(0, path.find_first_of("?#"));
    if (reference[0] == '/') {
        size_t query = reference.find_first_of("?#");
        return authority + removeDots(reference.substr(0, query)) + (query == std::string::npos ? "" : reference.substr(query));
    }
    if (reference[0] == '?') return authority + path + reference;
    if (reference[0] == '#') return base.substr(0, base.find('#')) + reference;
    std::string merged = path.substr(0, path.rfind('/') + 1);
    size_t query = reference.find_first_of("?#");
    merged += reference.substr(0, query);
    return authority + removeDots(merged) + (query == std::string::npos ? "" : reference.substr(query));
}

static Opds::Link link(const XMLElement *element, const std::string &url)
{
    auto attribute = [&](const char *name) { const char *value = element->Attribute(name); return std::string(value ? value : ""); };
    return {Opds::resolve(url, attribute("href")), attribute("type"), attribute("rel"), attribute("title"),
            element->IntAttribute("length", 0)};
}

static bool hasPrefix(const std::string &text, const char *prefix)
{
    return strncasecmp(text.c_str(), prefix, strlen(prefix)) == 0;
}

// A feed's media type, by its profile: navigation and acquisition feeds are both Atom.
static bool isFeed(const std::string &type)
{
    return hasPrefix(type, "application/atom+xml");
}

// Acquisitions that give the book itself: open access, or the generic relation, and in a
// plain Atom feed, an enclosure (RFC 4287, section 4.2.7.2), as Standard Ebooks' new
// releases give their files. Buying, borrowing, subscribing, and samples are left out.
static bool isAcquisition(const std::string &rel)
{
    return rel == "http://opds-spec.org/acquisition" || rel == "http://opds-spec.org/acquisition/open-access" ||
           rel == "enclosure";
}

std::vector<const Opds::Link *> Opds::Entry::downloads() const
{
    static const char *const TYPES[] = {"application/epub+zip", "application/vnd.comicbook+zip", "application/x-cbz",
                                        "text/plain"};
    std::vector<const Link *> found;
    for (const char *type : TYPES)
        for (const Link &candidate : acquisitions)
            if (hasPrefix(candidate.type, type)) found.push_back(&candidate);
    return found;
}

// OPDS 2.0: the same catalogs as JSON (https://drafts.opds.io/opds-2.0), with the
// publications described by the Readium Web Publication Manifest. Several members take
// more than one form, as the test catalog at test.opds.io shows.

// A string, or a map of languages to strings, of which the first is taken.
static std::string jsonText(const cJSON *item)
{
    if (cJSON_IsString(item)) return item->valuestring;
    if (cJSON_IsObject(item) && item->child) return jsonText(item->child);
    return "";
}

// A contributor: a name, an object with a name, or an array of either, of which the first
// is taken.
static std::string jsonName(const cJSON *item)
{
    if (cJSON_IsArray(item)) return jsonName(cJSON_GetArrayItem(item, 0));
    if (cJSON_IsObject(item)) return jsonText(cJSON_GetObjectItem(item, "name"));
    return jsonText(item);
}

// Whether a link's relation, a string or an array of them, includes rel.
static bool jsonHasRel(const cJSON *link, const char *rel)
{
    const cJSON *rels = cJSON_GetObjectItem(link, "rel"), *each;
    if (cJSON_IsString(rels)) return strcmp(rels->valuestring, rel) == 0;
    cJSON_ArrayForEach(each, rels)
        if (cJSON_IsString(each) && strcmp(each->valuestring, rel) == 0) return true;
    return false;
}

static Opds::Link jsonLink(const cJSON *link, const std::string &url)
{
    auto text = [&](const char *key) { return jsonText(cJSON_GetObjectItem(link, key)); };
    Opds::Link l{Opds::resolve(url, text("href")), text("type"), "", text("title")};
    const cJSON *length = cJSON_GetObjectItem(cJSON_GetObjectItem(link, "properties"), "length");
    if (cJSON_IsNumber(length)) l.length = (long)length->valuedouble;
    return l;
}

static void jsonNavigation(Opds::Feed &feed, const cJSON *navigation, const std::string &url)
{
    const cJSON *link;
    cJSON_ArrayForEach(link, navigation) {
        Opds::Entry entry;
        entry.title = jsonText(cJSON_GetObjectItem(link, "title"));
        entry.feed = Opds::resolve(url, jsonText(cJSON_GetObjectItem(link, "href")));
        if (!entry.feed.empty()) feed.entries.push_back(entry);
    }
}

static void jsonPublications(Opds::Feed &feed, const cJSON *publications, const std::string &url)
{
    const cJSON *publication;
    cJSON_ArrayForEach(publication, publications) {
        const cJSON *metadata = cJSON_GetObjectItem(publication, "metadata"), *link;
        Opds::Entry entry;
        entry.id = jsonText(cJSON_GetObjectItem(metadata, "identifier"));
        entry.title = jsonText(cJSON_GetObjectItem(metadata, "title"));
        entry.author = jsonName(cJSON_GetObjectItem(metadata, "author"));
        entry.summary = jsonText(cJSON_GetObjectItem(metadata, "description"));
        cJSON_ArrayForEach(link, cJSON_GetObjectItem(publication, "links")) {
            if (jsonHasRel(link, "http://opds-spec.org/acquisition") || jsonHasRel(link, "http://opds-spec.org/acquisition/open-access"))
                entry.acquisitions.push_back(jsonLink(link, url));
        }
        // A publication offered only for sale, loan, or subscription is left out, as in Atom.
        if (entry.isBook()) feed.entries.push_back(entry);
    }
}

static Opds::Feed parseJson(const char *json, size_t length, const std::string &url)
{
    Opds::Feed feed;
    cJSON *root = cJSON_ParseWithLength(json, length), *link, *group;
    if (!cJSON_IsObject(root)) {
        feed.error = "The catalog could not be read";
        cJSON_Delete(root);
        return feed;
    }
    feed.title = jsonText(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "metadata"), "title"));
    cJSON_ArrayForEach(link, cJSON_GetObjectItem(root, "links")) {
        std::string href = Opds::resolve(url, jsonText(cJSON_GetObjectItem(link, "href")));
        if (jsonHasRel(link, "next")) feed.next = href;
        else if (jsonHasRel(link, "start")) feed.start = href;
        // A search link is a URI template (RFC 6570) to fill in, such as "search{?query}".
        else if (jsonHasRel(link, "search") && feed.search.empty()) feed.search = href;
    }
    jsonNavigation(feed, cJSON_GetObjectItem(root, "navigation"), url);
    // A group with a feed of its own leads to it; the others' items are listed here.
    cJSON_ArrayForEach(group, cJSON_GetObjectItem(root, "groups")) {
        std::string own;
        cJSON_ArrayForEach(link, cJSON_GetObjectItem(group, "links"))
            if (jsonHasRel(link, "self")) own = Opds::resolve(url, jsonText(cJSON_GetObjectItem(link, "href")));
        if (!own.empty()) {
            Opds::Entry entry;
            entry.title = jsonText(cJSON_GetObjectItem(cJSON_GetObjectItem(group, "metadata"), "title"));
            entry.feed = own;
            feed.entries.push_back(entry);
            continue;
        }
        jsonNavigation(feed, cJSON_GetObjectItem(group, "navigation"), url);
        jsonPublications(feed, cJSON_GetObjectItem(group, "publications"), url);
    }
    jsonPublications(feed, cJSON_GetObjectItem(root, "publications"), url);
    cJSON_Delete(root);
    return feed;
}

Opds::Feed Opds::parse(const char *xml, size_t length, const std::string &url)
{
    // An OPDS 2.0 feed is JSON, an object; an OPDS 1 feed is Atom XML.
    size_t start = 0;
    while (start < length && isspace((unsigned char)xml[start])) start++;
    if (start < length && xml[start] == '{') return parseJson(xml + start, length - start, url);
    Feed feed;
    XMLDocument document;
    if (document.Parse(xml, length) != tinyxml2::XML_SUCCESS) {
        feed.error = std::string("The catalog could not be read: ") + document.ErrorStr();
        return feed;
    }
    const XMLElement *root = document.RootElement();
    if (!root || !named(root, "feed")) {
        feed.error = "That is not an OPDS catalog";
        return feed;
    }
    feed.title = text(child(root, "title"));
    for (auto element : children(root, "link")) {
        Link l = link(element, url);
        if (l.rel == "next") feed.next = l.href;
        else if (l.rel == "start") feed.start = l.href;
        else if (l.rel == "search" && feed.search.empty()) feed.search = l.href;
    }
    for (auto element : children(root, "entry")) {
        Entry entry;
        entry.id = text(child(element, "id"));
        entry.title = text(child(element, "title"));
        if (auto author = child(element, "author")) entry.author = text(child(author, "name"));
        entry.summary = text(child(element, "summary"));
        if (entry.summary.empty()) entry.summary = text(child(element, "content"));
        for (auto linkElement : children(element, "link")) {
            Link l = link(linkElement, url);
            if (isAcquisition(l.rel)) entry.acquisitions.push_back(l);
            else if (!isFeed(l.type)) continue;
            else if (l.rel == "related") entry.related.push_back(l);
            else if (entry.feed.empty() && l.rel != "alternate" && l.rel != "self") entry.feed = l.href;
        }
        // An entry leading to another feed, or offering a book, is shown; others, such as
        // a book offered only for sale, are not.
        if (!entry.feed.empty() || entry.isBook()) feed.entries.push_back(entry);
    }
    return feed;
}

std::string Opds::searchTemplate(const char *xml, size_t length, const std::string &url)
{
    XMLDocument document;
    if (document.Parse(xml, length) != tinyxml2::XML_SUCCESS || !document.RootElement()) return "";
    std::string found;
    for (auto element : children(document.RootElement(), "Url")) {
        const char *type = element->Attribute("type"), *templ = element->Attribute("template");
        if (!templ) continue;
        if (type && isFeed(type)) return resolve(url, templ);
        if (found.empty()) found = resolve(url, templ);
    }
    return found;
}

// Fill in a search template: OpenSearch's {searchTerms}, or an OPDS 2.0 URI template's
// variable "query" (RFC 6570), in its simple form {query} or its query forms {?query} and
// {&query}. Variables the device does not supply, such as OpenSearch's optional {count?}
// or a template's {?page}, are left out.
std::string Opds::searchUrl(const std::string &searchTemplate, const std::string &terms)
{
    std::string encoded;
    for (unsigned char c : terms) {
        if (isalnum(c) || strchr("-._~", c)) encoded += c;
        else { char escape[4]; snprintf(escape, sizeof escape, "%%%02X", c); encoded += escape; }
    }
    std::string url;
    size_t at = 0;
    for (size_t open; (open = searchTemplate.find('{', at)) != std::string::npos;) {
        size_t close = searchTemplate.find('}', open);
        if (close == std::string::npos) break;
        url += searchTemplate.substr(at, open - at);
        std::string expression = searchTemplate.substr(open + 1, close - open - 1);
        char form = !expression.empty() && (expression[0] == '?' || expression[0] == '&') ? expression[0] : 0;
        if (form) expression.erase(0, 1);
        bool first = true;
        for (size_t start = 0; start <= expression.size();) {
            size_t comma = expression.find(',', start);
            if (comma == std::string::npos) comma = expression.size();
            std::string name = expression.substr(start, comma - start);
            name = name.substr(0, name.find_first_of(":*?"));
            if (name == "searchTerms" || name == "query") {
                if (form) url += std::string(1, first ? form : '&') + name + "=";
                url += encoded;
                first = false;
            }
            start = comma + 1;
        }
        at = close + 1;
    }
    return url + searchTemplate.substr(at);
}
