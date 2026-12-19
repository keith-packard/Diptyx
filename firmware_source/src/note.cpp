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

#include "allocation.h"
#include "note.h"
#include "device.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <algorithm>

#include "ZipFile.h"
#include "esp_log.h"
#include "esp_random.h"
#include "miniz_custom.h"
#include "renderer.h"
#include "xmlTree.h"
#include "wifi.h"

static const char *TAG = "NOTE";
static const char *CHAPTER = "OEBPS/note.xhtml";
static const char *PACKAGE = "OEBPS/content.opf";
static const char *MARKER = "diptyx:note";

static std::string isoTime(time_t t)
{
    struct tm tm;
    gmtime_r(&t, &tm);
    char text[32];
    strftime(text, sizeof text, "%Y-%m-%dT%H:%M:%SZ", &tm);
    return text;
}

static void appendUtf8(std::string &out, int c)
{
    if (c < 0x80) out += (char)c;
    else if (c < 0x800) { out += (char)(0xC0 | c >> 6); out += (char)(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { out += (char)(0xE0 | c >> 12); out += (char)(0x80 | (c >> 6 & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
    else { out += (char)(0xF0 | c >> 18); out += (char)(0x80 | (c >> 12 & 0x3F)); out += (char)(0x80 | (c >> 6 & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
}

static void appendEscaped(std::string &out, int c)
{
    if (c == '&') out += "&amp;";
    else if (c == '<') out += "&lt;";
    else if (c == '>') out += "&gt;";
    else if (c == '"') out += "&quot;";
    else appendUtf8(out, c);
}

static std::string escaped(const std::string &text)
{
    std::string out;
    for (int c : utf8ToCodePoints(text)) appendEscaped(out, c);
    return out;
}

Note Note::fresh(const NoteStyle &style)
{
    Note note;
    time_t now = time(nullptr);
    struct tm tm;
    Device::getInstance().localTime(now, tm);
    char name[64];
    strftime(name, sizeof name, "/note-%Y%m%d-%H%M%S.epub", &tm);
    note.path = std::string(FOLDER) + name;
    char id[48];
    snprintf(id, sizeof id, "urn:uuid:%08lx-%04lx-4%03lx-a%03lx-%08lx%04lx", (unsigned long)esp_random(),
             (unsigned long)(esp_random() & 0xFFFF), (unsigned long)(esp_random() & 0xFFF), (unsigned long)(esp_random() & 0xFFF),
             (unsigned long)esp_random(), (unsigned long)(esp_random() & 0xFFFF));
    note.identifier = id;
    note.created = isoTime(now);
    // A note is its owner's: the device's name (the Wi-Fi menu's), else the device
    note.author = Wifi::deviceName();
    if (note.author.empty()) note.author = "Diptyx";
    NoteParagraph first;
    first.style = style;
    note.paragraphs.push_back(first);
    return note;
}

std::vector<std::string> Note::list()
{
    std::vector<std::pair<time_t, std::string>> found;
    if (DIR *dir = opendir(FOLDER)) {
        auto unwind_dir = Memory::onUnwind([&] { if (dir) closedir(dir); });
        while (struct dirent *entry = readdir(dir)) {
            std::string name = entry->d_name;
            if (name.size() < 5 || strcasecmp(name.c_str() + name.size() - 5, ".epub") != 0) continue;
            std::string path = std::string(FOLDER) + "/" + name;
            struct stat st;
            if (stat(path.c_str(), &st) == 0) found.push_back({st.st_mtime, path});
        }
        Memory::released(dir, closedir);
    }
    std::sort(found.begin(), found.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    std::vector<std::string> paths;
    for (auto &f : found) paths.push_back(f.second);
    return paths;
}

bool Note::isNote(const std::string &path, std::string *title)
{
    ZipFile zip(path.c_str());
    size_t size = 0;
    uint8_t *opf = zip.read_file_to_memory(PACKAGE, &size);
    if (!opf) return false;
    std::string text((const char *)opf, size);
    free(opf);
    if (text.find(MARKER) == std::string::npos) return false;
    if (title) {
        xml::XMLDocument doc;
        const xml::XMLElement *metadata = doc.Parse(text.c_str(), text.size()) == xml::XML_SUCCESS && doc.RootElement()
                                                   ? doc.RootElement()->FirstChildElement("metadata") : nullptr;
        const xml::XMLElement *t = metadata ? metadata->FirstChildElement("dc:title") : nullptr;
        *title = t && t->GetText() ? t->GetText() : "Untitled note";
    }
    return true;
}

std::string noteStyleCss(const NoteStyle &s)
{
    static const char *aligns[] = {"left", "center", "right", "justify"};
    char css[200];
    snprintf(css, sizeof css, "font-size: %d.%02dem; font-weight: %s; line-height: %d.%02d; text-indent: %d.%02dem; text-align: %s",
             s.size / 100, s.size % 100, s.bold ? "bold" : "normal", s.spacing / 100, s.spacing % 100, s.indent / 100, s.indent % 100,
             aligns[s.align]);
    std::string out;
    if (!s.family.empty()) out = "font-family: '" + s.family + "'; ";
    return out + css;
}

NoteStyle NoteStyle::of(Kind kind, const std::string &family)
{
    NoteStyle s;
    s.kind = kind;
    s.family = family;
    switch (kind) {
    // Sizes as the reader's style sheet gives headings, as browsers do, so they follow the book
    // font's size; the title larger still.
    case TITLE: s.size = 250; s.bold = true; s.align = CENTER; break;
    case HEADING1: s.size = 200; s.bold = true; break;
    case HEADING2: s.size = 150; s.bold = true; break;
    case HEADING3: s.size = 117; s.bold = true; break;
    default: break;
    }
    return s;
}

const char *NoteStyle::name(Kind kind)
{
    static const char *names[] = {"Normal text", "Title", "Heading 1", "Heading 2", "Heading 3"};
    return names[kind];
}

int Note::fontIndex(const std::string &family)
{
    if (family.empty()) return 0;
    for (size_t i = 0; i < fonts.size(); i++)
        if (strcasecmp(fonts[i].c_str(), family.c_str()) == 0) return i + 1;
    fonts.push_back(family);
    return fonts.size();
}

// A decimal in hundredths: "1.5" is 150.
static int hundredths(const std::string &text)
{
    return (int)(strtof(text.c_str(), nullptr) * 100 + 0.5f);
}

static std::string trimmed(const std::string &s)
{
    size_t a = s.find_first_not_of(" \t\n\r"), b = s.find_last_not_of(" \t\n\r");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

NoteStyle noteStyleFromCss(const std::string &css, const NoteStyle &base)
{
    NoteStyle s = base;
    size_t at = 0;
    while (at < css.size()) {
        size_t end = css.find(';', at);
        if (end == std::string::npos) end = css.size();
        std::string declaration = css.substr(at, end - at);
        at = end + 1;
        size_t colon = declaration.find(':');
        if (colon == std::string::npos) continue;
        std::string property = trimmed(declaration.substr(0, colon)), value = trimmed(declaration.substr(colon + 1));
        for (char &c : property) c = tolower((unsigned char)c);
        if (property == "font-family") {
            std::string first = trimmed(value.substr(0, value.find(',')));
            if (first.size() >= 2 && (first[0] == '\'' || first[0] == '"')) first = first.substr(1, first.size() - 2);
            s.family = first;
        }
        else if (property == "font-size") {
            float n = strtof(value.c_str(), nullptr);
            // In em or percent of the book font's size; points and pixels, as older notes and
            // other editors write them, taken against 12 points and 16 pixels.
            int size = value.find('%') != std::string::npos ? (int)(n + 0.5f)
                     : value.find("em") != std::string::npos ? (int)(n * 100 + 0.5f)
                     : value.find("pt") != std::string::npos ? (int)(n * 100 / 12 + 0.5f) : (int)(n * 100 / 16 + 0.5f);
            if (size >= 25 && size <= 1000) s.size = size;
        }
        else if (property == "font-weight") {
            s.bold = value == "bold" || value == "bolder" || atoi(value.c_str()) >= 600;
        }
        else if (property == "line-height") {
            int n = hundredths(value);
            if (value.find('%') != std::string::npos) n /= 100;
            if (n >= 50 && n <= 400) s.spacing = n;
        }
        else if (property == "text-indent") {
            int n = hundredths(value);
            if (n >= 0 && n <= 1000) s.indent = n;
        }
        else if (property == "text-align") {
            if (value == "center") s.align = NoteStyle::CENTER;
            else if (value == "right" || value == "end") s.align = NoteStyle::RIGHT;
            else if (value == "justify") s.align = NoteStyle::JUSTIFY;
            else s.align = NoteStyle::LEFT;
        }
    }
    return s;
}

// The element a paragraph of each kind is written as.
static const char *elementOf(NoteStyle::Kind kind)
{
    static const char *elements[] = {"p", "p", "h1", "h2", "h3"};
    return elements[kind];
}

// A paragraph as XHTML: its element, with its style, and runs of the same formatting, those
// in another font or size within a <span> saying so, bold and italic within <b> and <i>.
static std::string paragraphXhtml(const Note &note, const NoteParagraph &p, int heading)
{
    std::string element = elementOf(p.style.kind);
    std::string out = "<" + element;
    if (p.style.kind == NoteStyle::TITLE) out += " class=\"title\"";
    if (heading >= 0) out += " id=\"h" + std::to_string(heading) + "\"";
    out += " style=\"" + noteStyleCss(p.style) + "\">";
    if (p.text.empty()) return out + "<br/></" + element + ">\n";
    size_t i = 0;
    while (i < p.text.size()) {
        uint32_t f = p.marks[i];
        size_t end = i;
        while (end < p.text.size() && p.marks[end] == f) end++;
        std::string css;
        if (CharFormat::font(f) && CharFormat::font(f) <= (int)note.fonts.size()) css += "font-family: '" + note.fonts[CharFormat::font(f) - 1] + "'; ";
        if (CharFormat::size(f)) {
            char size[24];
            snprintf(size, sizeof size, "font-size: %d.%02dem; ", CharFormat::size(f) / 100, CharFormat::size(f) % 100);
            css += size;
        }
        if (!css.empty()) out += "<span style=\"" + css.substr(0, css.size() - 2) + "\">";
        if (f & CharFormat::BOLD) out += "<b>";
        if (f & CharFormat::ITALIC) out += "<i>";
        for (size_t k = i; k < end; k++) appendEscaped(out, p.text[k]);
        if (f & CharFormat::ITALIC) out += "</i>";
        if (f & CharFormat::BOLD) out += "</b>";
        if (!css.empty()) out += "</span>";
        i = end;
    }
    return out + "</" + element + ">\n";
}

static std::string plainText(const NoteParagraph &p)
{
    std::string text;
    for (int c : p.text) appendUtf8(text, c);
    return trimmed(text);
}

std::string Note::title() const
{
    for (const NoteParagraph &p : paragraphs) {
        std::string text;
        for (size_t i = 0; i < p.text.size() && i < 60; i++) appendUtf8(text, p.text[i]);
        text = trimmed(text);
        if (!text.empty()) return text;
    }
    return "Untitled note";
}

bool Note::save() const
{
    mkdir(FOLDER, 0777);
    std::string title = escaped(this->title()), lang = escaped(language), modified = isoTime(time(nullptr));
    std::string container =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">\n"
        "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/></rootfiles>\n"
        "</container>\n";
    std::string opf =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" unique-identifier=\"id\" xml:lang=\"" + lang + "\"\n"
        "         prefix=\"diptyx: https://github.com/keith-packard/Diptyx#\">\n"
        "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">\n"
        "<dc:identifier id=\"id\">" + escaped(identifier) + "</dc:identifier>\n"
        "<dc:title>" + title + "</dc:title>\n"
        "<dc:creator>" + escaped(author.empty() ? std::string("Diptyx") : author) + "</dc:creator>\n"
        "<dc:language>" + lang + "</dc:language>\n"
        "<dc:date>" + escaped(created) + "</dc:date>\n"
        "<meta property=\"dcterms:modified\">" + modified + "</meta>\n"
        "<meta property=\"" + MARKER + "\">1</meta>\n"
        "</metadata>\n"
        "<manifest>\n"
        "<item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>\n"
        "<item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>\n"
        "<item id=\"note\" href=\"note.xhtml\" media-type=\"application/xhtml+xml\"/>\n"
        "</manifest>\n"
        "<spine toc=\"ncx\"><itemref idref=\"note\"/></spine>\n"
        "</package>\n";
    // The table of contents: the note, then its headings, each by its id.
    std::string navItems = "<li><a href=\"note.xhtml\">" + title + "</a></li>\n";
    std::string ncxPoints = "<navPoint id=\"note\" playOrder=\"1\"><navLabel><text>" + title +
                            "</text></navLabel><content src=\"note.xhtml\"/></navPoint>\n";
    int heading = 0;
    for (const NoteParagraph &p : paragraphs) {
        if (p.style.kind < NoteStyle::HEADING1) continue;
        std::string label = escaped(plainText(p)), id = "h" + std::to_string(heading++);
        if (label.empty()) continue;
        navItems += "<li><a href=\"note.xhtml#" + id + "\">" + label + "</a></li>\n";
        ncxPoints += "<navPoint id=\"" + id + "\" playOrder=\"" + std::to_string(heading + 1) + "\"><navLabel><text>" + label +
                     "</text></navLabel><content src=\"note.xhtml#" + id + "\"/></navPoint>\n";
    }
    std::string nav =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:epub=\"http://www.idpf.org/2007/ops\" xml:lang=\"" + lang + "\">\n"
        "<head><title>" + title + "</title></head>\n"
        "<body><nav epub:type=\"toc\"><ol>\n" + navItems + "</ol></nav></body>\n"
        "</html>\n";
    std::string ncx =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<ncx xmlns=\"http://www.daisy.org/z3986/2005/ncx/\" version=\"2005-1\">\n"
        "<head><meta name=\"dtb:uid\" content=\"" + escaped(identifier) + "\"/></head>\n"
        "<docTitle><text>" + title + "</text></docTitle>\n"
        "<navMap>\n" + ncxPoints + "</navMap>\n"
        "</ncx>\n";
    std::string chapter =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE html>\n"
        "<html xmlns=\"http://www.w3.org/1999/xhtml\" xml:lang=\"" + lang + "\" lang=\"" + lang + "\">\n"
        "<head><meta charset=\"utf-8\"/><title>" + title + "</title></head>\n"
        "<body>\n";
    heading = 0;
    for (const NoteParagraph &p : paragraphs)
        chapter += paragraphXhtml(*this, p, p.style.kind >= NoteStyle::HEADING1 ? heading++ : -1);
    chapter += "</body>\n</html>\n";

    std::string partial = path + ".part";
    mz_zip_archive zip;
    memset(&zip, 0, sizeof zip);
    // Opened here rather than by miniz, as ZipFile does, so the simulator's card mapping
    // sees it on Windows too.
    FILE *file = fopen(partial.c_str(), "wb");
    if (!file || !mz_zip_writer_init_cfile(&zip, file, 0)) {
        ESP_LOGE(TAG, "cannot create %s", partial.c_str());
        if (file) {
            fclose(file);
            remove(partial.c_str());
        }
        return false;
    }
    static const char mimetype[] = "application/epub+zip";
    bool ok = mz_zip_writer_add_mem(&zip, "mimetype", mimetype, sizeof mimetype - 1, MZ_NO_COMPRESSION) &&
              mz_zip_writer_add_mem(&zip, "META-INF/container.xml", container.data(), container.size(), MZ_DEFAULT_LEVEL) &&
              mz_zip_writer_add_mem(&zip, PACKAGE, opf.data(), opf.size(), MZ_DEFAULT_LEVEL) &&
              mz_zip_writer_add_mem(&zip, "OEBPS/nav.xhtml", nav.data(), nav.size(), MZ_DEFAULT_LEVEL) &&
              mz_zip_writer_add_mem(&zip, "OEBPS/toc.ncx", ncx.data(), ncx.size(), MZ_DEFAULT_LEVEL) &&
              mz_zip_writer_add_mem(&zip, CHAPTER, chapter.data(), chapter.size(), MZ_DEFAULT_LEVEL) &&
              mz_zip_writer_finalize_archive(&zip);
    ok = mz_zip_writer_end(&zip) && ok;
    ok = fclose(file) == 0 && ok;   // the last of the file reaches the card here
    if (!ok) {
        ESP_LOGE(TAG, "cannot write %s", partial.c_str());
        remove(partial.c_str());
        return false;
    }
    // FAT renames only to a name not in use: the old note goes aside until the new one
    // has its name.
    std::string old = path + ".old";
    remove(old.c_str());
    bool had = rename(path.c_str(), old.c_str()) == 0;
    if (rename(partial.c_str(), path.c_str()) != 0) {
        if (had) rename(old.c_str(), path.c_str());
        ESP_LOGE(TAG, "cannot rename %s", partial.c_str());
        return false;
    }
    remove(old.c_str());
    ESP_LOGI(TAG, "saved %s: %u paragraphs", path.c_str(), (unsigned)paragraphs.size());
    return true;
}

// The text and formatting under a node: <b> and <strong> mark bold, <i> and <em> italic, and
// a <span>'s style its font and size.
static void gatherText(Note &note, const xml::XMLNode *node, uint32_t format, NoteParagraph &p)
{
    for (const xml::XMLNode *child = node->FirstChild(); child; child = child->NextSibling()) {
        if (const xml::XMLText *text = child->ToText()) {
            for (int c : utf8ToCodePoints(std::string(text->Value()))) {
                if (c == '\n' || c == '\r' || c == '\t') c = ' ';
                p.text.push_back(c);
                p.marks.push_back(format);
            }
        }
        else if (const xml::XMLElement *element = child->ToElement()) {
            std::string name = element->Name();
            uint32_t f = format;
            if (name == "b" || name == "strong") f |= CharFormat::BOLD;
            if (name == "i" || name == "em") f |= CharFormat::ITALIC;
            if (const char *css = element->Attribute("style")) {
                NoteStyle none;
                none.size = 0;
                NoteStyle span = noteStyleFromCss(css, none);
                if (!span.family.empty()) f = CharFormat::withFont(f, note.fontIndex(span.family));
                if (span.size) f = CharFormat::withSize(f, span.size);
            }
            gatherText(note, element, f, p);
        }
    }
}

bool Note::load(const std::string &path)
{
    this->path = path;
    paragraphs.clear();
    ZipFile zip(path.c_str());
    size_t size = 0;
    uint8_t *opf = zip.read_file_to_memory(PACKAGE, &size);
    if (opf) {
        xml::XMLDocument doc;
        if (doc.Parse((const char *)opf, size) == xml::XML_SUCCESS) {
            const xml::XMLElement *metadata = doc.RootElement() ? doc.RootElement()->FirstChildElement("metadata") : nullptr;
            for (const xml::XMLElement *e = metadata ? metadata->FirstChildElement() : nullptr; e; e = e->NextSiblingElement()) {
                std::string name = e->Name();
                const char *text = e->GetText();
                if (!text) continue;
                if (name == "dc:identifier") identifier = text;
                else if (name == "dc:date") created = text;
                else if (name == "dc:creator") author = text;
                else if (name == "dc:language") language = text;
            }
        }
        free(opf);
    }
    uint8_t *xhtml = zip.read_file_to_memory(CHAPTER, &size);
    if (!xhtml) {
        ESP_LOGE(TAG, "%s has no %s", path.c_str(), CHAPTER);
        return false;
    }
    xml::XMLDocument doc;
    bool parsed = doc.Parse((const char *)xhtml, size) == xml::XML_SUCCESS;
    free(xhtml);
    const xml::XMLElement *body = parsed && doc.RootElement() ? doc.RootElement()->FirstChildElement("body") : nullptr;
    if (!body) {
        ESP_LOGE(TAG, "%s: cannot read its text", path.c_str());
        return false;
    }
    fonts.clear();
    for (const xml::XMLElement *e = body->FirstChildElement(); e; e = e->NextSiblingElement()) {
        std::string name = e->Name();
        NoteStyle::Kind kind;
        if (name == "h1") kind = NoteStyle::HEADING1;
        else if (name == "h2") kind = NoteStyle::HEADING2;
        else if (name == "h3") kind = NoteStyle::HEADING3;
        else if (name != "p") continue;
        else kind = e->Attribute("class", "title") ? NoteStyle::TITLE : NoteStyle::NORMAL;
        NoteParagraph p;
        const char *style = e->Attribute("style");
        p.style = noteStyleFromCss(style ? style : "", NoteStyle::of(kind));
        p.style.kind = kind;
        gatherText(*this, e, 0, p);
        paragraphs.push_back(p);
    }
    if (paragraphs.empty()) paragraphs.push_back(NoteParagraph());
    ESP_LOGI(TAG, "loaded %s: %u paragraphs", path.c_str(), (unsigned)paragraphs.size());
    return true;
}
