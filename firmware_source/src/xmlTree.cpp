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


#include "xmlTree.h"
#include "allocation.h"
#include "board.h"
#include "tokenBound.h"

#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>

#include "expat.h"
#include "xmlScan.h"

// Sixteen bytes of salt, as Expat 2.11 takes it (XML_SetHashSalt16Bytes).
#ifdef ESP_PLATFORM
#include "esp_random.h"
static void hashSalt(uint8_t salt[16])
{
    esp_fill_random(salt, 16);
}
#else
#include <random>
static void hashSalt(uint8_t salt[16])
{
    std::random_device random;
    for (int i = 0; i < 16; i += 4) {
        uint32_t word = random();
        memcpy(salt + i, &word, 4);
    }
}
#endif

namespace xml {

int XMLAttribute::IntValue() const
{
    return (int)strtol(value.c_str(), nullptr, 10);
}

XMLNode::~XMLNode()
{
    DeleteChildren();
}

void XMLNode::append(XMLNode *child)
{
    hadChild = true;
    child->parent = this;
    child->prev = last;
    child->next = nullptr;
    if (last) last->next = child;
    else first = child;
    last = child;
}

void XMLNode::remove(XMLNode *child)
{
    if (child->prev) child->prev->next = child->next;
    else first = child->next;
    if (child->next) child->next->prev = child->prev;
    else last = child->prev;
    delete child;
}

void XMLNode::DeleteChildren()
{
    while (first) remove(first);
}

static bool named(const XMLNode *node, const char *name)
{
    return node->ToElement() && (!name || !strcmp(node->Value(), name));
}

const XMLElement *XMLNode::FirstChildElement(const char *name) const
{
    for (const XMLNode *n = first; n; n = n->next)
        if (named(n, name)) return n->ToElement();
    return nullptr;
}

const XMLElement *XMLNode::LastChildElement(const char *name) const
{
    for (const XMLNode *n = last; n; n = n->prev)
        if (named(n, name)) return n->ToElement();
    return nullptr;
}

const XMLElement *XMLNode::NextSiblingElement(const char *name) const
{
    for (const XMLNode *n = next; n; n = n->next)
        if (named(n, name)) return n->ToElement();
    return nullptr;
}

const XMLElement *XMLNode::PreviousSiblingElement(const char *name) const
{
    for (const XMLNode *n = prev; n; n = n->prev)
        if (named(n, name)) return n->ToElement();
    return nullptr;
}

// A name without its namespace prefix.
static const char *local(const char *name)
{
    const char *colon = strrchr(name, ':');
    return colon ? colon + 1 : name;
}

static bool namedIgnoringPrefix(const XMLNode *node, const char *name)
{
    return node->ToElement() && (!name || !strcmp(local(node->Value()), local(name)));
}

const XMLElement *XMLNode::FirstChildElementIgnoreNamespace(const char *name) const
{
    for (const XMLNode *n = first; n; n = n->next)
        if (namedIgnoringPrefix(n, name)) return n->ToElement();
    return nullptr;
}

const XMLElement *XMLNode::NextSiblingElementIgnoreNamespace(const char *name) const
{
    for (const XMLNode *n = next; n; n = n->next)
        if (namedIgnoringPrefix(n, name)) return n->ToElement();
    return nullptr;
}

long XMLDocument::BytesRead() const
{
    if (!reading) return -1;
    long long at = readingOwn ? static_cast<const Scanner *>(reading)->byteIndex()
                              : XML_GetCurrentByteIndex64(static_cast<XML_Parser>(reading));
    return (long)(readingBound ? readingBound->sourceOffset(at) : at);
}

const char *XMLDocument::ErrorIDToName(XMLError error)
{
    switch (error) {
    case XML_SUCCESS: return "XML_SUCCESS";
    case XML_ERROR_EMPTY_DOCUMENT: return "XML_ERROR_EMPTY_DOCUMENT";
    case XML_ERROR_STOPPED: return "XML_ERROR_STOPPED";
    case XML_ERROR_NO_MEMORY: return "XML_ERROR_NO_MEMORY";
    default: return "XML_ERROR_PARSING";
    }
}

XMLElement::~XMLElement()
{
    while (attributes) {
        XMLAttribute *next = attributes->next;
        delete attributes;
        attributes = next;
    }
}

const XMLAttribute *XMLElement::FindAttribute(const char *name) const
{
    for (const XMLAttribute *a = attributes; a; a = a->next)
        if (a->name == name) return a;
    return nullptr;
}

const char *XMLElement::Attribute(const char *name, const char *value) const
{
    const XMLAttribute *a = FindAttribute(name);
    if (!a || (value && a->value != value)) return nullptr;
    return a->Value();
}

int XMLElement::IntAttribute(const char *name, int otherwise) const
{
    const XMLAttribute *a = FindAttribute(name);
    return a ? a->IntValue() : otherwise;
}

const char *XMLElement::GetText() const
{
    const XMLNode *child = FirstChild();
    return child && child->ToText() ? child->Value() : nullptr;
}

bool XMLElement::Accept(XMLVisitor *visitor) const
{
    if (visitor->VisitEnter(*this, attributes)) {
        for (const XMLNode *n = FirstChild(); n; n = n->NextSibling())
            if (!n->Accept(visitor)) break;
    }
    return visitor->VisitExit(*this);
}

bool XMLText::Accept(XMLVisitor *visitor) const
{
    return visitor->Visit(*this);
}

bool XMLComment::Accept(XMLVisitor *visitor) const
{
    return visitor->Visit(*this);
}

XMLDocument::XMLDocument(bool processEntities, Whitespace whitespace)
    : XMLNode(this), processEntities(processEntities), whitespace(whitespace)
{
}

XMLDocument::~XMLDocument()
{
    DeleteChildren();
}

bool XMLDocument::Accept(XMLVisitor *visitor) const
{
    if (visitor->VisitEnter(*this)) {
        for (const XMLNode *n = FirstChild(); n; n = n->NextSibling())
            if (!n->Accept(visitor)) break;
    }
    return visitor->VisitExit(*this);
}

// Windows-1252, which books declare and Expat does not know: Latin-1 but for 0x80 to 0x9F.
static const uint16_t CP1252_HIGH[32] = {
    0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
    0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD, 0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
    0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178,
};

static int XMLCALL unknownEncoding(void *, const XML_Char *name, XML_Encoding *info)
{
    if (strcasecmp(name, "windows-1252") && strcasecmp(name, "cp1252") && strcasecmp(name, "x-cp1252"))
        return XML_STATUS_ERROR;
    for (int i = 0; i < 256; i++) info->map[i] = i >= 0x80 && i < 0xA0 ? CP1252_HIGH[i - 0x80] : i;
    info->data = nullptr;
    info->convert = nullptr;
    info->release = nullptr;
    return XML_STATUS_OK;
}

// One reading of a document, through Expat's callbacks.
class Reader {
public:
    Reader(XMLDocument &doc, XMLVisitor *visitor, bool (*whole)(const XMLElement &))
        : doc(doc), visitor(visitor), whole(whole), current(&doc)
    {
    }
    XMLError run(Source source, void *context);
    // Building the whole tree, the elements for which it returns true are kept without their
    // content (XMLDocument::Parse).
    bool (*prune)(const XMLElement &) = nullptr;
    // Reading an element open in the document again (XMLDocument::ReadAgain): its start tag,
    // the input's first, stands for it, and its end tag ends the reading.
    XMLElement *within = nullptr;

private:
    int pruned = 0;   // within a pruned element: how deep, counting it
    int withinDepth = 0;   // reading within: the elements open, counting it
    // Each level of ParseVisiting is the document or an open element: whether its children
    // are visited, whether it was entered and so is owed an exit, whether it has already
    // been exited (a child's walk returned false), and whether it is in, or is the root
    // of, an element read whole.
    struct Level {
        XMLNode *node;
        bool visitChildren, entered, exited, keep, wholeRoot;
    };
    XMLDocument &doc;
    XMLVisitor *visitor;   // null when building the whole tree
    bool (*whole)(const XMLElement &);
    XML_Parser parser = nullptr;
    // Or our own reader of tokens (xmlScan.h), in Expat's place: in the simulator with
    // $DUODECIMO_XML=own, while the two are compared (the simulator's --xml-check).
    Scanner *scanner = nullptr;
    void stopParsing()
    {
        if (scanner) scanner->stop();
        else XML_StopParser(parser, XML_FALSE);
    }
    long long byteIndex() const { return scanner ? scanner->byteIndex() : (long long)XML_GetCurrentByteIndex64(parser); }
    void freeParser()
    {
        if (scanner) {
            scanner->~Scanner();
            memoryFree(scanner);
            scanner = nullptr;
        } else if (parser) {
            XML_ParserFree(parser);
        }
        parser = nullptr;
    }
    // The document's tokens held within bounds as Expat is fed them (tokenBound.h), and
    // Expat's places mapped back to the document's.
    TokenBound bound;
    XMLNode *current;
    std::vector<Level, Memory::In<Level, Memory::xml>> levels;   // as long as the document (xmlTree.h)
    Memory::XmlString text;
    bool textCdata = false;
    bool textFull = false;   // building the whole tree, the text has its fill (TREE_TEXT_MOST)
    bool done = false;
    // About what the element being read whole holds so far (XMLDocument::wholeBudget).
    size_t wholeBytes = 0;
    void held(size_t bytes);
    void release();

    void child(XMLNode *node);
    void childFailed();
    void flushText();
    void startElement(const XML_Char *name, const XML_Char **attributes);
    void endElement();

    // Expat is C: nothing may be thrown through it (its frames have no unwind tables on the
    // device), and the handlers allocate, and visit the layout, which allocates too. A
    // failure is kept, the parser stopped, and the failure thrown again once Expat returns.
    std::exception_ptr failure;
    template <typename F>
    static void guard(void *r, F &&work) noexcept
    {
        Reader *reader = static_cast<Reader *>(r);
        if (reader->failure) return;
        try {
            work();
        } catch (...) {
            reader->failure = std::current_exception();
            reader->stopParsing();
        }
    }

    static void XMLCALL onStart(void *r, const XML_Char *name, const XML_Char **attributes)
    {
        guard(r, [&] {
            static_cast<Reader *>(r)->startElement(name, attributes);
        });
    }
    static void XMLCALL onEnd(void *r, const XML_Char *)
    {
        guard(r, [&] {
            static_cast<Reader *>(r)->endElement();
        });
    }
    static void XMLCALL onCharacters(void *r, const XML_Char *s, int length)
    {
        guard(r, [&] {
            static_cast<Reader *>(r)->addText(s, length);
        });
    }
    // Without entity processing, text comes here as written (Expat reports what no other
    // handler takes to the default handler); only that inside an element is text.
    static void XMLCALL onDefault(void *r, const XML_Char *s, int length)
    {
        guard(r, [&] {
            Reader *reader = static_cast<Reader *>(r);
            if (reader->current != &reader->doc) {
                reader->addText(s, length);
                return;
            }
            // Outside the root: white space before it counts as before it, as TinyXML-2 has it.
            bool space = length > 0;
            for (int i = 0; i < length && space; i++) space = strchr(" \t\n\r", s[i]) != nullptr;
            reader->precedingWhitespace = space;
        });
    }
    static void XMLCALL onSkippedEntity(void *r, const XML_Char *name, int parameter)
    {
        guard(r, [&] {
            Reader *reader = static_cast<Reader *>(r);
            if (parameter || reader->current == &reader->doc) return;
            reader->addText("&", 1);
            reader->addText(name, strlen(name));
            reader->addText(";", 1);
        });
    }
    static void XMLCALL onCdataStart(void *r)
    {
        guard(r, [&] {
            Reader *reader = static_cast<Reader *>(r);
            reader->flushText();
            reader->precedingWhitespace = false;
            reader->textCdata = true;
        });
    }
    static void XMLCALL onCdataEnd(void *r)
    {
        guard(r, [&] {
            Reader *reader = static_cast<Reader *>(r);
            // A CDATA section is a text of its own, even if empty.
            reader->flushText(true);
            reader->precedingWhitespace = false;
            reader->textCdata = false;
        });
    }
    static void XMLCALL onComment(void *r, const XML_Char *data)
    {
        guard(r, [&] {
            Reader *reader = static_cast<Reader *>(r);
            if (reader->pruned) return;
            reader->flushText();
            reader->precedingWhitespace = false;
            std::unique_ptr<XMLComment> comment(new XMLComment(&reader->doc));
            comment->text = data;   // which may fail, the comment then freed here
            reader->child(comment.release());
        });
    }
    static void XMLCALL onProcessingInstruction(void *r, const XML_Char *target, const XML_Char *data)
    {
        guard(r, [&] {
            Reader *reader = static_cast<Reader *>(r);
            if (reader->pruned) return;
            reader->flushText();
            reader->precedingWhitespace = false;
            // Within the document, where it ends a text node (a compiled copy keeps the break).
            if (reader->visitor && reader->current != &reader->doc && !reader->levels.back().keep)
                reader->visitor->Instruction();
            if (!reader->doc.resuming) return;
            if (!strcmp(target, "diptyx-index")) {
                if (XMLElement *element = reader->current->ToElement()) element->elements = (unsigned)strtoul(data, nullptr, 10);
            } else if (!strcmp(target, "diptyx-resume")) {
                if (reader->visitor && !reader->levels.back().keep) reader->visitor->Resumed(data);
            }
        });
    }
    void addText(const char *s, int length);
    void flushText(bool cdata, bool closing = false);
    void flushPiece();
    bool precedingWhitespace = false;
};

// Without PSRAM, a long text visited as it streams is passed on in pieces of about this many
// bytes, rather than gathered whole: a book in one <pre> (Gutenberg's plain-text editions)
// would otherwise be held entire. Each piece ends after white space where it can, so no word
// is cut; the cuts fall where they do on every reading, so the texts' places recorded in
// pages' starts stay true.
static constexpr size_t TEXT_PIECE = BOARD_PSRAM ? SIZE_MAX : 1024;

void Reader::addText(const char *s, int length)
{
    if (pruned) return;
    // In pieces only as it streams: an element read whole holds its text anyway.
    bool pieces = TEXT_PIECE != SIZE_MAX && visitor && !levels.empty() && !levels.back().keep;
    // Building the whole tree (a package's metadata, a container), a text is kept to its
    // first TREE_TEXT_MOST bytes, ending at a whole character: a title of 10,000 words was
    // held whole, 60 KB, and the book could not be opened.
    if (textFull) return;
    // Line ends become newlines, as XML says (the default handler sees them as written).
    for (int i = 0; i < length; i++) {
        if (!visitor && text.size() >= XMLDocument::TREE_TEXT_MOST) {
            // Ended before a character the bound cut, and nothing more taken until it is kept.
            size_t keep = text.size();
            while (keep > 0 && (static_cast<unsigned char>(text[keep - 1]) & 0xc0) == 0x80) keep--;
            if (keep > 0 && static_cast<unsigned char>(text[keep - 1]) >= 0xc0) keep--;
            text.resize(keep);
            textFull = true;
            return;
        }
        if (s[i] == '\r') {
            text += '\n';
            if (i + 1 < length && s[i + 1] == '\n') i++;
        } else {
            text += s[i];
        }
        // Asked at each character, so where a piece ends depends on the text alone, not on
        // where Expat's chunks of it fall, which differ as a reading begins elsewhere.
        if (pieces && text.size() >= TEXT_PIECE) flushPiece();
    }
}

void Reader::flushText()
{
    flushText(false);
}

// Pass on the text so far as a text of its own, but for what follows its last white space
// (or, with none, the end of its last whole character, outside an entity reference), which
// begins the next piece. Text all white space is kept, as flushText would take it for none.
void Reader::flushPiece()
{
    size_t start = text.find_first_not_of(" \t\n");
    if (start == std::string::npos) {
        // White space alone so far (a long run of it in a <pre>): kept as its last character,
        // which is as much of it as flushText would pass on.
        text.erase(0, text.size() - 1);
        return;
    }
    // After the last white space past the text's start; else after the last whole character,
    // outside an entity reference; else all of it.
    size_t cut = text.find_last_of(" \t\n");
    if (cut != std::string::npos && cut > start) cut++;
    else {
        cut = text.size();
        while (cut > start && (static_cast<unsigned char>(text[cut - 1]) & 0xc0) == 0x80) cut--;   // a character's continuation
        if (cut > start && static_cast<unsigned char>(text[cut - 1]) >= 0xc0) cut--;              // its first byte
        size_t amp = text.find_last_of('&', cut - 1);
        if (amp != std::string::npos && amp > start && text.find(';', amp) >= cut) cut = amp;     // an entity reference
        if (cut <= start) cut = text.size();
    }
    Memory::XmlString rest(text, cut);
    text.resize(cut);
    flushText(textCdata);
    text.swap(rest);
}

// Text ends at markup. White space alone before markup is not text, as TinyXML-2 has it, but
// noted for the element it comes before; in PEDANTIC_WHITESPACE it is where it is all of an
// element's content (closing, with nothing before it).
void Reader::flushText(bool cdata, bool closing)
{
    textFull = false;
    if (pruned || (text.empty() && !cdata)) return;
    precedingWhitespace = false;
    if (!cdata && text.find_first_not_of(" \t\n\r") == std::string::npos &&
        !(closing && doc.whitespace == PEDANTIC_WHITESPACE && !current->hadChild && current != &doc)) {
        text.clear();
        precedingWhitespace = true;
        return;
    }
    XMLText *node = new XMLText(&doc);
    node->text.swap(text);
    node->cdata = cdata;
    text.clear();
    child(node);
}

// A text or comment, visited and let go as it is read unless it is part of an element read
// whole, or kept in the tree when the whole document is being built.
void Reader::child(XMLNode *node)
{
    current->append(node);
    if (!visitor) return;
    const Level &level = levels.back();
    if (level.keep) {
        const XMLText *t = node->ToText();
        held(sizeof(XMLText) + (t ? strlen(t->Value()) : 0));
        return;
    }
    bool result = level.visitChildren && !level.exited ? node->Accept(visitor) : true;
    current->remove(node);
    if (!result) childFailed();
}

// A child's walk returned false. As Accept does, visit no more of the parent's children and
// exit the parent now, passing its result up in turn; once the document is exited, reading
// stops.
void Reader::childFailed()
{
    for (int i = (int)levels.size() - 1; i >= 0; i--) {
        Level &level = levels[i];
        level.visitChildren = false;
        level.exited = true;
        if (level.node == &doc) {
            visitor->VisitExit(doc);
            done = true;
            stopParsing();
            return;
        }
        if (visitor->VisitExit(*level.node->ToElement())) return;
    }
}

// A node joined the element being read whole: past the budget, it is let go if its visitor
// allows.
void Reader::held(size_t bytes)
{
    wholeBytes += bytes;
    if (wholeBytes > doc.wholeBudget) release();
}

// Let the element being read whole go: visited from here as it would have been had it never
// been read whole, so the visitor sees the same calls in the same order. It is entered, each
// of its children and theirs read so far is visited, the open ones entered as they come, and
// the rest are visited as they stream in.
void Reader::release()
{
    size_t root = 0;
    while (root < levels.size() && !levels[root].wholeRoot) root++;
    if (root == levels.size()) return;
    XMLElement *element = levels[root].node->ToElement();
    if (!element || !visitor->MayRelease(*element)) {
        wholeBytes = 0;   // asked again only once as much more is held
        return;
    }
    element->released = true;
    for (size_t i = root; i < levels.size(); i++) levels[i].keep = levels[i].wholeRoot = false;
    for (size_t i = root; i < levels.size(); i++) {
        Level &level = levels[i];
        const Level &parent = levels[i - 1];
        // Entered as startElement enters an element, if its parent's children are visited.
        if (parent.visitChildren && !parent.exited) {
            XMLElement *open = level.node->ToElement();
            level.entered = true;
            level.visitChildren = visitor->VisitEnter(*open, open->FirstAttribute());
        }
        // Its children read so far, all complete but the next level's, visited and let go as
        // endElement and child let them go: a text gone, an element kept, empty, as an
        // earlier sibling.
        XMLNode *open = i + 1 < levels.size() ? levels[i + 1].node : nullptr;
        for (XMLNode *n = const_cast<XMLNode *>(level.node->FirstChild()); n && n != open;) {
            XMLNode *next = const_cast<XMLNode *>(n->NextSibling());
            bool result = level.visitChildren && !level.exited ? n->Accept(visitor) : true;
            if (n->ToElement()) n->DeleteChildren();
            else level.node->remove(n);
            if (!result) {
                childFailed();
                return;
            }
            n = next;
        }
    }
    wholeBytes = 0;
}

void Reader::startElement(const XML_Char *name, const XML_Char **attributes)
{
    if (pruned) {
        pruned++;
        return;
    }
    if (within && withinDepth++ == 0) return;   // the element read again itself
    flushText();
    // Owned here until it joins the tree, so its name or an attribute that cannot be
    // allocated does not leave it behind.
    std::unique_ptr<XMLElement> made(new XMLElement(&doc));
    XMLElement *element = made.get();
    element->name = name;
    // Read again, the input begins at the element's own start tag: offsets stay the outer
    // reading's, so an element within it can be read again in turn.
    element->startOffset = bound.sourceOffset(byteIndex()) + (within ? within->startOffset : 0);
    element->hasPrecedingWhitespace = precedingWhitespace;
    precedingWhitespace = false;
    XMLAttribute **tail = &element->attributes;
    for (int i = 0; attributes[i]; i += 2) {
        XMLAttribute *a = new XMLAttribute();
        *tail = a;   // the element's before its strings are copied, which may fail
        tail = &a->next;
        a->name = attributes[i];
        a->value = attributes[i + 1];
    }
    XMLElement *parentElement = current->ToElement();
    if (parentElement) element->index = parentElement->elements++;
    current->append(made.release());
    if (visitor) {
        const Level parent = levels.back();
        // Earlier siblings beyond the few kept are let go; ElementIndex still counts them.
        if (!parent.keep && parentElement) {
            unsigned kept = 0;
            for (const XMLNode *n = current->LastChild(); n; n = n->PreviousSibling()) kept++;
            while (kept-- > XMLDocument::KEPT_SIBLINGS + 1)
                current->remove(const_cast<XMLNode *>(current->FirstChild()));
        }
        Level level = { element, false, false, false, parent.keep, false };
        if (!parent.keep && parent.visitChildren && !parent.exited) {
            if (whole && whole(*element)) {
                level.keep = level.wholeRoot = true;
                wholeBytes = 0;
            } else {
                level.entered = true;
                level.visitChildren = visitor->VisitEnter(*element, element->FirstAttribute());
            }
        }
        levels.push_back(level);
        current = element;
        if (level.keep) {
            size_t bytes = sizeof(XMLElement) + element->name.size();
            for (const XMLAttribute *a = element->attributes; a; a = a->next)
                bytes += sizeof(XMLAttribute) + a->name.size() + a->value.size();
            held(bytes);
        }
        return;
    }
    current = element;
    if (!visitor && prune && prune(*element)) pruned = 1;
}

void Reader::endElement()
{
    if (pruned > 1) {
        pruned--;
        return;
    }
    if (pruned == 1) {
        // A pruned element ends: it leaves the tree, as nothing within it was kept.
        pruned = 0;
        text.clear();
        textFull = false;
        precedingWhitespace = false;
        XMLNode *parent = current->Parent();
        parent->remove(current);
        current = parent;
        return;
    }
    flushText(false, true);
    precedingWhitespace = false;
    if (within && --withinDepth == 0) {
        // The element read again ends: so does the reading.
        done = true;
        stopParsing();
        return;
    }
    XMLElement *element = current->ToElement();
    current = current->Parent();
    if (!visitor) return;
    const Level level = levels.back();
    levels.pop_back();
    if (level.keep && !level.wholeRoot) return;   // part of an element read whole, visited at its end
    bool result = true;
    if (level.wholeRoot) {
        doc.wholeDepth++;
        result = element->Accept(visitor);
        doc.wholeDepth--;
    } else if (level.entered && !level.exited) {
        result = visitor->VisitExit(*element);
    }
    element->DeleteChildren();
    // An element exited early has already passed its result up.
    if (!result && !level.exited) childFailed();
}

XMLError Reader::run(Source source, void *context)
{
    if (!within) {
        doc.DeleteChildren();
        doc.error = XML_SUCCESS;
        doc.errorText.clear();
        doc.errorLine = 0;
        doc.utf16 = false;
        doc.encoding.clear();
    }
    // Expat's memory through the firmware's allocator, so the caches give way to it: the xml
    // pool's, as the tree's (xmlTree.h).
    static const XML_Memory_Handling_Suite memory = { memoryXmlAllocate, memoryReallocate, memoryFree };
#ifdef DIPTYX_SIMULATOR
    static const bool own = getenv("DUODECIMO_XML") && !strcmp(getenv("DUODECIMO_XML"), "own");
#else
    static const bool own = false;
#endif
    // Read again, the element's text has no declaration, so it is read in the document's.
    const char *knownEncoding = within && !doc.encoding.empty() ? doc.encoding.c_str() : nullptr;
    if (own) {
        Scanner::Handlers h;
        h.startElement = onStart;
        h.endElement = onEnd;
        if (doc.processEntities) {
            h.characters = onCharacters;
            h.skippedEntity = onSkippedEntity;
        } else {
            h.defaultText = onDefault;
        }
        h.cdataStart = onCdataStart;
        h.cdataEnd = onCdataEnd;
        h.comment = onComment;
        h.instruction = onProcessingInstruction;
        if (!within)
            h.declaration = [](void *r, const char *, const char *encoding, int) {
                guard(r, [&] {
                    if (encoding) static_cast<Reader *>(r)->doc.encoding = encoding;
                });
            };
        if (void *place = memoryXmlAllocate(sizeof(Scanner)))
            scanner = new (place) Scanner(h, this, doc.processEntities, knownEncoding);
    } else {
        parser = XML_ParserCreate_MM(knownEncoding, &memory, nullptr);
    }
    if (!parser && !scanner) {
        if (within) return XML_ERROR_NO_MEMORY;
        doc.error = XML_ERROR_NO_MEMORY;
        doc.errorText = "out of memory";
        return doc.error;
    }
    void *outerReading = doc.reading;
    const TokenBound *outerBound = doc.readingBound;
    // What reading the element again changes, put back after: the document's state, and the
    // element's count of its children, which its outer reading has yet to see.
    struct Outer {
        XMLError error;
        int errorLine;
        bool utf16, hadChild;
        unsigned elements;
    } outer = { doc.error, doc.errorLine, doc.utf16, within && within->hadChild, within ? within->elements : 0 };
    doc.reading = scanner ? static_cast<void *>(scanner) : static_cast<void *>(parser);
    doc.readingOwn = scanner != nullptr;
    doc.readingBound = &bound;
    if (parser) {
    // A salt Expat cannot guess, against crafted documents that collide its hash tables.
    uint8_t salt[16];
    hashSalt(salt);
    XML_SetHashSalt16Bytes(parser, salt);
    XML_SetUserData(parser, this);
    XML_SetElementHandler(parser, onStart, onEnd);
    XML_SetCdataSectionHandler(parser, onCdataStart, onCdataEnd);
    XML_SetCommentHandler(parser, onComment);
    XML_SetProcessingInstructionHandler(parser, onProcessingInstruction);
    XML_SetUnknownEncodingHandler(parser, unknownEncoding, nullptr);
    // As if every document had an external DTD, unread: entities it would declare (XHTML's
    // &nbsp;) are passed through as written rather than stopping the parse.
    XML_UseForeignDTD(parser, XML_TRUE);
    XML_SetParamEntityParsing(parser, XML_PARAM_ENTITY_PARSING_NEVER);
    if (doc.processEntities) {
        XML_SetCharacterDataHandler(parser, onCharacters);
        XML_SetSkippedEntityHandler(parser, onSkippedEntity);
    } else {
        XML_SetDefaultHandler(parser, onDefault);
    }
    if (!within)
        XML_SetXmlDeclHandler(parser, [](void *r, const XML_Char *, const XML_Char *encoding, int) {
            guard(r, [&] {
                if (encoding) static_cast<Reader *>(r)->doc.encoding = encoding;
            });
        });
    XML_SetReparseDeferralEnabled(parser, XML_FALSE);
    }
    if (within) {
        current = within;
        levels.push_back({ within, true, false, false, false, false });
    } else if (visitor) {
        doc.streaming = true;
        levels.push_back({ &doc, visitor->VisitEnter(doc), true, false, false, false });
    }

    // Expat keeps what it has not parsed yet beside each piece, so its buffer grows to about
    // twice the piece: 16 KB for 8 KB pieces, too much without PSRAM. What it has not parsed
    // is at most a token, which the bound holds to TokenBound::TOKEN_MOST; and, as no token
    // is long, Expat is not to put off parsing one until more has come (reparse deferral,
    // which lets its buffer grow past that to save parsing a long token again).
    static constexpr size_t PIECE = BOARD_PSRAM ? 8192 : 2048;
    // The document is read RAW bytes at a time into a buffer of its own, which is filtered
    // into Expat's (raw, below). Without PSRAM it is small, as each reading has one and
    // readings nest (an inline box read again within a chapter's): at 2 KB, Peace Talks' box
    // at page 237 was left out for want of the memory.
    static constexpr size_t RAW_MOST = BOARD_PSRAM ? PIECE : 512;
    size_t RAW = RAW_MOST;
#ifdef DIPTYX_SIMULATOR
    // In the simulator, another size from $DUODECIMO_XML_RAW (no more than RAW_MOST), so a
    // test can check that nothing drawn depends on where a document's pieces end.
    if (const char *e = getenv("DUODECIMO_XML_RAW"))
        if (long n = strtol(e, nullptr, 10); n > 0 && (size_t)n < RAW_MOST) RAW = (size_t)n;
#endif
    // Read again from an element's start tag, the bound begins at that element's depth (its
    // ancestors'), as the document's reading had it.
    if (within) {
        unsigned ancestors = 0;
        for (const XMLNode *n = within->Parent(); n && n->ToElement(); n = n->Parent()) ancestors++;
        bound.setDepth(ancestors);
    }
    // Each piece is read into a buffer of its own and filtered into Expat's, in parts where
    // the bound stops early (where it has noted many places, which Expat is to ask for while
    // it still has them); the raw piece cannot wait in Expat's buffer, which may move.
    struct Raw {
        char *bytes;
        explicit Raw(size_t size) : bytes(static_cast<char *>(memoryXmlAllocate(size))) {}
        ~Raw() { memoryFree(bytes); }
    } raw(RAW), filtered(scanner ? RAW + TokenBound::SLACK : 0);
    if (!raw.bytes || (scanner && !filtered.bytes)) {
        doc.error = XML_ERROR_NO_MEMORY;
        doc.errorText = "out of memory";
    }
    bool any = false, utf16 = false;
    while (raw.bytes && (!scanner || filtered.bytes)) {
        long n = source(context, raw.bytes, RAW);
        if (!any && n >= 2) {
            const unsigned char *b = reinterpret_cast<unsigned char *>(raw.bytes);
            utf16 = (b[0] == 0xFE && b[1] == 0xFF) || (b[0] == 0xFF && b[1] == 0xFE);
            doc.utf16 = utf16;
        }
        if (n < 0) {
            doc.error = XML_ERROR_PARSING;
            doc.errorText = "the document could not be read";
            break;
        }
        any |= n > 0;
        if (!any && n == 0) {
            doc.error = XML_ERROR_EMPTY_DOCUMENT;
            doc.errorText = "empty document";
            break;
        }
        // UTF-16 passes unbounded: its places are not bytes the bound could count, and no
        // reading can begin in it again (CanReadAgain). A part the bound leaves nothing of
        // (inside a long comment) is passed as nothing, the document not yet ended.
        bool stop = false;
        size_t at = 0;
        do {
            char *buffer = scanner ? filtered.bytes : static_cast<char *>(XML_GetBuffer(parser, RAW + TokenBound::SLACK));
            if (!buffer) {
                doc.error = XML_ERROR_NO_MEMORY;
                doc.errorText = "out of memory";
                stop = true;
                break;
            }
            size_t passed = 0, used = (size_t)n - at;
            if (!utf16) passed = bound.filter(buffer, raw.bytes + at, (size_t)n - at, used);
            else memcpy(buffer, raw.bytes + at, passed = used);
            at += used;
            if (scanner) {
                Scanner::Status status = scanner->parse(buffer, passed, n == 0 && at >= (size_t)n);
                if (status != Scanner::OK) {
                    stop = true;
                    if (done || failure || status == Scanner::STOPPED) break;
                    doc.error = XML_ERROR_PARSING;
                    doc.errorText = scanner->errorString();
                    doc.errorLine = (int)scanner->line();
                    break;
                }
            } else if (XML_ParseBuffer(parser, (int)passed, n == 0) == XML_STATUS_ERROR) {
                stop = true;
                if (done || failure) break;   // the visitor ended the walk, or a handler failed
                doc.error = XML_GetErrorCode(parser) == ::XML_ERROR_NO_MEMORY ? XML_ERROR_NO_MEMORY : XML_ERROR_PARSING;
                doc.errorText = XML_ErrorString(XML_GetErrorCode(parser));
                doc.errorLine = (int)XML_GetCurrentLineNumber64(parser);
                break;
            }
            if (done) stop = true;
        } while (!stop && at < (size_t)n);
        if (stop || n == 0) break;
    }
    if (within) {
        // The outer reading's again, with the element as it found it.
        doc.reading = outerReading;
        doc.readingBound = outerBound;
        freeParser();
        within->DeleteChildren();
        bool read = done && doc.error == outer.error;
        doc.error = outer.error;
        if (doc.error == XML_SUCCESS) doc.errorText.clear();
        doc.errorLine = outer.errorLine;
        doc.utf16 = outer.utf16;
        within->hadChild = outer.hadChild;
        within->elements = outer.elements;
        if (failure) std::rethrow_exception(failure);
        return read ? XML_SUCCESS : XML_ERROR_PARSING;
    }
    if (failure) {
        doc.reading = nullptr;
        doc.readingBound = nullptr;
        freeParser();
        doc.DeleteChildren();
        doc.streaming = false;
        doc.wholeDepth = 0;
        std::rethrow_exception(failure);
    }
    if (visitor) {
        if (!doc.Error() && !done) visitor->VisitExit(doc);
        doc.DeleteChildren();
        doc.streaming = false;
        doc.wholeDepth = 0;
    }
    doc.reading = nullptr;
    doc.readingBound = nullptr;
    freeParser();
    return doc.error;
}

namespace {
struct Memory {
    const char *data;
    size_t left;
};
long readMemory(void *context, char *buffer, size_t size)
{
    Memory *m = static_cast<Memory *>(context);
    size_t n = m->left < size ? m->left : size;
    memcpy(buffer, m->data, n);
    m->data += n;
    m->left -= n;
    return (long)n;
}
}

XMLError XMLDocument::Parse(const char *xml, size_t nBytes)
{
    Memory memory = { xml, xml ? (nBytes == SIZE_MAX ? strlen(xml) : nBytes) : 0 };
    Reader reader(*this, nullptr, nullptr);
    return reader.run(readMemory, &memory);
}

XMLError XMLDocument::Parse(Source source, void *context, bool (*prune)(const XMLElement &))
{
    Reader reader(*this, nullptr, nullptr);
    reader.prune = prune;
    return reader.run(source, context);
}

XMLError XMLDocument::ParseVisiting(Source source, void *context, XMLVisitor *visitor,
                                    bool (*whole)(const XMLElement &))
{
    Reader reader(*this, visitor, whole);
    return reader.run(source, context);
}

XMLError XMLDocument::ParseVisiting(const char *xml, size_t nBytes, XMLVisitor *visitor,
                                    bool (*whole)(const XMLElement &))
{
    Memory memory = { xml, xml ? nBytes : 0 };
    return ParseVisiting(readMemory, &memory, visitor, whole);
}

XMLError XMLDocument::ReadAgain(XMLElement &element, Source source, void *context, XMLVisitor *visitor)
{
    if (!CanReadAgain()) return XML_ERROR_PARSING;
    Reader reader(*this, visitor, nullptr);
    reader.within = &element;
    return reader.run(source, context);
}

}
