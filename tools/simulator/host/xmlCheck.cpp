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

// --xml-check FILE...: each document read by the firmware's XML layer (xmlTree.h) as the
// firmware reads it, and a line printed for each way of reading it: the file, the mode
// (whole: Parse and Accept; stream: ParseVisiting, tables and style elements read whole),
// the seed of a visitor that stops at pseudo-random calls (0 never stops), a hash of every
// visit it saw (names, attributes, parents, earlier siblings, places, texts), the visits'
// count, and the error, if any, with its line. Two readers of XML (Expat's, and the static
// memory plan's own tokenizer) must print the same lines for every document; the notes'
// tools/stream-check/xml-check runs it over every EPUB of a folder. Chapters (.html, .xhtml,
// .htm) are read with entities left as written and white space kept; other documents (.opf,
// .ncx) with entities replaced.
#include "xmlTree.h"
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <strings.h>

namespace {

struct Recorder : xml::XMLVisitor {
    uint64_t hash = 1469598103934665603ull;
    unsigned long visits = 0;
    unsigned seed, calls = 0;
    explicit Recorder(unsigned seed) : seed(seed) {}
    // With $DUODECIMO_XML_CHECK_TRACE, the visits themselves too, a piece a line, to print.
    std::string trace;
    static bool tracing() { static const bool on = getenv("DUODECIMO_XML_CHECK_TRACE") != nullptr; return on; }
    void add(const char *s, size_t n)
    {
        for (size_t i = 0; i < n; i++) hash = (hash ^ (unsigned char)s[i]) * 1099511628211ull;
        hash = (hash ^ 0xff) * 1099511628211ull;   // ends each piece
        if (tracing()) trace.append(s, n).push_back('\n');
    }
    void add(const char *s) { add(s, s ? strlen(s) : 0); }
    void add(long long n)
    {
        char b[24];
        add(b, (size_t)snprintf(b, sizeof b, "%lld", n));
    }
    bool decide()
    {
        visits++;
        calls++;
        if (!seed) return true;
        unsigned h = (calls * 2654435761u) ^ seed;
        return (h % 97) != 0;
    }
    static const char *name(const xml::XMLNode *n)
    {
        const xml::XMLElement *e = n ? n->ToElement() : nullptr;
        return e ? e->Name() : (n && n->ToDocument() ? "#doc" : "-");
    }
    // An element read whole: its descendants as the visitor could walk them.
    void subtree(const xml::XMLNode *n)
    {
        for (const xml::XMLNode *c = n->FirstChild(); c; c = c->NextSibling()) {
            if (const xml::XMLElement *e = c->ToElement()) {
                add("<");
                add(e->Name());
                for (const xml::XMLAttribute *a = e->FirstAttribute(); a; a = a->Next()) {
                    add(a->Name());
                    add(a->Value());
                }
                subtree(c);
                add(">");
            } else if (c->ToText()) add(c->Value());
        }
    }
    bool VisitEnter(const xml::XMLDocument &) override { add("D"); return decide(); }
    bool VisitExit(const xml::XMLDocument &) override { add("/D"); return decide(); }
    bool VisitEnter(const xml::XMLElement &e, const xml::XMLAttribute *a) override
    {
        add("E");
        add(e.Name());
        for (; a; a = a->Next()) {
            add(a->Name());
            add(a->Value());
        }
        add(name(e.Parent()));
        // Its earlier siblings as a selector sees them (+ and ~), and its place among them.
        for (const xml::XMLElement *p = e.PreviousSiblingElement(); p; p = p->PreviousSiblingElement()) add(p->Name());
        add((long long)e.ElementIndex());
        add((long long)e.StartOffset());
        add(e.GetText() ? "text" : "none");
        add(e.hasPrecedingWhitespace ? "ws" : "-");
        if (!strcasecmp(e.Name(), "table") || !strcasecmp(e.Name(), "style")) subtree(&e);
        return decide();
    }
    bool VisitExit(const xml::XMLElement &e) override
    {
        add("/E");
        add(e.Name());
        return decide();
    }
    bool Visit(const xml::XMLText &t) override
    {
        add(t.CData() ? "CDATA" : "T");
        add(t.Value());
        return decide();
    }
    bool Visit(const xml::XMLComment &c) override
    {
        add("C");
        add(c.Value());
        return decide();
    }
    void Instruction() override { add("PI"); }
};

bool whole(const xml::XMLElement &e) { return !strcasecmp(e.Name(), "table") || !strcasecmp(e.Name(), "style"); }

void line(const char *file, const char *mode, unsigned seed, const Recorder &r, const xml::XMLDocument &d)
{
    printf("%s\t%s\t%u\t%016llx\t%lu\t%s\t%d\n", file, mode, seed, (unsigned long long)r.hash, r.visits,
           d.Error() ? xml::XMLDocument::ErrorIDToName(d.ErrorID()) : "-", d.Error() ? d.ErrorLineNum() : 0);
    if (Recorder::tracing()) printf("%s", r.trace.c_str());
}

}

int xmlCheck(int argc, char **argv, int first)
{
    int files = 0;
    for (int i = first; i < argc; i++) {
        std::ifstream in(argv[i], std::ios::binary);
        if (!in) {
            fprintf(stderr, "xml check: no file %s\n", argv[i]);
            continue;
        }
        std::stringstream ss;
        ss << in.rdbuf();
        std::string text = ss.str();
        const char *dot = strrchr(argv[i], '.');
        bool chapter = dot && (!strcasecmp(dot, ".html") || !strcasecmp(dot, ".xhtml") || !strcasecmp(dot, ".htm"));
        files++;
        for (unsigned seed : {0u, 1u, 7u, 1234567u}) {
            xml::XMLDocument a(!chapter, chapter ? xml::PEDANTIC_WHITESPACE : xml::PRESERVE_WHITESPACE);
            a.Parse(text.data(), text.size());
            Recorder told(seed);
            if (!a.Error()) a.Accept(&told);
            line(argv[i], "whole", seed, told, a);
            if (!chapter) continue;
            xml::XMLDocument b(false, xml::PEDANTIC_WHITESPACE);
            Recorder streamed(seed);
            b.ParseVisiting(text.data(), text.size(), &streamed, whole);
            line(argv[i], "stream", seed, streamed, b);
        }
    }
    fprintf(stderr, "xml check: %d documents\n", files);
    return 0;
}
