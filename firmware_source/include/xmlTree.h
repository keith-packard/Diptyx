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

// XML documents as trees, read by our own reader of their tokens (xmlScan.h), which replaced
// Expat (the static memory plan). The classes and methods are named as TinyXML-2's
// (which the firmware used before) for the parts the firmware uses, so code reads the same;
// only reading is offered. A document is read whole (Parse), or, for a book's chapters,
// visited as it is read (ParseVisiting) holding only its open elements and a few of their
// earlier siblings, so a chapter of any length takes little memory. The reader takes its
// input in pieces, so a document need not be in memory whole either (ParseVisiting's source).

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include "allocation.h"

namespace xml {

class XMLDocument;
class TokenBound;
class XMLElement;
class XMLText;
class XMLComment;
class XMLVisitor;
struct Disposer;

// As TinyXML-2: text is as written, but white space alone before markup is not text, in
// either mode; PEDANTIC_WHITESPACE keeps it where it is an element's whole content.
enum Whitespace {
    PRESERVE_WHITESPACE,
    PEDANTIC_WHITESPACE,
};

// XML_ERROR_NO_MEMORY: the reader, or its buffers, could not be had, which says nothing of
// the document.
enum XMLError { XML_SUCCESS = 0, XML_ERROR_PARSING = 1, XML_ERROR_EMPTY_DOCUMENT = 2, XML_ERROR_STOPPED = 3,
                XML_ERROR_NO_MEMORY = 4 };

// The tree's nodes, attributes, and their text live as long as the document is read, in the
// xml pool (Memory::xml), apart from what the reading makes and keeps.
class XMLAttribute : public Memory::InPool<Memory::xml> {
public:
    const char *Name() const { return name.c_str(); }
    const char *Value() const { return value.c_str(); }
    const XMLAttribute *Next() const { return next; }
    int IntValue() const;

private:
    friend class XMLElement;
    friend class Reader;
    friend class XMLDocument;
    Memory::XmlString name, value;
    XMLAttribute *next = nullptr;
};

class XMLNode : public Memory::InPool<Memory::xml> {
public:
    virtual ~XMLNode();
    XMLNode(const XMLNode &) = delete;
    XMLNode &operator=(const XMLNode &) = delete;

    virtual XMLElement *ToElement() { return nullptr; }
    virtual const XMLElement *ToElement() const { return nullptr; }
    virtual XMLText *ToText() { return nullptr; }
    virtual const XMLText *ToText() const { return nullptr; }
    virtual const XMLComment *ToComment() const { return nullptr; }
    virtual XMLDocument *ToDocument() { return nullptr; }
    virtual const XMLDocument *ToDocument() const { return nullptr; }

    // An element's name, a text's or comment's content; null for the document.
    virtual const char *Value() const { return nullptr; }

    const XMLNode *Parent() const { return parent; }
    XMLNode *Parent() { return parent; }
    const XMLNode *FirstChild() const { return first; }
    const XMLNode *LastChild() const { return last; }
    const XMLNode *NextSibling() const { return next; }
    const XMLNode *PreviousSibling() const { return prev; }
    bool NoChildren() const { return !first; }
    const XMLDocument *GetDocument() const { return document; }

    const XMLElement *FirstChildElement(const char *name = nullptr) const;
    const XMLElement *LastChildElement(const char *name = nullptr) const;
    const XMLElement *NextSiblingElement(const char *name = nullptr) const;
    const XMLElement *PreviousSiblingElement(const char *name = nullptr) const;
    // The same, matching names without their namespace prefixes (dc:title is title).
    const XMLElement *FirstChildElementIgnoreNamespace(const char *name = nullptr) const;
    const XMLElement *NextSiblingElementIgnoreNamespace(const char *name = nullptr) const;

#define XML_MUTABLE(F)                                                                           \
    XMLElement *F(const char *name = nullptr)                                                    \
    {                                                                                            \
        return const_cast<XMLElement *>(static_cast<const XMLNode *>(this)->F(name));            \
    }
    XML_MUTABLE(FirstChildElement)
    XML_MUTABLE(LastChildElement)
    XML_MUTABLE(NextSiblingElement)
    XML_MUTABLE(PreviousSiblingElement)
    XML_MUTABLE(FirstChildElementIgnoreNamespace)
    XML_MUTABLE(NextSiblingElementIgnoreNamespace)
#undef XML_MUTABLE

    // Visit this node and its descendants, as TinyXML-2's Accept does: a visitor returning
    // false from VisitEnter skips the children; false from anything else ends the walk.
    virtual bool Accept(XMLVisitor *visitor) const = 0;

    void DeleteChildren();

protected:
    explicit XMLNode(XMLDocument *document) : document(document) {}
    void append(XMLNode *child);
    void remove(XMLNode *child);   // unlinks and deletes it

private:
    friend class Reader;
    friend class XMLDocument;
    XMLDocument *document;
    XMLNode *parent = nullptr, *first = nullptr, *last = nullptr, *prev = nullptr, *next = nullptr;
    bool hadChild = false;   // any child, even one since let go
};

class XMLElement : public XMLNode {
public:
    ~XMLElement() override;
    XMLElement *ToElement() override { return this; }
    const XMLElement *ToElement() const override { return this; }
    const char *Value() const override { return name.c_str(); }
    const char *Name() const { return name.c_str(); }

    // The value of the attribute name, if it has one (and, given value, only if it is that).
    const char *Attribute(const char *name, const char *value = nullptr) const;
    const XMLAttribute *FindAttribute(const char *name) const;
    const XMLAttribute *FirstAttribute() const { return attributes; }
    int IntAttribute(const char *name, int otherwise = 0) const;
    // The text of its first child, if that is text.
    const char *GetText() const;
    // Its place among its parent's elements, from 0, even where the earlier ones have been
    // let go (ParseVisiting keeps only a few): :first-child is index 0, not "no previous".
    unsigned ElementIndex() const { return index; }
    // Whether white space alone came just before its start tag (and so was not kept as text).
    bool hasPrecedingWhitespace = false;
    // Where its start tag begins in the input, in bytes from the start (ParseVisiting), for a
    // later reading to resume there (XMLDocument::resuming).
    long long StartOffset() const { return startOffset; }
    // An element ParseVisiting began reading whole and let go of past the document's
    // wholeBudget (XMLVisitor::MayRelease): visited as it streams in, as any other.
    bool Released() const { return released; }

    bool Accept(XMLVisitor *visitor) const override;

private:
    friend class Reader;
    friend class XMLDocument;
    explicit XMLElement(XMLDocument *document) : XMLNode(document) {}
    Memory::XmlString name;
    XMLAttribute *attributes = nullptr;
    unsigned index = 0;
    unsigned elements = 0;   // child elements seen, kept or not
    long long startOffset = -1;
    bool released = false;
};

class XMLText : public XMLNode {
public:
    XMLText *ToText() override { return this; }
    const XMLText *ToText() const override { return this; }
    const char *Value() const override { return text.c_str(); }
    bool CData() const { return cdata; }
    bool Accept(XMLVisitor *visitor) const override;

private:
    friend class Reader;
    friend class XMLDocument;
    explicit XMLText(XMLDocument *document) : XMLNode(document) {}
    Memory::XmlString text;
    bool cdata = false;
};

class XMLComment : public XMLNode {
public:
    const XMLComment *ToComment() const override { return this; }
    const char *Value() const override { return text.c_str(); }
    bool Accept(XMLVisitor *visitor) const override;

private:
    friend class Reader;
    explicit XMLComment(XMLDocument *document) : XMLNode(document) {}
    Memory::XmlString text;
};

class XMLVisitor {
public:
    virtual ~XMLVisitor() = default;
    virtual bool VisitEnter(const XMLDocument &) { return true; }
    virtual bool VisitExit(const XMLDocument &) { return true; }
    virtual bool VisitEnter(const XMLElement &, const XMLAttribute *) { return true; }
    virtual bool VisitExit(const XMLElement &) { return true; }
    virtual bool Visit(const XMLText &) { return true; }
    virtual bool Visit(const XMLComment &) { return true; }
    // A reading that resumes (XMLDocument::resuming) is given the processing instruction
    // diptyx-resume here, where its own text ends and the document's resumes.
    virtual void Resumed(const char *) {}
    // A processing instruction within the document, read as it streams in (ParseVisiting),
    // which ends the text before it.
    virtual void Instruction() {}
    // Whether an element ParseVisiting is reading whole, which has grown past the document's
    // wholeBudget, may be visited as it streams in after all: entered now, its children read
    // so far visited, and the rest as they come.
    virtual bool MayRelease(const XMLElement &) { return false; }
};

// Where ParseVisiting's input comes from: each call fills buffer with up to size bytes and
// returns how many, 0 at the end, or -1 for an error reading it.
using Source = long (*)(void *context, char *buffer, size_t size);

class XMLDocument : public XMLNode {
public:
    // With processEntities, text and attributes have their entities replaced, as XML says;
    // without, text is as written, its entity and character references left for the reader
    // (a book's chapters, whose text is decoded as it is drawn), and attributes have XML's
    // own replaced. Either way an entity no DTD declares (XHTML's &nbsp;) is left as written.
    explicit XMLDocument(bool processEntities = true, Whitespace whitespace = PRESERVE_WHITESPACE);
    ~XMLDocument() override;
    XMLDocument *ToDocument() override { return this; }
    const XMLDocument *ToDocument() const override { return this; }

    // Read a whole document. nBytes (SIZE_MAX: up to a null) of xml.
    XMLError Parse(const char *xml, size_t nBytes = SIZE_MAX);
    // Elements for which prune returns true are left out, with all within them: a book's
    // manifest, read as a stream instead, and metadata nothing reads. prune sees an element as
    // its start tag is read, its earlier siblings kept already in the tree. Whole, a text is
    // kept to TREE_TEXT_MOST bytes.
    XMLError Parse(Source source, void *context, bool (*prune)(const XMLElement &) = nullptr);
    static constexpr size_t TREE_TEXT_MOST = 2048;
    // Read a document from source, visiting each node as it is read rather than building
    // the whole tree first. An element is entered as soon as its start tag is read. Once it
    // is exited its children are let go, and it stays, without them, as an earlier sibling
    // of those after it, but only the last few do (ElementIndex counts them all). An element
    // for which whole returns true is read completely and then visited as Accept would, so
    // the visitor can look at its descendants. The visitor sees the calls Accept would make,
    // and reading stops where Accept's walk would stop. A document that turns out to be
    // malformed has been visited up to the error.
    XMLError ParseVisiting(Source source, void *context, XMLVisitor *visitor,
                           bool (*whole)(const XMLElement &) = nullptr);
    // The same, reading nBytes of xml.
    XMLError ParseVisiting(const char *xml, size_t nBytes, XMLVisitor *visitor,
                           bool (*whole)(const XMLElement &) = nullptr);
    // During ParseVisiting, read an element open there again from its start tag in source
    // (its input from StartOffset on, in the document's encoding), visiting its descendants
    // as ParseVisiting does, beneath the element itself, so they have its ancestors; the
    // element is neither entered nor exited, and reading stops at its end tag, its children
    // then let go. So an element measured before it is laid out (a table's columns) need not
    // be held whole: it is read twice instead.
    XMLError ReadAgain(XMLElement &element, Source source, void *context, XMLVisitor *visitor);
    // Whether ReadAgain can read the element being read now: not in UTF-16, as offsets there
    // are not of characters a reading can begin at.
    bool CanReadAgain() const { return streaming && !utf16 && reading; }
    // Whether every element now visited has all its siblings: true unless ParseVisiting is
    // visiting an element as its start tag is read; inside an element read whole, it is true.
    bool SiblingsComplete() const { return !streaming || wholeDepth > 0; }
    // How far through its input a reading is (bytes from the start), for progress; -1 when
    // not reading.
    long BytesRead() const;

    const XMLElement *RootElement() const { return FirstChildElement(); }
    XMLElement *RootElement() { return FirstChildElement(); }
    bool Error() const { return error != XML_SUCCESS; }
    XMLError ErrorID() const { return error; }
    const char *ErrorStr() const { return errorText.c_str(); }
    int ErrorLineNum() const { return errorLine; }
    static const char *ErrorIDToName(XMLError error);

    bool Accept(XMLVisitor *visitor) const override;

    // Earlier siblings ParseVisiting keeps of each element (for CSS's + and ~).
    static constexpr unsigned KEPT_SIBLINGS = 8;
    // About the most an element read whole may hold of memory, past which its visitor is
    // asked whether it may be let go (XMLVisitor::MayRelease); unbounded unless set.
    size_t wholeBudget = SIZE_MAX;

    // A reading resumed partway through a document is given, after the document's text up to
    // the element its open elements begin with, start tags reopening those elements, with the
    // last few earlier siblings of each as empty elements, then the document from where it
    // resumes. Set, two processing instructions in that text are taken as the firmware's own:
    // <?diptyx-index N?> gives the element open there N earlier child elements than it has
    // seen, so ElementIndex counts the siblings let go; <?diptyx-resume DATA?> is passed to
    // the visitor's Resumed, where the document's own text begins again.
    bool resuming = false;
    // Whether the reading's input is UTF-16, which a resumed reading's text cannot join.
    bool Utf16() const { return utf16; }

private:
    friend class Reader;
    friend class XMLNode;
    // While a document is read as a stream, the nodes and attributes it lets go are kept here,
    // cleared, their strings keeping their room, and made again from here: a reading then
    // allocates only as it reaches more nodes at once than it has held before, which its open
    // elements and the siblings kept of each bound. Freed as the reading ends.
    XMLNode *spareNodes[2] = {nullptr, nullptr};   // elements, texts; linked through next
    XMLAttribute *spareAttributes = nullptr;
    void dispose(XMLNode *node);
    void dispose(XMLAttribute *attributes);
    XMLElement *newElement();
    XMLText *newText();
    XMLAttribute *newAttribute();
    void freeSpares();
    friend struct Disposer;
    bool processEntities;
    Whitespace whitespace;
    bool streaming = false;
    bool utf16 = false;
    std::string encoding;   // as the XML declaration names it, for ReadAgain
    int wholeDepth = 0;
    void *reading = nullptr;   // the reader of tokens (xmlScan.h's Scanner), while reading
    const TokenBound *readingBound = nullptr;   // its bound, which maps its places to ours
    XMLError error = XML_SUCCESS;
    std::string errorText;
    int errorLine = 0;
};

}
