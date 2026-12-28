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

#include "compiledChapter.h"
#include "board.h"
#include "Epub.h"
#include "allocation.h"
#include "byteSource.h"
#include "chapterSheet.h"
#include "device.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "frame.h"
#include "imageHandler.h"
#include "xmlTree.h"
#include <dirent.h>
#include <optional>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static const char *TAG = "compiled";
static const char ROOT[] = "/sdcard/book_data/compiled";
static const char STYLES_MAGIC[8] = {'D', 'X', 'S', 'T', 'Y', ' ', '1', '\n'};
static constexpr uint32_t STYLES_HEADER = 16;
// An attribute value longer than this is left out (a picture inline as a data: URL, which the
// layout does not show): what the layout reads of attributes is short.
static constexpr size_t ATTRIBUTE_MOST = 2048;
// The attributes the layout reads (htmlParser.cpp, tocAnchors); the cascade's (class, style,
// role) are done with once the chapter is compiled.
static const char *const KEPT_ATTRIBUTES[] = {"id", "src", "href", "xlink:href", "lang", "xml:lang", "dir",
                                              "hidden", "rel", "start", "value", "epub:type"};

namespace Compiled {

// Without PSRAM on unless DUODECIMO_COMPILED is 0; with PSRAM off unless it is set and not 0.
static bool on = getenv("DUODECIMO_COMPILED") ? atoi(getenv("DUODECIMO_COMPILED")) != 0 : !BOARD_PSRAM;

bool enabled() { return on; }
void enable(bool value) { on = value; }

static uint32_t fnv(const std::string &s, uint32_t h = 2166136261u)
{
    for (unsigned char c : s) h = (h ^ c) * 16777619u;
    return h;
}

std::string folder(const std::string &bookPath)
{
    char name[sizeof ROOT + 16];
    snprintf(name, sizeof name, "%s/%08lx", ROOT, (unsigned long)fnv(bookPath));
    return name;
}

std::string chapterFile(const std::string &bookPath, const std::string &path, const char *extension)
{
    char name[24];
    snprintf(name, sizeof name, "/%08lx.%s", (unsigned long)fnv(path), extension);
    return folder(bookPath) + name;
}

std::string pictureFile(const std::string &bookPath, const std::string &imagePath, bool alpha)
{
    return chapterFile(bookPath, imagePath, alpha ? "alp" : "pic");
}

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static uint32_t get32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

// The book whose folder ready() last checked.
static std::string checked;
// Whether that book's cover has its master, made before its first chapter is compiled: a
// cover is drawn outside any chapter (the standby screen) as well as in one.
static bool coverChecked = false;

// The chapters of that book whose compiling failed with its view closed, read from the book
// instead (their paths' hashes; a fixed few, the oldest forgotten first).
static constexpr int REFUSED = 16;
static uint32_t refusals[REFUSED];
static int refusalCount = 0;

bool refused(const std::string &path)
{
    uint32_t h = fnv(path);
    for (int i = 0; i < std::min(refusalCount, REFUSED); i++)
        if (refusals[i] == h) return true;
    return false;
}

void refuse(const std::string &path)
{
    if (refused(path)) return;
    refusals[refusalCount++ % REFUSED] = fnv(path);
}

void endMode() { std::string().swap(checked); }

void forget()
{
    if (checked.empty()) return;
    ESP_LOGI(TAG, "%s: its compiled chapters forgotten", checked.c_str());
    remove((folder(checked) + "/book.id").c_str());
    checked.clear();
}

// The book's folder made, and emptied if what it holds was compiled from another file of the
// book or by another version of the compiler. Checked once for each book while it is open.
static bool ready(const std::string &bookPath)
{
    if (checked == bookPath) return true;
    refusalCount = 0;   // another book's
    coverChecked = false;
    struct stat st;
    if (stat(bookPath.c_str(), &st) != 0) return false;
    std::string dir = folder(bookPath);
    char id[64];
    snprintf(id, sizeof id, "DXCMP %d %lu %lu\n", VERSION, (unsigned long)st.st_size, (unsigned long)st.st_mtime);
    std::string want = std::string(id) + bookPath + "\n";
    std::string idPath = dir + "/book.id";
    bool same = false;
    if (FILE *f = fopen(idPath.c_str(), "rb")) {
        char buffer[600];
        size_t n = fread(buffer, 1, sizeof buffer, f);
        Memory::released(f, fclose);
        same = n == want.size() && memcmp(buffer, want.data(), n) == 0;
    }
    if (!same) {
        ESP_LOGI(TAG, "%s: compiled again (%s)", bookPath.c_str(), id);
        mkdir("/sdcard/book_data", 0777);
        mkdir(ROOT, 0777);
        mkdir(dir.c_str(), 0777);
        // Each file removed with the folder read afresh, as removing while it is read can
        // find the same entries again; a file that will not go ends it.
        for (bool removed = true; removed;) {
            removed = false;
            DIR *d = opendir(dir.c_str());
            if (!d) break;
            std::string name;
            while (struct dirent *e = readdir(d))
                if (e->d_name[0] != '.') {
                    name = dir + "/" + e->d_name;
                    break;
                }
            closedir(d);
            if (!name.empty()) removed = remove(name.c_str()) == 0;
        }
        FILE *f = fopen(idPath.c_str(), "wb");
        if (!f) return false;
        bool ok = fwrite(want.data(), 1, want.size(), f) == want.size();
        Memory::released(f, fclose);
        if (!ok) return false;
    }
    checked = bookPath;
    return true;
}

namespace {

// Writes a chapter again as it is read: its elements with the attributes kept and their
// declarations' places, its text as written, comments as empty ones and processing
// instructions as one of no meaning, so its text nodes are where they were.
struct Compiler : xml::XMLVisitor {
    ChapterSheet sheet;
    FILE *out = nullptr, *styles = nullptr;
    uint32_t stylesEnd = STYLES_HEADER;
    bool ok = true;
    bool inCdata = false;
    // What is written, in pieces of a few KB: fixed, made with the compiler, as a string
    // growing to 5 KB partway through a chapter was refused on the X3's crowded heap. A block
    // of its own, as inside the compiler it made a block larger than a pool's page.
    static constexpr size_t BUFFER = 4096;
    std::unique_ptr<char[]> buffer{new char[BUFFER]};
    size_t buffered = 0;
    std::string set;          // a set of declarations as the table holds it
    // Sets written, by their hash: a set found again is given the same place. Fixed in
    // size; past it, a set is written again.
    struct Slot {
        uint32_t hash = 0, at = 0;
    };
    static constexpr uint32_t SLOTS = 512;
    Slot slots[SLOTS];
    std::string check;
    bool abandonOnInput = false, abandoned = false;
    // Elements entered so far; resuming, those before skipUntil were written by a compiling
    // before, which gave way to a press there, and nothing is written until it is reached.
    uint32_t entered = 0, skipUntil = 0;
    bool skipping = false;
    // The chapter's pictures, each path written once to the list (CHAPTER.pix.part) as its
    // element is written, a shape's (alpha) marked by a tab before it; a compile that gave way
    // left the list of the elements it wrote, which a resumed one adds to. Paths are told
    // apart by their hashes in a fixed table; past it (or once resumed), a path may be written
    // again, which does no harm.
    EpubParser *epub;
    std::string path;
    FILE *pictures = nullptr;
    uint32_t pictureHashes[256] = {};

    Compiler(EpubParser *epub, const std::string &path) : sheet(epub, path, false), epub(epub), path(path) {}

    static bool endsWith(const std::string &s, const char *end)
    {
        size_t n = strlen(end);
        return s.size() >= n && s.compare(s.size() - n, n, end) == 0;
    }
    // The pictures the layout draws, found as it finds them (HtmlParser::VisitEnter): an
    // <img>'s PNG or JPEG, and an SVG <image>'s JPEG.
    void notePicture(const xml::XMLElement &element, const char *name)
    {
        bool img = strcmp(name, "img") == 0;
        if (!pictures || (!img && strcmp(name, "image") != 0)) return;
        const char *src = element.Attribute(img ? "src" : "xlink:href");
        if (!src) return;
        std::string relative = attributePath(src);
        if (!(endsWith(relative, ".jpg") || endsWith(relative, ".jpeg") || (img && endsWith(relative, ".png")))) return;
        list(resolve_relative_path(path, relative, epub->get_base_path()), false);
    }
    // A shape-outside's picture, resolved as HtmlParser::resolveShapeUrl resolves it: only a
    // PNG's alpha is read for its shape (ContentParser::pictureShape).
    void noteShape(const StyleMap &declarations)
    {
        for (const char *property : {"shape-outside", "-webkit-shape-outside"}) {
            auto found = declarations.find(property);
            if (found == declarations.end()) continue;
            const std::string &value = found->second;
            size_t url = value.find("url(");
            size_t end = url == std::string::npos ? url : value.find(')', url);
            if (end == std::string::npos) continue;
            std::string picture = value.substr(url + 4, end - url - 4);
            // Marked by the style sheet as within the book already; else relative to the chapter.
            if (!picture.empty() && picture[0] == '\x1f') picture = normalise_path(picture.substr(1));
            else {
                picture = trim(picture);
                if (picture.size() >= 2 && (picture[0] == '"' || picture[0] == '\'') && picture.back() == picture[0])
                    picture = picture.substr(1, picture.size() - 2);
                picture = resolve_relative_path(path, picture, epub->get_base_path());
            }
            if (picture.size() >= 4 && strcasecmp(picture.c_str() + picture.size() - 4, ".png") == 0) list(picture, true);
        }
    }
    void list(const std::string &picture, bool alpha)
    {
        if (!pictures || picture.empty()) return;
        uint32_t hash = fnv(picture, alpha ? 0x9e3779b9u : 2166136261u) | 1;
        for (uint32_t i = 0, s = hash % 256; i < 8; i++, s = (s + 1) % 256) {
            if (pictureHashes[s] == hash) return;
            if (pictureHashes[s] == 0) {
                pictureHashes[s] = hash;
                break;
            }
        }
        if ((alpha && fputc('\t', pictures) == EOF) || fwrite(picture.data(), 1, picture.size(), pictures) != picture.size() ||
            fputc('\n', pictures) == EOF)
            ok = false;
    }

    void write(const char *s, size_t n)
    {
        while (n > 0) {
            size_t part = std::min(n, BUFFER - buffered);
            memcpy(buffer.get() + buffered, s, part);
            buffered += part;
            s += part;
            n -= part;
            if (buffered == BUFFER) flush();
        }
    }
    void write(const std::string &s) { write(s.data(), s.size()); }
    void write(const char *s) { write(s, strlen(s)); }
    void flush()
    {
        if (ok && buffered > 0 && fwrite(buffer.get(), 1, buffered, out) != buffered) ok = false;
        buffered = 0;
    }
    void endCdata()
    {
        if (inCdata) write("]]>");
        inCdata = false;
    }
    // An attribute's value, as XML writes it within double quotes.
    void writeValue(const char *v)
    {
        for (; *v; v++) {
            switch (*v) {
            case '&': write("&amp;"); break;
            case '<': write("&lt;"); break;
            case '"': write("&quot;"); break;
            case '\t': write("&#9;"); break;
            case '\n': write("&#10;"); break;
            case '\r': write("&#13;"); break;
            default: write(v, 1);
            }
        }
    }
    // The place of a set of declarations in the table, written there if it is new; 0 for none.
    uint32_t place(const StyleMap &declarations)
    {
        if (declarations.empty()) return 0;
        set.clear();
        for (const auto &d : declarations) {
            set.append(d.first.data(), d.first.size()).push_back(0);
            set.append(d.second).push_back(0);
        }
        set.push_back(0);
        uint32_t hash = fnv(set) | 1;   // never 0, which marks an empty slot
        for (uint32_t i = 0, s = hash % SLOTS; i < 8; i++, s = (s + 1) % SLOTS) {
            if (slots[s].hash == 0) {
                uint32_t at = append();
                slots[s] = {hash, at};
                return at;
            }
            if (slots[s].hash == hash && same(slots[s].at)) return slots[s].at;
        }
        return append();
    }
    uint32_t append()
    {
        uint32_t at = stylesEnd;
        if (fseek(styles, at, SEEK_SET) != 0 || fwrite(set.data(), 1, set.size(), styles) != set.size()) ok = false;
        stylesEnd += (uint32_t)set.size();
        return at;
    }
    bool same(uint32_t at)
    {
        check.resize(set.size());
        return fseek(styles, at, SEEK_SET) == 0 && fread(&check[0], 1, check.size(), styles) == check.size() && check == set;
    }

    bool VisitEnter(const xml::XMLElement &element, const xml::XMLAttribute *) override
    {
        // Compiling ahead gives way to a press at once, going on from here later; for tests,
        // DUODECIMO_COMPILE_YIELD=N gives way after each N elements written, as if pressed.
        static const uint32_t yieldEvery = getenv("DUODECIMO_COMPILE_YIELD") ? (uint32_t)atoi(getenv("DUODECIMO_COMPILE_YIELD")) : 0;
        bool yield = yieldEvery && entered > skipUntil && entered - skipUntil >= yieldEvery;
        if (abandonOnInput && (yield || Device::getInstance().inputPending() || Device::getInstance().consoleAsked)) {
            if (!skipping) endCdata();
            abandoned = true;
            return false;
        }
        const char *name = element.Name();
        bool style = strcasecmp(name, "style") == 0, link = strcasecmp(name, "link") == 0;
        // The sheet is built again as the chapter is read again, written or not: a style
        // element's text read again from the book where it is not held (ChapterSheet::readStyleAt).
        if (style && !sheet.readStyleAt(element, [&] {
                std::unique_ptr<ByteSource> source = epub->openItem(path);
                if (source && !source->seek((size_t)element.StartOffset())) source.reset();
                return source;
            }))
            sheet.readStyle(element);
        else if (link) sheet.readLink(element);
        skipping = entered++ < skipUntil;
        if (skipping) return !style;
        notePicture(element, name);
        endCdata();
        if (element.hasPrecedingWhitespace) write(" ");
        write("<");
        write(name);
        for (const xml::XMLAttribute *a = element.FirstAttribute(); a; a = a->Next()) {
            bool kept = false;
            for (const char *k : KEPT_ATTRIBUTES) kept = kept || strcmp(a->Name(), k) == 0;
            // A link's sheet is read here, not by the layout.
            if (link && strcmp(a->Name(), "href") == 0) kept = false;
            if (!kept || strlen(a->Value()) > ATTRIBUTE_MOST) continue;
            write(" ");
            write(a->Name());
            write("=\"");
            writeValue(a->Value());
            write("\"");
        }
        char number[16];
        // The cascade's answers are its memo's, and what is written with them allocates: the
        // caches are held (Memory::Busy) while they are used, as an allocation failing meanwhile
        // would have them give way and free the very declarations being written (the X3
        // asserted in a freed StyleMap's shared pointer).
        uint32_t styleAt, letterAt;
        {
            const StyleMap &declarations = sheet.sheet.computed(element);
            Memory::Busy holding;
            noteShape(declarations);
            styleAt = place(declarations);
        }
        {
            const StyleMap &declarations = sheet.sheet.firstLetter(element);
            Memory::Busy holding;
            letterAt = place(declarations);
        }
        if (styleAt) {
            snprintf(number, sizeof number, "%lu", (unsigned long)styleAt);
            write(" diptyx-style=\"");
            write(number);
            write("\"");
        }
        if (letterAt) {
            snprintf(number, sizeof number, "%lu", (unsigned long)letterAt);
            write(" diptyx-letter=\"");
            write(number);
            write("\"");
        }
        write(">");
        // A style sheet's text is read here, not by the layout, which skips the element.
        return !style;
    }
    bool VisitExit(const xml::XMLElement &element) override
    {
        if (skipping) return !abandoned;
        endCdata();
        write("</");
        write(element.Name());
        write(">");
        return ok && !abandoned;
    }
    bool Visit(const xml::XMLText &text) override
    {
        if (skipping) return !abandoned;
        // Pieces of one long CDATA section (xmlTree's TEXT_PIECE) are written as one again.
        if (text.CData()) {
            if (!inCdata) write("<![CDATA[");
            inCdata = true;
            write(text.Value());
            return ok && !abandoned;
        }
        endCdata();
        write(text.Value());
        return ok && !abandoned;
    }
    bool Visit(const xml::XMLComment &) override
    {
        if (skipping) return !abandoned;
        endCdata();
        write("<!---->");
        return ok && !abandoned;
    }
    void Instruction() override
    {
        if (skipping) return;
        endCdata();
        write("<?diptyx-break?>");
    }
};

// The chapter's original, inflated: read for the compiler.
long readSource(void *context, char *buffer, size_t size)
{
    ByteSource *source = static_cast<ByteSource *>(context);
    if (source->tell() >= source->size()) return 0;
    size_t n = source->read(reinterpret_cast<uint8_t *>(buffer), size);
    return n ? (long)n : -1;
}

Outcome compile(EpubParser &epub, const std::string &path, const std::string &xhtml, const std::string &table,
                bool abandonOnInput = false)
{
    int64_t from = esp_timer_get_time();
    std::unique_ptr<ByteSource> source = epub.openItem(path);
    if (!source) return FAILED;
    size_t bytes = source->size();
    ESP_LOGI(TAG, "%s: compiling, %u bytes%s", path.c_str(), (unsigned)bytes, abandonOnInput ? ", ahead" : "");
    std::string xhtmlPart = xhtml + ".part", tablePart = table + ".part", checkpoint = xhtml + ".ckpt";
    std::string picturesPart = chapterFile(epub.get_path(), path, "pix") + ".part";
    // Its parse in an arena of its own, given back at the end (allocation.h).
    Memory::Arena work("compile");
    StyleSheet::LentBlocks lent(24 * 1024);
    std::unique_ptr<Compiler> compiler(new Compiler(&epub, path));
    compiler->abandonOnInput = abandonOnInput;
    // Where a compiling that gave way to a press left off: the elements it had written, and
    // the bytes of each file then, which are kept, the rest written after them. Giving way, it
    // wrote nothing past them, so files of other lengths are not its, and are begun again.
    uint8_t mark[24] = {};
    uint32_t keptXhtml = 0;
    if (FILE *f = fopen(checkpoint.c_str(), "rb")) {
        bool whole = fread(mark, 1, sizeof mark, f) == sizeof mark;
        Memory::released(f, fclose);
        if (whole && memcmp(mark, "DXCKP 1\n", 8) == 0 && get32(mark + 8) == (uint32_t)VERSION) {
            compiler->out = fopen(xhtmlPart.c_str(), "r+b");
            compiler->styles = fopen(tablePart.c_str(), "r+b");
            keptXhtml = get32(mark + 16);
            compiler->stylesEnd = get32(mark + 20);
            struct stat x, t;
            if (compiler->out && compiler->styles && stat(xhtmlPart.c_str(), &x) == 0 && stat(tablePart.c_str(), &t) == 0 &&
                (uint32_t)x.st_size == keptXhtml && (uint32_t)t.st_size == compiler->stylesEnd &&
                fseek(compiler->out, keptXhtml, SEEK_SET) == 0) {
                compiler->skipUntil = get32(mark + 12);
                compiler->skipping = true;
                ESP_LOGI(TAG, "%s: resumed at element %u", path.c_str(), (unsigned)compiler->skipUntil);
            } else {
                if (compiler->out) Memory::released(compiler->out, fclose);
                if (compiler->styles) Memory::released(compiler->styles, fclose);
                compiler->stylesEnd = STYLES_HEADER;
                keptXhtml = 0;
            }
        }
        remove(checkpoint.c_str());
    }
    bool resumed = compiler->skipUntil > 0;
    if (!resumed) {
        compiler->out = fopen(xhtmlPart.c_str(), "wb");
        compiler->styles = fopen(tablePart.c_str(), "w+b");
    }
    // Added to when resumed, as it lists the pictures of the elements written before.
    compiler->pictures = fopen(picturesPart.c_str(), resumed ? "ab" : "wb");
    auto closeFiles = [&] {
        if (compiler->out) Memory::released(compiler->out, fclose);
        if (compiler->styles) Memory::released(compiler->styles, fclose);
        if (compiler->pictures) Memory::released(compiler->pictures, fclose);
        compiler->out = compiler->styles = compiler->pictures = nullptr;
    };
    auto discard = [&] {
        closeFiles();
        remove(xhtmlPart.c_str());
        remove(tablePart.c_str());
        remove(picturesPart.c_str());
        remove(checkpoint.c_str());
    };
    auto unwind = Memory::onUnwind(discard);
    if (!compiler->out || !compiler->styles || !compiler->pictures) {
        discard();
        return FAILED;
    }
    uint8_t header[STYLES_HEADER] = {};
    if (!resumed) {
        memcpy(header, STYLES_MAGIC, sizeof STYLES_MAGIC);
        header[0] = 0;   // the magic written once the table is whole
        if (fwrite(header, 1, sizeof header, compiler->styles) != sizeof header) compiler->ok = false;
        compiler->write("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
    }
    xml::XMLDocument doc(false, xml::PEDANTIC_WHITESPACE);
    uint32_t failuresBefore = Memory::failures();
    // A style element's text is held whole only with PSRAM; else it is read again from the book
    // as the sheet asks for it, so a long one is never held (ChapterSheet::readStyleAt).
    xml::XMLError result = doc.ParseVisiting(readSource, source.get(), compiler.get(),
                                             [](const xml::XMLElement &e) { return BOARD_PSRAM && strcasecmp(e.Name(), "style") == 0; });
    compiler->endCdata();
    compiler->flush();
    // An allocation that failed during the parse (Expat's, or a step that gave up on what
    // it could not hold) may have left something out, and a copy missing it would be kept as
    // the chapter for good: nothing is kept, and the chapter is read from the book until a
    // later compile has the memory.
    if (Memory::failures() != failuresBefore || result == xml::XML_ERROR_NO_MEMORY) {
        ESP_LOGW(TAG, "%s: not compiled (memory ran out); read from the book", path.c_str());
        discard();
        return FAILED;
    }
    if (compiler->abandoned) {
        // Kept to go on from, given way to before any element past those written before.
        uint32_t written = std::max(compiler->entered, compiler->skipUntil);
        long at = compiler->entered > compiler->skipUntil ? ftell(compiler->out) : (long)keptXhtml;
        // Closed, so FatFS records their lengths, before the checkpoint names them.
        bool kept = compiler->ok && at > 0 && fflush(compiler->out) == 0 && fflush(compiler->styles) == 0;
        closeFiles();
        if (kept && written > 0) {
            memcpy(mark, "DXCKP 1\n", 8);
            put32(mark + 8, (uint32_t)VERSION);
            put32(mark + 12, written);
            put32(mark + 16, (uint32_t)at);
            put32(mark + 20, compiler->stylesEnd);
            FILE *f = fopen(checkpoint.c_str(), "wb");
            kept = f && fwrite(mark, 1, sizeof mark, f) == sizeof mark;
            if (f) kept = fclose(f) == 0 && kept;
        }
        if (!kept) discard();
        else ESP_LOGI(TAG, "%s: gave way at element %u, %lld ms", path.c_str(), (unsigned)written,
                      (long long)((esp_timer_get_time() - from) / 1000));
        // Given way, with what was written kept to go on from, or begun again later.
        return kept || compiler->ok ? GAVE_WAY : FAILED;
    }
    // A malformed chapter is laid out up to its error, as the original is: the compiled copy
    // ends there too, its open elements closed by the parse's end.
    if (result != xml::XML_SUCCESS) ESP_LOGW(TAG, "%s: malformed (%s); compiled up to its error", path.c_str(), doc.ErrorStr());
    // The book's faces, after the sets.
    const StyleSheet::FontFaces &faces = compiler->sheet.sheet.fontFaces();
    uint32_t facesAt = compiler->stylesEnd;
    bool ok = compiler->ok && fseek(compiler->styles, facesAt, SEEK_SET) == 0;
    for (const StyleSheet::FontFace &face : faces) {
        uint8_t numbers[5] = {(uint8_t)face.weightLow, (uint8_t)(face.weightLow >> 8), (uint8_t)face.weightHigh,
                              (uint8_t)(face.weightHigh >> 8), (uint8_t)face.italic};
        ok = ok && fwrite(face.family.c_str(), 1, face.family.size() + 1, compiler->styles) == face.family.size() + 1 &&
             fwrite(face.url.c_str(), 1, face.url.size() + 1, compiler->styles) == face.url.size() + 1 &&
             fwrite(face.base.c_str(), 1, face.base.size() + 1, compiler->styles) == face.base.size() + 1 &&
             fwrite(numbers, 1, sizeof numbers, compiler->styles) == sizeof numbers;
    }
    memcpy(header, STYLES_MAGIC, sizeof STYLES_MAGIC);
    put32(header + 8, (uint32_t)faces.size());
    put32(header + 12, facesAt);
    ok = ok && fseek(compiler->styles, 0, SEEK_SET) == 0 && fwrite(header, 1, sizeof header, compiler->styles) == sizeof header;
    ok = Memory::released(compiler->pictures, fclose) == 0 && ok;
    closeFiles();
    if (!ok || rename(xhtmlPart.c_str(), xhtml.c_str()) != 0 || rename(tablePart.c_str(), table.c_str()) != 0) {
        ESP_LOGW(TAG, "%s: not compiled (%s); read from the book", path.c_str(), strerror(errno));
        discard();
        remove(xhtml.c_str());
        return FAILED;
    }
    ESP_LOGI(TAG, "%s compiled in %lld ms (%u bytes)", path.c_str(), (long long)((esp_timer_get_time() - from) / 1000),
             (unsigned)bytes);
    return COMPILED;
}

bool pressed()
{
    return Device::getInstance().inputPending() || Device::getInstance().consoleAsked;
}

// A picture's master made into the file master. A picture that cannot be decoded is given
// a master that draws nothing, as it drew nothing before; one that runs out of memory is
// given none, and is decoded where it is drawn, as before compiling.
Image::Mastered makeMaster(EpubParser &epub, const std::string &picture, bool alpha, const std::string &master,
                           bool abandonOnInput)
{
    // Its decoding in pages of its own, given back once it is made; and, compiling a chapter
    // to be laid out next (not ahead, under a page shown, whose frame a menu is drawn over),
    // the frame lent: stb_image's state (21 KB for What If?'s cover) and the inflaters'
    // windows take from it, which the heap alone, broken up, could not give (frame.h; on the
    // X3 alone). The layout after draws the page anew.
    std::optional<FrameLoan> loan;
    if (!abandonOnInput) loan.emplace();
    Memory::Arena work("picture");
    Image image(picture, epub.get_path());
    image.zip = epub.zipFile();
    image.alphaOnly = alpha;
    try {
        return image.writeMaster(master, abandonOnInput);
    } catch (const std::bad_alloc &) {
        Memory::report(picture.c_str(), "out of memory making its master; decoded where it is drawn");
        return Image::Mastered::NO_MEMORY;
    }
}

// The masters of the chapter's pictures made, each that is not there yet, in the list the
// compile wrote, which is renamed once all are. Giving way to a press between pictures,
// those made are kept. Failing to write one fails the chapter.
Outcome convertPictures(EpubParser &epub, const std::string &path, bool abandonOnInput)
{
    const std::string &book = epub.get_path();
    std::string list = chapterFile(book, path, "pix"), pending = list + ".part";
    FILE *f = fopen(pending.c_str(), "rb");
    if (!f) return FAILED;
    auto closeList = Memory::onUnwind([&] { if (f) fclose(f); });
    int64_t from = esp_timer_get_time();
    int made = 0;
    std::string picture;
    for (int c; (c = fgetc(f)) != EOF || !picture.empty();) {
        if (c != '\n' && c != EOF) {
            picture.push_back((char)c);
            continue;
        }
        if (picture.empty()) continue;
        bool alpha = picture[0] == '\t';   // a shape's
        if (alpha) picture.erase(0, 1);
        std::string master = pictureFile(book, picture, alpha);
        struct stat st;
        if (stat(master.c_str(), &st) != 0) {
            Image::Mastered result = abandonOnInput && pressed() ? Image::Mastered::GAVE_WAY
                                                                 : makeMaster(epub, picture, alpha, master, abandonOnInput);
            if (result == Image::Mastered::GAVE_WAY) {
                Memory::released(f, fclose);
                ESP_LOGI(TAG, "%s: gave way after %d pictures, %lld ms", path.c_str(), made,
                         (long long)((esp_timer_get_time() - from) / 1000));
                return GAVE_WAY;
            }
            // Ahead, without the frame: left with the rest for the chapter's compile before it
            // is laid out, which lends it.
            if (result == Image::Mastered::NO_MEMORY && abandonOnInput) {
                Memory::released(f, fclose);
                return FAILED;
            }
            if (result == Image::Mastered::UNWRITTEN) {
                Memory::released(f, fclose);
                ESP_LOGW(TAG, "%s: a picture's master could not be written (%s)", path.c_str(), picture.c_str());
                return FAILED;
            }
            made++;
        }
        picture.clear();
        if (c == EOF) break;
    }
    Memory::released(f, fclose);
    if (rename(pending.c_str(), list.c_str()) != 0) return FAILED;
    if (made)
        ESP_LOGI(TAG, "%s: %d pictures made in %lld ms", path.c_str(), made, (long long)((esp_timer_get_time() - from) / 1000));
    return COMPILED;
}

// Which of a chapter's compiled files are there.
enum class Stage { NONE, PICTURES, DONE };
Stage stage(const std::string &book, const std::string &path)
{
    struct stat st;
    if (stat(chapterFile(book, path, "xhtml").c_str(), &st) != 0 || stat(chapterFile(book, path, "sty").c_str(), &st) != 0)
        return Stage::NONE;
    std::string list = chapterFile(book, path, "pix");
    if (stat(list.c_str(), &st) == 0) return Stage::DONE;
    if (stat((list + ".part").c_str(), &st) == 0) return Stage::PICTURES;
    return Stage::NONE;   // its list lost: compiled again
}

// Compile what is not there of the chapter: its text and styles, then its pictures.
Outcome compileStages(EpubParser &epub, const std::string &path, bool abandonOnInput)
{
    const std::string &book = epub.get_path();
    if (!coverChecked) {
        std::string cover = epub.getCoverImagePath();
        std::string master = cover.empty() ? std::string() : pictureFile(book, cover);
        struct stat st;
        if (!master.empty() && stat(master.c_str(), &st) != 0) {
            // One not written is drawn as it was before compiling.
            if (abandonOnInput && (pressed() || makeMaster(epub, cover, false, master, true) == Image::Mastered::GAVE_WAY))
                return GAVE_WAY;
            if (!abandonOnInput) makeMaster(epub, cover, false, master, false);
        }
        coverChecked = true;
    }
    Stage at = stage(book, path);
    if (at == Stage::NONE) {
        // A chapter whose list was lost is written again, and FatFS renames onto no file.
        remove(chapterFile(book, path, "xhtml").c_str());
        remove(chapterFile(book, path, "sty").c_str());
        Outcome outcome = compile(epub, path, chapterFile(book, path, "xhtml"), chapterFile(book, path, "sty"), abandonOnInput);
        if (outcome != COMPILED) return outcome;
    }
    return at == Stage::DONE ? COMPILED : convertPictures(epub, path, abandonOnInput);
}

} // namespace

bool isCompiled(EpubParser &epub, const std::string &path)
{
    if (!on || !ready(epub.get_path())) return false;
    return stage(epub.get_path(), path) == Stage::DONE;
}

Outcome compileChapter(EpubParser &epub, const std::string &path, bool abandonOnInput)
{
    if (!on || !ready(epub.get_path())) return FAILED;
    Outcome outcome = compileStages(epub, path, abandonOnInput);
    if (outcome == FAILED && !abandonOnInput) {
        ESP_LOGE(TAG, "%s: refused; read from the book", path.c_str());
        refuse(path);
    }
    return outcome;
}

std::unique_ptr<ByteSource> chapter(EpubParser &epub, const std::string &path)
{
    if (!on || !ready(epub.get_path())) return nullptr;
    std::string xhtml = chapterFile(epub.get_path(), path, "xhtml");
    if (stage(epub.get_path(), path) != Stage::DONE) {
        if (refused(path)) return nullptr;
        // Without PSRAM never under the layout asking for it: compiled with the view closed.
        if (!BOARD_PSRAM) throw Needed{path};
        // Compiled as it opens, on top of the layout asking for it: memory running out there
        // leaves the chapter read from the book, as it was before compiling, rather than
        // closing the book. What the compile wrote is removed as it unwinds.
        try {
            if (compileStages(epub, path, false) != COMPILED) return nullptr;
        } catch (const std::bad_alloc &) {
            Memory::report("compiling", "out of memory; the chapter is read from the book");
            return nullptr;
        }
    }
    FILE *file = fopen(xhtml.c_str(), "rb");
    if (!file) return nullptr;
    return std::unique_ptr<ByteSource>(new FileSource(file));
}

Styles::~Styles()
{
    close();
}

void Styles::close()
{
    if (file) Memory::released(file, fclose);
    file = nullptr;
    cache.reset();
    faces.clear();
}

bool Styles::open(const std::string &bookPath, const std::string &path)
{
    close();
    file = fopen(chapterFile(bookPath, path, "sty").c_str(), "rb");
    if (!file) return false;
    cache.reset(new Cache());
    for (Kept &k : cache->kept) k.declarations.reserve(ENTRIES);
    uint8_t header[STYLES_HEADER];
    if (!read(0, header, sizeof header) || memcmp(header, STYLES_MAGIC, sizeof STYLES_MAGIC) != 0) {
        close();
        return false;
    }
    uint32_t count = get32(header + 8), at = get32(header + 12);
    for (uint32_t i = 0; i < count; i++) {
        StyleSheet::FontFace face;
        uint8_t numbers[5];
        if (!string(at, face.family) || !string(at, face.url) || !string(at, face.base) || !read(at, numbers, sizeof numbers))
            break;
        at += sizeof numbers;
        face.weightLow = numbers[0] | numbers[1] << 8;
        face.weightHigh = numbers[2] | numbers[3] << 8;
        face.italic = numbers[4] != 0;
        StyleSheet::addFace(faces, std::move(face));
    }
    return true;
}

const StyleMap &Styles::declarations(const xml::XMLElement &element)
{
    return at(element.Attribute("diptyx-style"));
}

const StyleMap &Styles::firstLetter(const xml::XMLElement &element)
{
    return at(element.Attribute("diptyx-letter"));
}

const StyleMap &Styles::at(const char *place)
{
    uint32_t where = place ? (uint32_t)strtoul(place, nullptr, 10) : 0;
    if (!where || !file) return none;
    Kept *slot = &cache->kept[0];
    for (Kept &k : cache->kept) {
        if (k.at == where) {
            k.used = ++uses;
            return k.declarations;
        }
        if (k.used < slot->used) slot = &k;
    }
    // Kept as the cascade's memo is, apart from the layout's blocks (Memory::kept).
    Memory::Region::Use region(Memory::kept);
    slot->at = where;
    slot->used = ++uses;
    slot->declarations.clear();
    std::string name, value;
    while (string(where, name) && !name.empty() && string(where, value)) slot->declarations[name] = value;
    return slot->declarations;
}

// A string ending in a null at at, which moves past it.
bool Styles::string(uint32_t &at, std::string &out)
{
    out.clear();
    char piece[32];
    while (read(at, piece, sizeof piece)) {
        const char *stop = static_cast<const char *>(memchr(piece, 0, sizeof piece));
        size_t n = stop ? (size_t)(stop - piece) : sizeof piece;
        out.append(piece, n);
        at += (uint32_t)n + (stop ? 1 : 0);
        if (stop) return true;
        if (out.size() > 65536) return false;
    }
    return false;
}

// length bytes of the file from at, through the two blocks; false past its end.
bool Styles::read(uint32_t at, void *out, size_t length)
{
    uint8_t *to = static_cast<uint8_t *>(out);
    while (length) {
        int64_t blockAt = at / BLOCK * (int64_t)BLOCK;
        if (!cache) return false;
        Block *blocks = cache->blocks;
        Block *b = nullptr;
        for (int i = 0; i < 2; i++)
            if (blocks[i].at == blockAt) b = &blocks[i];
        if (!b) {
            b = blocks[0].used <= blocks[1].used ? &blocks[0] : &blocks[1];
            b->at = -1;
            if (!file || fseek(file, (long)blockAt, SEEK_SET) != 0) return false;
            // Past the file's end reads as nulls, which end any string or set read there.
            size_t got = fread(b->bytes, 1, BLOCK, file);
            if (got < BLOCK) memset(b->bytes + got, 0, BLOCK - got);
            b->at = blockAt;
        }
        b->used = ++uses;
        size_t offset = at - (size_t)blockAt, n = BLOCK - offset < length ? BLOCK - offset : length;
        memcpy(to, b->bytes + offset, n);
        to += n;
        at += n;
        length -= n;
    }
    return true;
}

} // namespace Compiled
