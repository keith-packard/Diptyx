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

#include "frame.h"
#include "noteEditor.h"

#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <functional>

#include "device.h"
#include "epd5in83b_V2.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "menuHandler.h"
#include "renderer.h"
#include "cJSON.h"

static const char *TAG = "NOTES";

// A page, upright: the panels hold it turned (board.h).
static const int PAGE_W = EPD_HEIGHT, PAGE_H = EPD_WIDTH;
static const int PAGE_BYTES = FRAME_BYTES;
static const int MARGIN_X = 28, MARGIN_TOP = 28, MARGIN_BOTTOM = 44;  // the bottom holds the page number
static const int TEXT_W = PAGE_W - 2 * MARGIN_X;
static const int64_t SAVE_PAUSE_US = 5 * 1000000LL;
static const int64_t REPEAT_DELAY_US = 500 * 1000LL, REPEAT_US = 60 * 1000LL;
// How long typing pauses before its drafts are finished in gray.
static const int64_t FINISH_PAUSE_US = 1000 * 1000LL;
// Character sizes, in percent of their paragraph's.
static const int SIZES[] = {50, 67, 75, 83, 100, 117, 133, 150, 175, 200, 250, 300};
static const int SPACINGS[] = {100, 110, 115, 120, 130, 150, 175, 200, 250, 300};
static const char *ALIGNS[] = {"Left", "Centered", "Right", "Justified"};

// Keys, by their usage on the keyboard page.
enum : uint16_t {
    K_B = 0x05, K_E = 0x08, K_I = 0x0C, K_J = 0x0D, K_L = 0x0F, K_M = 0x10, K_R = 0x15, K_S = 0x16, K_W = 0x1A,
    K_1 = 0x1E, K_2 = 0x1F, K_5 = 0x22, K_ENTER = 0x28, K_ESCAPE = 0x29, K_BACKSPACE = 0x2A, K_TAB = 0x2B,
    K_OPEN_BRACKET = 0x2F, K_CLOSE_BRACKET = 0x30, K_HOME = 0x4A, K_PAGE_UP = 0x4B, K_DELETE = 0x4C, K_END = 0x4D,
    K_PAGE_DOWN = 0x4E, K_RIGHT = 0x4F, K_LEFT = 0x50, K_DOWN = 0x51, K_UP = 0x52, K_KEYPAD_ENTER = 0x58,
};

// The menu's items: the paragraph's style, then closing or deleting the note.
// The menus: the three on the menu bar, then the submenus Format opens.
enum { MENU_FILE, MENU_EDIT, MENU_FORMAT, MENU_STYLE, MENU_FONT, MENU_SIZE, MENU_ALIGN, MENU_SPACING, MENU_INDENT };
static const char *const BAR[] = {"File", "Edit", "Format"};
static const char BAR_KEYS[] = {'f', 'e', 'o'};
static const char *const SUBMENU_NAMES[] = {"", "", "", "Paragraph style", "Font", "Size", "Align", "Line spacing", "Indent"};
// A group of the font picker's (FontHandler::FontGroup), when the families do not all fit in
// the Font menu: MENU_FONT_GROUP plus the group.
static const int MENU_FONT_GROUP = 100;
static const char *submenuName(int menu)
{
    if (menu >= MENU_FONT_GROUP) return FontHandler::GROUP_NAMES[menu - MENU_FONT_GROUP];
    return menu < 3 ? BAR[menu] : SUBMENU_NAMES[menu];
}

static Renderer &renderer() { return *Device::getInstance().renderer; }

// The layout counts y down the page, as it is read; the renderer counts up from its bottom.
static int up(int y) { return PAGE_H - y; }
static void fill(int x, int top, int width, int height, bool ink) { renderer().drawRectangle(x, up(top + height), width, height, ink); }

// The pixels per em of a paragraph, its size in hundredths of the book font's, which the
// reader's settings give, so notes follow them as books do.
static int pixelsFor(const NoteStyle &s) { return std::max(4, renderer().bookPixels() * s.size / 100); }

// The text style of a character: its own font and size, else its paragraph's (the reader's
// font when neither names one the card has), or a bitmap family's nearest strike; bold when
// it or its paragraph is, italic when it is.
static FontHandler::TextStyle textStyle(const Note &note, const NoteStyle &s, uint32_t format)
{
    FontHandler &fonts = renderer().fontHandler;
    FontHandler::TextStyle t;
    int percent = CharFormat::size(format) ? CharFormat::size(format) : 100;
    int index = CharFormat::font(format);
    const std::string &family = index && index <= (int)note.fonts.size() ? note.fonts[index - 1] : s.family;
    t.pixels = std::max(4, pixelsFor(s) * percent / 100);
    t.family = FontHandler::BOOK_FAMILY;
    if (!family.empty()) {
        // The family is looked up by name for every character, through every family, so the
        // last found (or not found, or built in) is remembered while the list of families is
        // the same one: a rescan builds it anew.
        static std::string lastName;
        static int lastIndex = -1;
        static const void *lastList = nullptr;
        static size_t lastCount = 0;
        if (family != lastName || fonts.families.data() != lastList || fonts.families.size() != lastCount) {
            lastName = family;
            lastIndex = fonts.findFamily(family);
            lastList = fonts.families.data();
            lastCount = fonts.families.size();
        }
        int f = lastIndex;
        if (f >= 0 && f < (int)fonts.families.size()) {
            t.family = f;
            t.pixels = fonts.families[f].nearestPixels(t.pixels);
        }
    }
    t.bold = s.bold || (format & CharFormat::BOLD);
    t.italic = format & CharFormat::ITALIC;
    return t;
}

// A character's face as drawn: its style's, or for a character that face lacks, the one the
// shared text layer falls back to, as a book's or the menus' text does (TextSetter::chooseFace):
// the reader's other fonts, then Unifont.
static FontHandler::TextStyle shownStyle(int c, const FontHandler::TextStyle &style)
{
    Renderer &r = *Device::getInstance().renderer;
    TextCharacter t;
    t.index = c;
    t.style = style;
    r.text.chooseFace(t, r.interfaceContext(style));
    return t.style;
}

NoteEditor &NoteEditor::instance()
{
    static NoteEditor editor;
    return editor;
}

NoteEditor::NoteEditor()
{
}

bool NoteEditor::open(const std::string &path)
{
    // A keyboard is mostly for notes: Bluetooth, when on, starts again if it stopped idle.
    if (Device::getInstance().deviceSettings.bluetooth && !Bluetooth::running()) Bluetooth::start();
    if (path.empty()) {
        note = Note::fresh(NoteStyle());
        unsaved = false;  // an empty note is written once something is typed in it
    }
    else {
        Note loaded;
        if (!loaded.load(path)) return false;
        note = loaded;
        unsaved = false;
    }
    for (unsigned char *&page : shown)
        if (!page) page = (unsigned char *)heap_caps_malloc(PAGE_BYTES, MALLOC_CAP_CONTENT);
    paragraph = note.paragraphs.size() - 1;
    position = note.paragraphs[paragraph].text.size();
    typing = position ? note.paragraphs[paragraph].marks[position - 1] : 0;
    goalX = -1;
    menuOpen = confirmDelete = false;
    selecting = false;
    undos.clear();
    redos.clear();
    lastEdit_ = MOVING;
    held = {};
    keyed = altArmed = false;
    if (!soft) soft = new SoftKeyboard(&renderer(), "Menu", "return");
    softShown = !Bluetooth::keyboardConnected();
    opened = true;
    dirty = true;
    shownSpread = -1;
    Device::getInstance().state = Device::State::Notes;
    ESP_LOGI(TAG, "editing %s", note.path.c_str());
    draw();
    return true;
}

void NoteEditor::save()
{
    if (!opened || !unsaved) return;
    if (note.save()) unsaved = false;
}

void NoteEditor::close()
{
    save();
    opened = false;
    menuOpen = false;
    held = {};
    Device &device = Device::getInstance();
    device.state = Device::State::Menu;
    // The press that closed it is used up: left latched, the menu shown next would take it
    // too, choosing its selected item (Notes again).
    device.clearButtonLatches();
    device.setLatchTimeOut(100000);
    device.menuHandler->closeNotes();
}

void NoteEditor::deleteNote()
{
    remove(note.path.c_str());
    ESP_LOGI(TAG, "deleted %s", note.path.c_str());
    unsaved = false;
    close();
}

int64_t NoteEditor::saveDue() const
{
    return opened && unsaved ? lastEdit + SAVE_PAUSE_US + 1000 : INT64_MAX;
}

bool NoteEditor::takeText(int character)
{
    if (!opened) return false;
    EditorInput in;
    in.command = EditorInput::TYPE;
    in.character = character;
    input(in);
    keyed = true;
    return true;
}

bool NoteEditor::takeKey(const Bluetooth::KeyEvent &e)
{
    if (!opened) return false;
    // Tapping Alt alone opens the menus, or closes them; any other key with it is a chord.
    bool alt = e.page == 7 && (e.usage == 0xE2 || e.usage == 0xE6);
    if (alt && e.down) { altArmed = true; return true; }
    if (alt && altArmed) {
        altArmed = false;
        if (menuOpen) menuOpen = false;
        else openMenu(MENU_FILE);
        keyed = true;
        return true;
    }
    if (e.down) altArmed = false;
    if (e.page == 7 && e.usage >= 0xE0 && e.usage <= 0xE7) return true;  // the other modifiers alone do nothing
    if (!e.down) {
        if (e.page == held.page && e.usage == held.usage) held = {};
        return true;
    }
    bool escape = (e.page == 7 && e.usage == K_ESCAPE) || (e.page == 0x0C && (e.usage == 0x223 || e.usage == 0x224));
    bool repeats = e.page == 7 && e.usage != K_ENTER && e.usage != K_KEYPAD_ENTER && !escape &&
                   !(e.modifiers & Bluetooth::CTRL);
    held = repeats ? e : Bluetooth::KeyEvent{};
    heldSince = lastRepeat = esp_timer_get_time();
    keyed = true;
    if (escape && !(e.modifiers & (Bluetooth::CTRL | Bluetooth::ALT))) {
        // Escape leaves, as it does wherever nothing else needs it: the menus, then the
        // selection, then the note.
        if (menuOpen) menuOpen = false;
        else if (selecting) { selecting = false; dirty = true; }
        else {
            EditorInput in;
            in.command = EditorInput::CLOSE;
            input(in);
        }
        return true;
    }
    input(translate(e));
    return true;
}

void NoteEditor::edited()
{
    dirty = true;
    unsaved = true;
    lastEdit = esp_timer_get_time();
}

// Break a paragraph into lines: at the last space that fits, or within a word longer than a
// line. A break's space ends its line and is not drawn.
void NoteEditor::layoutParagraph(int index, std::vector<Line> &out)
{
    const NoteParagraph &p = note.paragraphs[index];
    FontHandler &fonts = renderer().fontHandler;
    FontHandler::TextStyle plain = textStyle(note, p.style, 0);
    int indent = plain.pixels * p.style.indent / 100;
    // A line is as tall as CSS makes it: each character's text takes its size times the line
    // spacing, centered on its own ascender and descender, and the paragraph's strut does too;
    // the line holds them all on one baseline.
    auto extent = [&](const FontHandler::TextStyle &t, int &above, int &below) {
        int ascender, descender, natural;
        fonts.textMetrics(t, ascender, descender, natural);
        int height = std::max(1, t.pixels * p.style.spacing / 100);
        int leading = height - (ascender - descender);
        above = std::max(above, ascender + leading / 2);
        below = std::max(below, -descender + leading - leading / 2);
    };
    int n = p.text.size();
    int start = 0;
    do {
        int room = TEXT_W - (start == 0 ? indent : 0);
        int width = 0, lastSpace = -1, widthAtSpace = 0, i = start;
        for (; i < n; i++) {
            int c = p.text[i];
            int advance = fonts.textWidth(c, shownStyle(c, textStyle(note, p.style, p.marks[i])));
            if (c == ' ') {
                lastSpace = i;
                widthAtSpace = width;
            }
            else if (width + advance > room && i > start) break;
            width += advance;
        }
        Line line = {};
        line.paragraph = index;
        line.start = start;

        if (i == n) {
            line.next = n;
            line.width = width;
            line.last = true;
        }
        else if (lastSpace >= start) {
            line.next = lastSpace + 1;
            line.width = widthAtSpace;
        }
        else {
            line.next = i;
            line.width = width;
        }
        int drawn = line.last || line.next == line.start || p.text[line.next - 1] != ' ' ? line.next : line.next - 1;
        int above = 0, below = 0;
        extent(plain, above, below);
        for (int k = line.start; k < drawn; k++) {
            if (p.text[k] == ' ') line.spaces++;
            if (k == line.start || p.marks[k] != p.marks[k - 1]) extent(textStyle(note, p.style, p.marks[k]), above, below);
        }
        line.height = above + below;
        line.baseline = above;
        out.push_back(line);
        start = line.next;
    } while (start < n);
}

// Text ends at the page's bottom margin, or above the soft keyboard on the pages it covers.
int NoteEditor::pageBottom(int page) const
{
    if (softShown && soft && (page % 2 == 0 || soft->spread())) return PAGE_H - soft->top() - 8;
    return PAGE_H - MARGIN_BOTTOM;
}

void NoteEditor::layout()
{
    if (softShown && soft) soft->fit(PAGE_H / 2);
    if (!dirty) return;
    lines.clear();
    for (int i = 0; i < (int)note.paragraphs.size(); i++) layoutParagraph(i, lines);
    // Headings and the title have margins above and below, in ems of their own size, as the
    // reader's style sheet gives them; adjoining margins collapse, and none is left at a
    // page's top.
    auto margin = [this](int paragraphIndex) {
        const NoteStyle &s = note.paragraphs[paragraphIndex].style;
        static const int ems[] = {0, 67, 67, 83, 100};  // hundredths, by kind
        return pixelsFor(s) * ems[s.kind] / 100;
    };
    int page = 0, y = MARGIN_TOP, below = 0;
    for (Line &line : lines) {
        if (line.start == 0) {
            int gap = std::max(below, margin(line.paragraph));
            if (y > MARGIN_TOP) y += gap;
            below = 0;
        }
        if (y + line.height > pageBottom(page) && y > MARGIN_TOP) {
            page++;
            y = MARGIN_TOP;
        }
        line.page = page;
        line.y = y;
        y += line.height;
        if (line.last) below = margin(line.paragraph);
    }
    pages = lines.empty() ? 1 : lines.back().page + 1;
    dirty = false;
}

int NoteEditor::lineOf(int p, int pos) const
{
    for (int i = 0; i < (int)lines.size(); i++) {
        const Line &l = lines[i];
        if (l.paragraph == p && ((pos >= l.start && pos < l.next) || l.last)) return i;
    }
    return 0;
}

int NoteEditor::lineX(const Line &line) const
{
    const NoteStyle &s = note.paragraphs[line.paragraph].style;
    int indent = line.start == 0 ? pixelsFor(s) * s.indent / 100 : 0;
    int room = TEXT_W - indent;
    switch (s.align) {
    case NoteStyle::CENTER: return MARGIN_X + indent + (room - line.width) / 2;
    case NoteStyle::RIGHT: return MARGIN_X + indent + room - line.width;
    default: return MARGIN_X + indent;
    }
}

// The x of each position on a line, justified text widening its spaces.
int NoteEditor::xOf(const Line &line, int pos) const
{
    const NoteParagraph &p = note.paragraphs[line.paragraph];
    FontHandler &fonts = renderer().fontHandler;
    int x = lineX(line);
    bool justify = p.style.align == NoteStyle::JUSTIFY && !line.last && line.spaces > 0;
    int indent = line.start == 0 ? pixelsFor(p.style) * p.style.indent / 100 : 0;
    int extra = justify ? TEXT_W - indent - line.width : 0, space = 0;
    for (int i = line.start; i < pos && i < (int)p.text.size(); i++) {
        x += fonts.textWidth(p.text[i], shownStyle(p.text[i], textStyle(note, p.style, p.marks[i])));
        if (justify && p.text[i] == ' ') {
            x += extra / line.spaces + (space < extra % line.spaces ? 1 : 0);
            space++;
        }
    }
    return x;
}

int NoteEditor::positionAt(const Line &line, int x) const
{
    const NoteParagraph &p = note.paragraphs[line.paragraph];
    int end = line.last ? line.next : std::max(line.start, line.next - 1);
    int best = line.start, bestDistance = abs(xOf(line, line.start) - x);
    for (int pos = line.start + 1; pos <= end; pos++) {
        int d = abs(xOf(line, pos) - x);
        if (d < bestDistance) { best = pos; bestDistance = d; }
    }
    (void)p;
    return best;
}

void NoteEditor::moveVertically(int count)
{
    layout();
    int at = lineOf(paragraph, position);
    if (goalX < 0) goalX = xOf(lines[at], position);
    int to = std::clamp(at + count, 0, (int)lines.size() - 1);
    paragraph = lines[to].paragraph;
    position = positionAt(lines[to], goalX);
}

void NoteEditor::insert(int c)
{
    NoteParagraph &p = note.paragraphs[paragraph];
    p.text.insert(p.text.begin() + position, c);
    p.marks.insert(p.marks.begin() + position, typing);
    position++;
    edited();
}

void NoteEditor::erase(bool forward)
{
    NoteParagraph &p = note.paragraphs[paragraph];
    if (forward ? position < (int)p.text.size() : position > 0) {
        int at = forward ? position : position - 1;
        p.text.erase(p.text.begin() + at);
        p.marks.erase(p.marks.begin() + at);
        position = at;
    }
    else if (!forward && paragraph > 0) {  // join this paragraph to the one before
        NoteParagraph &before = note.paragraphs[paragraph - 1];
        position = before.text.size();
        before.text.insert(before.text.end(), p.text.begin(), p.text.end());
        before.marks.insert(before.marks.end(), p.marks.begin(), p.marks.end());
        note.paragraphs.erase(note.paragraphs.begin() + paragraph);
        paragraph--;
    }
    else if (forward && paragraph + 1 < (int)note.paragraphs.size()) {  // join the next one to this
        NoteParagraph &after = note.paragraphs[paragraph + 1];
        p.text.insert(p.text.end(), after.text.begin(), after.text.end());
        p.marks.insert(p.marks.end(), after.marks.begin(), after.marks.end());
        note.paragraphs.erase(note.paragraphs.begin() + paragraph + 1);
    }
    else return;
    edited();
}

// Enter: the text after the cursor becomes a new paragraph, in the same style.
void NoteEditor::split()
{
    NoteParagraph &p = note.paragraphs[paragraph];
    NoteParagraph next;
    next.style = p.style;
    next.text.assign(p.text.begin() + position, p.text.end());
    next.marks.assign(p.marks.begin() + position, p.marks.end());
    p.text.resize(position);
    p.marks.resize(position);
    note.paragraphs.insert(note.paragraphs.begin() + paragraph + 1, next);
    paragraph++;
    position = 0;
    edited();
}

template <size_t N> static int stepIn(const int (&values)[N], int value, int step)
{
    int i = 0;
    while (i < (int)N - 1 && values[i] < value) i++;
    return values[std::clamp(i + step, 0, (int)N - 1)];
}

EditorInput NoteEditor::translate(const Bluetooth::KeyEvent &e)
{
    EditorInput in;
    // AC Home and AC Back, which some keyboards send for Fn and Escape, are Escape.
    if (e.page == 0x0C && (e.usage == 0x223 || e.usage == 0x224)) { in.command = EditorInput::MENU; return in; }
    if (e.page != 7) return in;
    bool ctrl = e.modifiers & Bluetooth::CTRL, shift = e.modifiers & Bluetooth::SHIFT;
    in.extend = shift;
    if (!ctrl && (e.modifiers & Bluetooth::ALT)) {
        // Alt with a menu's letter opens it, as in Windows.
        if (e.usage >= 0x04 && e.usage <= 0x1D) { in.command = EditorInput::OPEN_MENU; in.character = 'a' + e.usage - 0x04; }
        return in;
    }
    if (ctrl && (e.modifiers & Bluetooth::ALT)) {
        // Paragraph styles, as Google Docs and Word set them: Ctrl+Alt+0 is normal text, and
        // Ctrl+Alt+1 to 3 the headings.
        static const struct { uint16_t usage; NoteStyle::Kind kind; } styles[] = {
            {0x27, NoteStyle::NORMAL}, {0x1E, NoteStyle::HEADING1}, {0x1F, NoteStyle::HEADING2}, {0x20, NoteStyle::HEADING3},
        };
        for (const auto &style : styles)
            if (e.usage == style.usage) { in.command = EditorInput::PARAGRAPH_STYLE; in.value = style.kind; }
        return in;
    }
    if (ctrl) {
        in.word = true;
        switch (e.usage) {
        case K_B: in.command = EditorInput::BOLD; break;
        case K_I: in.command = EditorInput::ITALIC; break;
        case K_L: in.command = EditorInput::ALIGN_LEFT; break;
        case K_E: in.command = EditorInput::ALIGN_CENTER; break;
        case K_R: in.command = EditorInput::ALIGN_RIGHT; break;
        case K_J: in.command = EditorInput::JUSTIFY; break;
        case K_CLOSE_BRACKET: in.command = EditorInput::LARGER; break;
        case K_OPEN_BRACKET: in.command = EditorInput::SMALLER; break;
        case K_1: in.command = EditorInput::SPACING_1; break;
        case K_5: in.command = EditorInput::SPACING_15; break;
        case K_2: in.command = EditorInput::SPACING_2; break;
        case K_M: in.command = shift ? EditorInput::INDENT_LESS : EditorInput::INDENT_MORE; break;
        case K_S: in.command = EditorInput::SAVE; break;
        case 0x04: in.command = EditorInput::SELECT_ALL; break;  // A
        case 0x06: in.command = EditorInput::COPY; break;        // C
        case 0x1B: in.command = EditorInput::CUT; break;         // X
        case 0x19: in.command = EditorInput::PASTE; break;       // V
        case 0x1D: in.command = shift ? EditorInput::REDO : EditorInput::UNDO; break;  // Z
        case 0x1C: in.command = EditorInput::REDO; break;        // Y
        case K_W: in.command = EditorInput::CLOSE; break;
        case K_HOME: in.command = EditorInput::HOME; break;
        case K_END: in.command = EditorInput::END; break;
        case K_LEFT: in.command = EditorInput::LEFT; break;
        case K_RIGHT: in.command = EditorInput::RIGHT; break;
        case K_UP: in.command = EditorInput::UP; in.word = false; break;
        case K_DOWN: in.command = EditorInput::DOWN; in.word = false; break;
        }
        return in;
    }
    switch (e.usage) {
    case K_UP: in.command = EditorInput::UP; break;
    case K_DOWN: in.command = EditorInput::DOWN; break;
    case K_LEFT: in.command = EditorInput::LEFT; break;
    case K_RIGHT: in.command = EditorInput::RIGHT; break;
    case K_HOME: in.command = EditorInput::HOME; break;
    case K_END: in.command = EditorInput::END; break;
    case K_PAGE_UP: in.command = EditorInput::PAGE_UP; break;
    case K_PAGE_DOWN: in.command = EditorInput::PAGE_DOWN; break;
    case K_ENTER: case K_KEYPAD_ENTER: in.command = EditorInput::ENTER; break;
    case K_BACKSPACE: in.command = EditorInput::BACKSPACE; break;
    case K_DELETE: in.command = EditorInput::DELETE; break;
    case K_ESCAPE: in.command = EditorInput::MENU; break;
    case K_TAB: in.command = EditorInput::TAB; break;
    default:
        in.character = Bluetooth::character(e);
        if (in.character) in.command = EditorInput::TYPE;
    }
    return in;
}


// An item of a menu: its label, the letter that chooses it, the shortcut it shows, whether it
// is the choice in force, and either the submenu it opens or what it does.
struct NoteEditor::MenuItem {
    std::string label;
    char key;
    std::string shortcut;
    bool chosen = false;
    int submenu = -1;
    std::function<void()> act;
    bool heading = false;   // a group's name over its items, which the selection passes over
    int family = -1;        // a font's family, whose name is shown in its own face
};

// The items of a menu, made as it is shown, so its choices say what is in force: the
// selection's first character, or what is typed next, and the cursor's paragraph.
// The Font menu's items (group -1), or one group's, when the groups are menus of their own.
void NoteEditor::fontItems(std::vector<MenuItem> &items, uint32_t shown, int group)
{
    FontHandler &fonts = renderer().fontHandler;
    // The paragraph's own font, then the card's families; each sets the characters' font.
    int index = CharFormat::font(shown);
    std::string current = index && index <= (int)note.fonts.size() ? note.fonts[index - 1] : "";
    auto setFont = [this](const std::string &family) {
        return [this, family]() {
            format([&](uint32_t f, const NoteStyle &) { return CharFormat::withFont(f, note.fontIndex(family)); });
            edited();
        };
    };
    if (group < 0) items.push_back({"The book font", 0, "", current.empty(), -1, setFont("")});
    // The families by the font picker's groups: all of them under the groups' names when
    // they fit the menu's page, else the groups, each a menu of its families.
    std::vector<int> members[FontHandler::GROUPS];
    for (int i = 0; i < (int)fonts.families.size(); i++) members[FontHandler::familyGroup(fonts.families[i])].push_back(i);
    int rows = 1;
    for (const auto &m : members) if (!m.empty()) rows += 1 + m.size();
    bool together = rows <= menuRows();
    for (int g = 0; g < FontHandler::GROUPS; g++) {
        if (members[g].empty() || (group >= 0 && g != group)) continue;
        std::sort(members[g].begin(), members[g].end(), [&](int a, int b) {
            return strcasecmp(fonts.families[a].label.c_str(), fonts.families[b].label.c_str()) < 0;
        });
        bool holds = false;
        for (int f : members[g])
            holds |= !current.empty() && strcasecmp(current.c_str(), fonts.families[f].fontName.c_str()) == 0;
        if (group < 0 && !together) {
            items.push_back({FontHandler::GROUP_NAMES[g], 0, "", holds, MENU_FONT_GROUP + g, nullptr});
            continue;
        }
        if (group < 0) {
            MenuItem heading{FontHandler::GROUP_NAMES[g], 0, "", false, -1, nullptr};
            heading.heading = true;
            items.push_back(heading);
        }
        for (int f : members[g]) {
            items.push_back({fonts.families[f].label, 0, "", !current.empty() && strcasecmp(current.c_str(), fonts.families[f].fontName.c_str()) == 0,
                             -1, setFont(fonts.families[f].fontName)});
            items.back().family = f;
        }
    }
}

std::vector<NoteEditor::MenuItem> NoteEditor::menuItems(int menu)
{
    std::vector<MenuItem> items;
    int sp, si, ep, ei;
    bool hasSelection = selection(sp, si, ep, ei);
    const NoteParagraph &para = note.paragraphs[paragraph];
    uint32_t shown = hasSelection && si < (int)note.paragraphs[sp].marks.size() ? note.paragraphs[sp].marks[si] : typing;  // the formatting the choices show
    const NoteStyle &style = hasSelection ? note.paragraphs[sp].style : para.style;
    auto command = [this](EditorInput::Command c, int value = 0) {
        return [this, c, value]() { EditorInput in; in.command = c; in.value = value; input(in); };
    };
    if (menu >= MENU_FONT_GROUP) {
        fontItems(items, shown, menu - MENU_FONT_GROUP);
        return items;
    }
    switch (menu) {
    case MENU_FILE:
        items.push_back({"New note", 'n', "", false, -1, [this]() { save(); open(""); }});
        items.push_back({"Save", 's', "Ctrl+S", false, -1, command(EditorInput::SAVE)});
        items.push_back({confirmDelete ? "Delete note: choose again" : "Delete note", 'd', "", false, -1,
                         [this]() { if (deleteArmed) deleteNote(); else { confirmDelete = true; menuOpen = true; } }});
        items.push_back({"Close", 'c', "Ctrl+W", false, -1, command(EditorInput::CLOSE)});
        break;
    case MENU_EDIT:
        items.push_back({"Undo", 'u', "Ctrl+Z", false, -1, command(EditorInput::UNDO)});
        items.push_back({"Redo", 'r', "Ctrl+Y", false, -1, command(EditorInput::REDO)});
        items.push_back({"Cut", 't', "Ctrl+X", false, -1, command(EditorInput::CUT)});
        items.push_back({"Copy", 'c', "Ctrl+C", false, -1, command(EditorInput::COPY)});
        items.push_back({"Paste", 'p', "Ctrl+V", false, -1, command(EditorInput::PASTE)});
        items.push_back({"Select all", 'a', "Ctrl+A", false, -1, command(EditorInput::SELECT_ALL)});
        break;
    case MENU_FORMAT:
        items.push_back({"Paragraph style", 'p', NoteStyle::name(style.kind), false, MENU_STYLE, nullptr});
        items.push_back({"Font", 'f', "", false, MENU_FONT, nullptr});
        items.push_back({"Size", 'z', "", false, MENU_SIZE, nullptr});
        items.push_back({"Bold", 'b', "Ctrl+B", (shown & CharFormat::BOLD) || style.bold, -1, command(EditorInput::BOLD)});
        items.push_back({"Italic", 'i', "Ctrl+I", (shown & CharFormat::ITALIC) != 0, -1, command(EditorInput::ITALIC)});
        items.push_back({"Align", 'a', ALIGNS[style.align], false, MENU_ALIGN, nullptr});
        items.push_back({"Line spacing", 'l', "", false, MENU_SPACING, nullptr});
        items.push_back({"Indent", 'n', "", false, MENU_INDENT, nullptr});
        break;
    case MENU_STYLE: {
        static const char *keys[] = {"Ctrl+Alt+0", "", "Ctrl+Alt+1", "Ctrl+Alt+2", "Ctrl+Alt+3"};
        static const char letters[] = {'n', 't', '1', '2', '3'};
        for (int k = NoteStyle::NORMAL; k <= NoteStyle::HEADING3; k++)
            items.push_back({NoteStyle::name((NoteStyle::Kind)k), letters[k], keys[k], style.kind == k, -1,
                             command(EditorInput::PARAGRAPH_STYLE, k)});
        break;
    }
    case MENU_FONT:
        fontItems(items, shown, -1);
        break;
    case MENU_SIZE: {
        // In percent of the paragraph's size, as CSS em are; 100% is the paragraph's own.
        int percent = CharFormat::size(shown) ? CharFormat::size(shown) : 100;
        for (int size : SIZES) {
            char label[16];
            if (size == 100) snprintf(label, sizeof label, "Normal");
            else snprintf(label, sizeof label, "%d%%", size);
            items.push_back({label, size == 100 ? 'n' : (char)0, "", size == percent, -1, [this, size]() {
                format([&](uint32_t f, const NoteStyle &) { return CharFormat::withSize(f, size == 100 ? 0 : size); });
                edited();
            }});
        }
        // A step larger or smaller, as the shortcuts do, listed so the shortcuts can be found.
        items.push_back({"Larger", 'l', "Ctrl+]", false, -1, command(EditorInput::LARGER)});
        items.push_back({"Smaller", 's', "Ctrl+[", false, -1, command(EditorInput::SMALLER)});
        break;
    }
    case MENU_ALIGN: {
        static const char *keys[] = {"Ctrl+L", "Ctrl+E", "Ctrl+R", "Ctrl+J"};
        static const char letters[] = {'l', 'c', 'r', 'j'};
        static const EditorInput::Command commands[] = {EditorInput::ALIGN_LEFT, EditorInput::ALIGN_CENTER,
                                                        EditorInput::ALIGN_RIGHT, EditorInput::JUSTIFY};
        for (int a = 0; a < 4; a++) items.push_back({ALIGNS[a], letters[a], keys[a], style.align == a, -1, command(commands[a])});
        break;
    }
    case MENU_SPACING: {
        static const struct { int spacing; const char *label, *key; char letter; } choices[] = {
            {100, "Single", "Ctrl+1", 's'}, {115, "1.15", "", 0}, {150, "1.5", "Ctrl+5", 0}, {200, "Double", "Ctrl+2", 'd'},
        };
        for (const auto &c : choices) {
            int spacing = c.spacing;
            items.push_back({c.label, c.letter, c.key, style.spacing == spacing, -1, [this, spacing]() {
                formatParagraphs([&](NoteStyle &s) { s.spacing = spacing; });
            }});
        }
        break;
    }
    case MENU_INDENT: {
        static const int indents[] = {0, 50, 100, 150, 200, 300};
        for (int indent : indents) {
            char label[32];
            if (indent) snprintf(label, sizeof label, "%d.%d em", indent / 100, indent % 100 / 10);
            else snprintf(label, sizeof label, "None");
            items.push_back({label, 0, indent == 50 ? "Ctrl+M" : "", style.indent == indent, -1, [this, indent]() {
                formatParagraphs([&](NoteStyle &s) { s.indent = indent; });
            }});
        }
        break;
    }
    }
    return items;
}

void NoteEditor::openMenu(int menu)
{
    menuOpen = true;
    menuPath = {menu};
    menuSelected = {0};
    onBar = false;
    confirmDelete = false;
}

// Choose an item: open its submenu, or do what it does and close the menus, unless it opened
// them again (asking to confirm, say).
void NoteEditor::activate(const MenuItem &item)
{
    if (item.submenu >= 0) {
        menuPath.push_back(item.submenu);
        // The submenu opens on the choice in force.
        std::vector<MenuItem> items = menuItems(item.submenu);
        int at = 0;
        for (int i = 0; i < (int)items.size(); i++)
            if (items[i].chosen) at = i;
        menuSelected.push_back(at);
        return;
    }
    menuOpen = false;
    if (item.act) item.act();
}

void NoteEditor::menuInput(const EditorInput &in)
{
    // Deleting asks again; anything but choosing it again forgets the asking.
    deleteArmed = confirmDelete;
    confirmDelete = false;
    std::vector<MenuItem> items = menuItems(menuPath.back());
    int &at = menuSelected.back();
    int count = items.size();
    switch (in.command) {
    case EditorInput::TYPE: case EditorInput::OPEN_MENU: {
        // Compact keyboards share Escape's key with ` and ~, and some send Escape only with Fn
        // and Shift; in a menu, where they type nothing, they are Escape too.
        if (in.command == EditorInput::TYPE && (in.character == '`' || in.character == '~')) {
            if (menuPath.size() > 1) { menuPath.pop_back(); menuSelected.pop_back(); }
            else menuOpen = false;
            return;
        }
        // A letter chooses the item it is underlined in; with Alt, or on the bar, a menu.
        char letter = tolower(in.character);
        if (in.command == EditorInput::OPEN_MENU || onBar)
            for (int m = 0; m < 3; m++)
                if (BAR_KEYS[m] == letter) { openMenu(m); return; }
        for (const MenuItem &item : items)
            if (item.key && item.key == letter) { activate(item); return; }
        // Otherwise, as in a list box, it moves to the next item beginning with it, so a letter
        // finds a font in the long list of them, and typing it again the font after.
        if (onBar || in.command != EditorInput::TYPE) return;
        for (int step = 1; step <= count; step++) {
            int k = (at + step) % count;
            if (!items[k].heading && !items[k].label.empty() && tolower((unsigned char)items[k].label[0]) == letter) { at = k; break; }
        }
        return;
    }
    case EditorInput::UP:
        if (onBar) return;
        if (at == 0 && menuPath.size() == 1) onBar = true;
        else {
            do at = (at + count - 1) % count; while (items[at].heading);   // a group's name is passed over
        }
        break;
    case EditorInput::DOWN:
        if (onBar) { onBar = false; at = 0; }
        else {
            do at = (at + 1) % count; while (items[at].heading);
        }
        break;
    case EditorInput::LEFT:
        if (menuPath.size() > 1) { menuPath.pop_back(); menuSelected.pop_back(); }
        else { bool bar = onBar; openMenu((menuPath[0] + 2) % 3); onBar = bar; }
        break;
    case EditorInput::RIGHT:
        if (!onBar && items[at].submenu >= 0) activate(items[at]);
        else if (menuPath.size() == 1) { bool bar = onBar; openMenu((menuPath[0] + 1) % 3); onBar = bar; }
        break;
    case EditorInput::ENTER:
        if (onBar) menuOpen = false;
        else if (!items[at].heading) activate(items[at]);
        break;
    case EditorInput::MENU:
        if (menuPath.size() > 1) { menuPath.pop_back(); menuSelected.pop_back(); }
        else menuOpen = false;
        break;
    default: break;
    }
}

void (*NoteEditor::copied)(const std::string &text) = nullptr;

static void appendUtf8(std::string &out, int c)
{
    if (c < 0x80) out += (char)c;
    else if (c < 0x800) { out += (char)(0xC0 | c >> 6); out += (char)(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { out += (char)(0xE0 | c >> 12); out += (char)(0x80 | (c >> 6 & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
    else { out += (char)(0xF0 | c >> 18); out += (char)(0x80 | (c >> 12 & 0x3F)); out += (char)(0x80 | (c >> 6 & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
}

// What was cut or copied, with the fonts its characters name, to paste in any note.
static std::vector<NoteParagraph> clipboard;
static std::vector<std::string> clipboardFonts;
static const size_t UNDO_LIMIT = 30;

// Before an edit, keep the note as it was. A run of typing is undone as one edit.
void NoteEditor::remember(EditKind kind)
{
    if (!(kind == TYPING && lastEdit_ == TYPING)) {
        undos.push_back({note.paragraphs, note.fonts, paragraph, position});
        if (undos.size() > UNDO_LIMIT) undos.erase(undos.begin());
        redos.clear();
    }
    lastEdit_ = kind;
}

void NoteEditor::restore(std::vector<Snapshot> &from, std::vector<Snapshot> &to)
{
    if (from.empty()) return;
    to.push_back({note.paragraphs, note.fonts, paragraph, position});
    Snapshot &s = from.back();
    note.paragraphs = s.paragraphs;
    note.fonts = s.fonts;
    paragraph = s.paragraph;
    position = s.position;
    from.pop_back();
    selecting = false;
    lastEdit_ = MOVING;
    edited();
}

bool NoteEditor::selection(int &sp, int &si, int &ep, int &ei) const
{
    if (!selecting || (anchorParagraph == paragraph && anchorPosition == position)) return false;
    bool anchorFirst = anchorParagraph < paragraph || (anchorParagraph == paragraph && anchorPosition < position);
    sp = anchorFirst ? anchorParagraph : paragraph;
    si = anchorFirst ? anchorPosition : position;
    ep = anchorFirst ? paragraph : anchorParagraph;
    ei = anchorFirst ? position : anchorPosition;
    return true;
}

bool NoteEditor::selected(int p, int i) const
{
    int sp, si, ep, ei;
    if (!selection(sp, si, ep, ei)) return false;
    return (p > sp || (p == sp && i >= si)) && (p < ep || (p == ep && i < ei));
}

void NoteEditor::deleteSelection()
{
    int sp, si, ep, ei;
    if (!selection(sp, si, ep, ei)) { selecting = false; return; }
    NoteParagraph &first = note.paragraphs[sp];
    const NoteParagraph &last = note.paragraphs[ep];
    std::vector<int> tail(last.text.begin() + ei, last.text.end());
    std::vector<uint32_t> tailMarks(last.marks.begin() + ei, last.marks.end());
    first.text.resize(si);
    first.marks.resize(si);
    first.text.insert(first.text.end(), tail.begin(), tail.end());
    first.marks.insert(first.marks.end(), tailMarks.begin(), tailMarks.end());
    note.paragraphs.erase(note.paragraphs.begin() + sp + 1, note.paragraphs.begin() + ep + 1);
    paragraph = sp;
    position = si;
    selecting = false;
    edited();
}

std::vector<NoteParagraph> NoteEditor::copySelection() const
{
    std::vector<NoteParagraph> out;
    int sp, si, ep, ei;
    if (!selection(sp, si, ep, ei)) return out;
    for (int k = sp; k <= ep; k++) {
        const NoteParagraph &p = note.paragraphs[k];
        int from = k == sp ? si : 0, to = k == ep ? ei : p.text.size();
        NoteParagraph piece;
        piece.style = p.style;
        piece.text.assign(p.text.begin() + from, p.text.begin() + to);
        piece.marks.assign(p.marks.begin() + from, p.marks.begin() + to);
        out.push_back(piece);
    }
    return out;
}

// Paste at the cursor: the first piece joins the cursor's paragraph, whole paragraphs follow
// in their own styles, and the text after the cursor ends the last.
void NoteEditor::paste()
{
    if (clipboard.empty()) return;
    std::vector<NoteParagraph> pieces = clipboard;
    for (NoteParagraph &piece : pieces)  // its fonts, as this note numbers them
        for (uint32_t &m : piece.marks) {
            int f = CharFormat::font(m);
            if (f && f <= (int)clipboardFonts.size()) m = CharFormat::withFont(m, note.fontIndex(clipboardFonts[f - 1]));
        }
    NoteParagraph &here = note.paragraphs[paragraph];
    std::vector<int> tail(here.text.begin() + position, here.text.end());
    std::vector<uint32_t> tailMarks(here.marks.begin() + position, here.marks.end());
    here.text.resize(position);
    here.marks.resize(position);
    here.text.insert(here.text.end(), pieces[0].text.begin(), pieces[0].text.end());
    here.marks.insert(here.marks.end(), pieces[0].marks.begin(), pieces[0].marks.end());
    int at = paragraph;
    for (size_t k = 1; k < pieces.size(); k++) note.paragraphs.insert(note.paragraphs.begin() + ++at, pieces[k]);
    NoteParagraph &last = note.paragraphs[at];
    paragraph = at;
    position = last.text.size();
    last.text.insert(last.text.end(), tail.begin(), tail.end());
    last.marks.insert(last.marks.end(), tailMarks.begin(), tailMarks.end());
    // Typing goes on in the formatting of what was pasted.
    if (position > 0) typing = last.marks[position - 1];
    edited();
}

template <typename F> void NoteEditor::format(F change)
{
    int sp, si, ep, ei;
    if (!selection(sp, si, ep, ei)) {
        typing = change(typing, note.paragraphs[paragraph].style);
        return;
    }
    remember(OTHER);
    for (int k = sp; k <= ep; k++) {
        NoteParagraph &p = note.paragraphs[k];
        int from = k == sp ? si : 0, to = k == ep ? ei : p.text.size();
        for (int i = from; i < to; i++) p.marks[i] = change(p.marks[i], p.style);
    }
    edited();
}

template <typename F> void NoteEditor::formatParagraphs(F change)
{
    remember(OTHER);
    int sp = paragraph, si, ep = paragraph, ei;
    selection(sp, si, ep, ei);
    for (int k = sp; k <= ep; k++) change(note.paragraphs[k].style);
    edited();
}

void NoteEditor::input(const EditorInput &in)
{
    if (menuOpen) { menuInput(in); return; }
    int sp, si, ep, ei;
    bool hasSelection = selection(sp, si, ep, ei);
    switch (in.command) {
    case EditorInput::UP: case EditorInput::DOWN: case EditorInput::LEFT: case EditorInput::RIGHT:
    case EditorInput::HOME: case EditorInput::END: case EditorInput::PAGE_UP: case EditorInput::PAGE_DOWN:
        lastEdit_ = MOVING;
        if (in.extend) {
            // Shift extends the selection from where the cursor was.
            if (!selecting) { selecting = true; anchorParagraph = paragraph; anchorPosition = position; }
        }
        else if (selecting) {
            selecting = false;
            // Left and Right without Shift go to the selection's start or end.
            if (hasSelection && (in.command == EditorInput::LEFT || in.command == EditorInput::RIGHT) && !in.word) {
                paragraph = in.command == EditorInput::LEFT ? sp : ep;
                position = in.command == EditorInput::LEFT ? si : ei;
                goalX = -1;
                return;
            }
        }
        break;
    default: break;
    }
    // Bold and italic are set on all the selection unless all of it has them already.
    auto toggle = [&](uint32_t bit) {
        bool all = hasSelection;
        for (int k = sp; hasSelection && k <= ep && all; k++)
            for (int i = k == sp ? si : 0; i < (k == ep ? ei : (int)note.paragraphs[k].text.size()); i++)
                if (!(note.paragraphs[k].marks[i] & bit)) { all = false; break; }
        format([&](uint32_t f, const NoteStyle &) { return hasSelection ? (all ? f & ~bit : f | bit) : f ^ bit; });
    };
    NoteParagraph &p = note.paragraphs[paragraph];
    switch (in.command) {
    case EditorInput::BOLD: toggle(CharFormat::BOLD); return;
    case EditorInput::ITALIC: toggle(CharFormat::ITALIC); return;
    case EditorInput::LARGER: case EditorInput::SMALLER: {
        // As in Word, each character's size a step from what it is; what is typed next, without
        // a selection.
        int step = in.command == EditorInput::LARGER ? 1 : -1;
        format([&](uint32_t f, const NoteStyle &) {
            int now = CharFormat::size(f) ? CharFormat::size(f) : 100;
            int size = stepIn(SIZES, now, step);
            return CharFormat::withSize(f, size == 100 ? 0 : size);  // the paragraph's again
        });
        return;
    }
    case EditorInput::PARAGRAPH_STYLE:
        // A paragraph style sets everything but the font, which the paragraph keeps.
        formatParagraphs([&](NoteStyle &s) { s = NoteStyle::of((NoteStyle::Kind)in.value, s.family); });
        return;
    case EditorInput::ALIGN_LEFT: formatParagraphs([](NoteStyle &s) { s.align = NoteStyle::LEFT; }); return;
    case EditorInput::ALIGN_CENTER: formatParagraphs([](NoteStyle &s) { s.align = NoteStyle::CENTER; }); return;
    case EditorInput::ALIGN_RIGHT: formatParagraphs([](NoteStyle &s) { s.align = NoteStyle::RIGHT; }); return;
    case EditorInput::JUSTIFY: formatParagraphs([](NoteStyle &s) { s.align = NoteStyle::JUSTIFY; }); return;
    case EditorInput::SPACING_1: formatParagraphs([](NoteStyle &s) { s.spacing = 100; }); return;
    case EditorInput::SPACING_15: formatParagraphs([](NoteStyle &s) { s.spacing = 150; }); return;
    case EditorInput::SPACING_2: formatParagraphs([](NoteStyle &s) { s.spacing = 200; }); return;
    case EditorInput::INDENT_MORE: formatParagraphs([](NoteStyle &s) { s.indent = std::min(s.indent + 50, 500); }); return;
    case EditorInput::INDENT_LESS: formatParagraphs([](NoteStyle &s) { s.indent = std::max(s.indent - 50, 0); }); return;
    case EditorInput::SELECT_ALL:
        selecting = true;
        anchorParagraph = 0;
        anchorPosition = 0;
        paragraph = note.paragraphs.size() - 1;
        position = note.paragraphs[paragraph].text.size();
        return;
    case EditorInput::COPY: case EditorInput::CUT:
        if (!hasSelection) return;
        clipboard = copySelection();
        clipboardFonts = note.fonts;
        if (copied) {
            std::string text;
            for (size_t i = 0; i < clipboard.size(); i++) {
                if (i) text += '\n';
                for (int c : clipboard[i].text) appendUtf8(text, c);
            }
            copied(text);
        }
        if (in.command == EditorInput::CUT) { remember(OTHER); deleteSelection(); }
        return;
    case EditorInput::PASTE:
        remember(OTHER);
        deleteSelection();
        paste();
        return;
    case EditorInput::UNDO: restore(undos, redos); return;
    case EditorInput::REDO: restore(redos, undos); return;
    case EditorInput::SAVE: save(); return;
    case EditorInput::CLOSE: close(); return;
    case EditorInput::MENU: openMenu(MENU_FILE); return;
    case EditorInput::OPEN_MENU: openMenu(MENU_FILE); menuInput(in); return;
    case EditorInput::ENTER: remember(OTHER); deleteSelection(); split(); return;
    case EditorInput::BACKSPACE: case EditorInput::DELETE:
        remember(OTHER);
        if (hasSelection) deleteSelection();
        else erase(in.command == EditorInput::DELETE);
        return;
    case EditorInput::TAB: case EditorInput::TYPE:
        remember(hasSelection ? OTHER : TYPING);
        deleteSelection();
        insert(in.command == EditorInput::TAB ? ' ' : in.character);
        return;
    case EditorInput::UP: moveVertically(-1); return;
    case EditorInput::DOWN: moveVertically(1); return;
    case EditorInput::PAGE_UP: case EditorInput::PAGE_DOWN: {
        layout();
        int at = lineOf(paragraph, position), to = at;
        int page = lines[at].page + (in.command == EditorInput::PAGE_UP ? -1 : 1);
        while (to > 0 && lines[to].page > page) to--;
        while (to + 1 < (int)lines.size() && lines[to].page < page) to++;
        moveVertically(to - at);
        return;
    }
    case EditorInput::LEFT:
        if (in.word) {  // to the start of this word, or the one before
            while (position > 0 && p.text[position - 1] == ' ') position--;
            while (position > 0 && p.text[position - 1] != ' ') position--;
        }
        else if (position > 0) position--;
        else if (paragraph > 0) { paragraph--; position = note.paragraphs[paragraph].text.size(); }
        break;
    case EditorInput::RIGHT:
        if (in.word) {
            while (position < (int)p.text.size() && p.text[position] != ' ') position++;
            while (position < (int)p.text.size() && p.text[position] == ' ') position++;
        }
        else if (position < (int)p.text.size()) position++;
        else if (paragraph + 1 < (int)note.paragraphs.size()) { paragraph++; position = 0; }
        break;
    case EditorInput::HOME:
        if (in.word) { paragraph = 0; position = 0; break; }
        layout();
        position = lines[lineOf(paragraph, position)].start;
        break;
    case EditorInput::END: {
        if (in.word) { paragraph = note.paragraphs.size() - 1; position = note.paragraphs[paragraph].text.size(); break; }
        layout();
        const Line &l = lines[lineOf(paragraph, position)];
        position = l.last ? l.next : std::max(l.start, l.next - 1);
        break;
    }
    default:
        return;
    }
    // Moving the cursor takes up the formatting of the character before it, as typing continues it.
    goalX = -1;
    const NoteParagraph &here = note.paragraphs[paragraph];
    typing = position > 0 ? here.marks[position - 1] : here.marks.empty() ? typing : here.marks[0];
}

void NoteEditor::button(gpio_num_t pin)
{
    // While the soft keyboard shows, the buttons type on it, unless the menu is open.
    if (softShown && !menuOpen) {
        if (pin == ARROW_UP_BUTTON) soft->up();
        else if (pin == ARROW_DOWN_BUTTON) soft->down();
        else if (pin == PAGE_LEFT_BUTTON) soft->left();
        else if (pin == PAGE_RIGHT_BUTTON) soft->right();
        else if (pin == MIDDLE_BUTTON) {
            // Typed as a keyboard's keys are, its Menu key a tap of Alt.
            SoftKeyboard::deliver(soft->press(), 0xE2, Bluetooth::ALT & 0x0F);
            keyed = false;   // drawn below
        }
        else return;
        if (opened) draw();
        return;
    }
    EditorInput in;
    if (pin == ARROW_UP_BUTTON) in.command = EditorInput::UP;
    else if (pin == ARROW_DOWN_BUTTON) in.command = EditorInput::DOWN;
    else if (pin == PAGE_LEFT_BUTTON) in.command = EditorInput::LEFT;
    else if (pin == PAGE_RIGHT_BUTTON) in.command = EditorInput::RIGHT;
    else if (pin == MIDDLE_BUTTON) in.command = menuOpen ? EditorInput::ENTER : EditorInput::MENU;
    else return;
    input(in);
    if (opened) draw();
}

bool NoteEditor::poll()
{
    if (!opened) return false;
    bool any = keyed, changed = keyed;
    keyed = false;
    int64_t now = esp_timer_get_time();
    // A held key repeats, as keyboards leave that to the computer. Every repeat due since the
    // last is applied before the page is drawn again, so the repeat rate is the key's, not the
    // display's: a held Backspace deletes as fast while the panel catches up.
    // The keyboard's latest report decides whether the key is still down: a release lost on
    // the way, or a connection dropped, stops the repeat too.
    if (held.usage && !Bluetooth::keyHeld(held.page, held.usage)) held = {};
    if (held.usage && now - heldSince > REPEAT_DELAY_US && now - lastRepeat > REPEAT_US) {
        int64_t due = std::min<int64_t>((now - lastRepeat) / REPEAT_US, 30);
        lastRepeat += due * REPEAT_US;
        if (now - lastRepeat > REPEAT_US) lastRepeat = now;  // more were due than are applied at once
        for (int64_t k = 0; k < due && opened; k++) input(translate(held));
        changed = any = true;
        if (!opened) return true;
    }
    // The soft keyboard shows while no keyboard is connected; the text above it is laid out
    // again as it comes and goes.
    bool wantSoft = !Bluetooth::keyboardConnected();
    if (wantSoft != softShown) {
        softShown = wantSoft;
        dirty = changed = true;
    }
    if (changed) draw();
    else if (drafting && !owed && now >= finishAt && !Device::getInstance().pressWaiting() &&
             !renderer().epd.updating())
        finishDrafts();
    if (unsaved && now - lastEdit > SAVE_PAUSE_US) save();
    return any;
}

// The usage and shift a US keyboard types a character with, or 0.
static uint16_t usageFor(int c, bool &shift)
{
    shift = false;
    if (c >= 'a' && c <= 'z') return 0x04 + c - 'a';
    if (c >= 'A' && c <= 'Z') { shift = true; return 0x04 + c - 'A'; }
    if (c >= '1' && c <= '9') return 0x1E + c - '1';
    if (c == '0') return 0x27;
    static const char plain[] = " -=[]\\;'`,./", shifted[] = " _+{}|:\"~<>?";
    static const uint16_t usages[] = {0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38};
    for (int i = 0; plain[i]; i++) {
        if (c == plain[i]) return usages[i];
        if (c == shifted[i]) { shift = c != ' '; return usages[i]; }
    }
    static const char digitsShifted[] = "!@#$%^&*()";
    for (int i = 0; digitsShifted[i]; i++)
        if (c == digitsShifted[i]) { shift = true; return 0x1E + i; }
    return 0;
}

void NoteEditor::console(const char *line)
{
    // Into the input events, as a keyboard's keys: they go where a keyboard's would.
    auto send = [](uint16_t usage, uint8_t modifiers) {
        Bluetooth::deliver({7, usage, modifiers, true});
        Bluetooth::deliver({7, usage, modifiers, false});
    };
    if (strncmp(line, "type ", 5) == 0) {
        for (const char *c = line + 5; *c; c++) {
            bool shift;
            uint16_t usage = usageFor((unsigned char)*c, shift);
            if (usage) send(usage, shift ? Bluetooth::SHIFT & 0x0F : 0);
        }
        return;
    }
    if (strncmp(line, "key ", 4) != 0) return;
    std::string name = line + 4;
    uint8_t modifiers = 0;
    for (;;) {
        if (name.rfind("ctrl+", 0) == 0) { modifiers |= Bluetooth::CTRL & 0x0F; name = name.substr(5); }
        else if (name.rfind("shift+", 0) == 0) { modifiers |= Bluetooth::SHIFT & 0x0F; name = name.substr(6); }
        else if (name.rfind("alt+", 0) == 0) { modifiers |= Bluetooth::ALT & 0x0F; name = name.substr(4); }
        else break;
    }
    static const struct { const char *name; uint16_t usage; } keys[] = {
        {"enter", K_ENTER}, {"escape", K_ESCAPE}, {"backspace", K_BACKSPACE}, {"tab", K_TAB}, {"delete", K_DELETE},
        {"home", K_HOME}, {"end", K_END}, {"pageup", K_PAGE_UP}, {"pagedown", K_PAGE_DOWN},
        {"left", K_LEFT}, {"right", K_RIGHT}, {"up", K_UP}, {"down", K_DOWN},
    };
    for (const auto &k : keys)
        if (name == k.name) { send(k.usage, modifiers); return; }
    if (name == "alt") {  // a tap of Alt alone
        Bluetooth::deliver({7, 0xE2, (uint8_t)(Bluetooth::ALT & 0x0F), true});
        Bluetooth::deliver({7, 0xE2, 0, false});
        return;
    }
    bool shift;
    uint16_t usage = name.size() == 1 ? usageFor((unsigned char)name[0], shift) : 0;
    if (usage) send(usage, modifiers);
}

std::string NoteEditor::screenJson()
{
    layout();
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "mode", "notes");
    cJSON_AddStringToObject(root, "title", note.title().c_str());
    cJSON_AddStringToObject(root, "path", note.path.c_str());
    cJSON_AddNumberToObject(root, "paragraph", paragraph);
    cJSON_AddNumberToObject(root, "paragraphs", note.paragraphs.size());
    cJSON_AddNumberToObject(root, "position", position);
    cJSON_AddNumberToObject(root, "page", lines[lineOf(paragraph, position)].page + 1);
    cJSON_AddNumberToObject(root, "pages", pages);
    const NoteParagraph &p = note.paragraphs[paragraph];
    std::string text;
    for (int c : p.text) appendUtf8(text, c);
    cJSON_AddStringToObject(root, "text", text.c_str());
    cJSON_AddStringToObject(root, "style", noteStyleCss(p.style).c_str());
    cJSON_AddNumberToObject(root, "typing", typing);
    cJSON_AddBoolToObject(root, "unsaved", unsaved);
    if (menuOpen) {
        cJSON *menu = cJSON_AddObjectToObject(root, "menu");
        cJSON *path = cJSON_AddArrayToObject(menu, "path");
        for (int m : menuPath) cJSON_AddItemToArray(path, cJSON_CreateString(submenuName(m)));
        cJSON_AddNumberToObject(menu, "selected", menuSelected.back());
        cJSON_AddBoolToObject(menu, "bar", onBar);
        cJSON *labels = cJSON_AddArrayToObject(menu, "items");
        for (const MenuItem &item : menuItems(menuPath.back()))
            cJSON_AddItemToArray(labels, cJSON_CreateString((item.chosen ? "* " + item.label : item.label).c_str()));
    }
    int sp, si, ep, ei;
    if (selection(sp, si, ep, ei)) {
        cJSON *range = cJSON_AddArrayToObject(root, "selection");
        for (int v : {sp, si, ep, ei}) cJSON_AddItemToArray(range, cJSON_CreateNumber(v));
    }
    cJSON_AddNumberToObject(root, "undo", undos.size());
    char *out = cJSON_PrintUnformatted(root);
    std::string json = out ? out : "{}";
    cJSON_free(out);
    cJSON_Delete(root);
    return json;
}

void NoteEditor::redraw()
{
    shownSpread = -1;
    draw();
}

// Interface text with one letter underlined, as menus mark the letter that chooses an item;
// y is the top of its line, down the page.
static void drawKeyed(int x, int top, int ascender, const std::string &text, char key, int pixels, bool color)
{
    Renderer &r = renderer();
    r.drawUiText(x, up(top + ascender), text, pixels, false, color);
    if (!key) return;
    for (size_t i = 0; i < text.size(); i++)
        if (tolower((unsigned char)text[i]) == key) {
            int left = x + r.uiTextWidth(text.substr(0, i), false, pixels);
            fill(left, top + ascender + 2, r.uiTextWidth(text.substr(i, 1), false, pixels), 2, color);
            return;
        }
}

// The menus fill the right page: the menu bar, the open submenu's name, and
// its items, each with its letter underlined, a bullet when it is the choice in force, and
// at the right its shortcut, what is set, or ❭ for a submenu. A long list scrolls.
// The items a submenu shows at once on the menu's page, below the bar and the submenu's path,
// as drawMenu lays them out.
int NoteEditor::menuRows() const
{
    Renderer &r = renderer();
    int ascender, descender, lineHeight;
    r.fontHandler.uiLineMetrics(r.uiPixels(), ascender, descender, lineHeight);
    int row = lineHeight + 8;
    int top = MARGIN_TOP - 8 + row + 6 + 10 + row;
    return std::max(1, (PAGE_H - MARGIN_BOTTOM - top) / row);
}

void NoteEditor::drawMenu(unsigned char *page)
{
    Renderer &r = renderer();
    FontHandler &fonts = r.fontHandler;
    int pixels = r.uiPixels();
    int ascender, descender, lineHeight;
    fonts.uiLineMetrics(pixels, ascender, descender, lineHeight);
    int row = lineHeight + 8;
    fill(0, 0, PAGE_W, PAGE_H, false);
    // The menu bar, the open menu inverted, or each outlined while the bar itself is chosen.
    int x = MARGIN_X - 8, top = MARGIN_TOP - 8;
    for (int m = 0; m < 3; m++) {
        int width = r.uiTextWidth(BAR[m], false, pixels) + 16;
        bool current = menuPath[0] == m;
        if (current) fill(x, top, width, row, true);
        if (current && onBar) { fill(x - 3, top - 3, width + 6, 2, true); fill(x - 3, top + row + 1, width + 6, 2, true); }
        drawKeyed(x + 8, top + 4, ascender, BAR[m], BAR_KEYS[m], pixels, !current);
        x += width + 8;
    }
    top += row + 6;
    fill(MARGIN_X - 8, top, TEXT_W + 16, 2, true);
    top += 10;
    if (menuPath.size() > 1) {
        std::string heading = BAR[menuPath[0]];
        for (size_t k = 1; k < menuPath.size(); k++) heading += " › " + std::string(submenuName(menuPath[k]));
        r.drawUiText(MARGIN_X, up(top + ascender), heading, pixels, true);
        top += row;
    }
    std::vector<MenuItem> items = menuItems(menuPath.back());
    int at = menuSelected.back();
    int fits = std::max(1, (PAGE_H - MARGIN_BOTTOM - top) / row);
    int first = std::clamp(at - fits / 2, 0, std::max(0, (int)items.size() - fits));
    int bullet = r.uiTextWidth("• ", false, pixels);
    for (int i = first; i < (int)items.size() && i < first + fits; i++) {
        const MenuItem &item = items[i];
        int y = top + (i - first) * row;
        if (item.heading) {
            // A group's name, in bold, ruled beneath, over its items.
            r.drawUiText(MARGIN_X, up(y + 4 + ascender), item.label, pixels, true);
            fill(MARGIN_X, y + row - 3, TEXT_W, 1, true);
            continue;
        }
        bool selected = i == at && !onBar;
        if (selected) fill(MARGIN_X - 8, y, TEXT_W + 16, row, true);
        if (item.chosen) r.drawUiText(MARGIN_X, up(y + 4 + ascender), "•", pixels, false, !selected);
        int right = MARGIN_X + TEXT_W;
        if (item.submenu >= 0) {
            right -= r.uiTextWidth("❭", false, pixels);
            r.drawUiCharacter(right, up(y + 4 + ascender), 0x276D, pixels, false, !selected);
            right -= 8;
        }
        if (!item.shortcut.empty()) {
            int width = r.uiTextWidth(item.shortcut, false, pixels);
            r.drawUiText(right - width, up(y + 4 + ascender), item.shortcut, pixels, false, !selected);
            right -= width + 12;
        }
        // A font's name in its own face, from the picture the font picker keeps of it, where
        // there is one and it fits; otherwise in the menu's.
        if (item.family >= 0) {
            const FontHandler::NamePicture *picture = fonts.namePicture(item.family, item.label, fonts.uiCapHeight(pixels));
            if (picture && picture->left + picture->width <= right - MARGIN_X - bullet) {
                r.drawNamePicture(*picture, MARGIN_X + bullet, up(y + 4 + ascender), !selected);
                continue;
            }
        }
        std::string label = r.fitUiText(item.label, false, pixels, right - MARGIN_X - bullet);
        drawKeyed(MARGIN_X + bullet, y + 4, ascender, label, item.key, pixels, !selected);
    }
    fonts.saveNamePictures();   // names drawn for the first time are kept for the next showing
    if (first > 0) r.drawUiCharacter(PAGE_W - MARGIN_X / 2 - 6, up(top + ascender), 0x2303, pixels, false);
    if (first + fits < (int)items.size()) r.drawUiCharacter(PAGE_W - MARGIN_X / 2 - 6, up(PAGE_H - MARGIN_BOTTOM), 0x2304, pixels, false);
}

// The format bar, along the bottom of the cursor's page: the paragraph's style, and the font,
// size, weight, slant, and alignment typing takes. The font is named only when it is not the
// book's, and it is the part shortened when the bar is too wide, so the rest always shows.
void NoteEditor::drawFormatBar(int page)
{
    Renderer &r = renderer();
    FontHandler &fonts = r.fontHandler;
    const NoteStyle &s = note.paragraphs[paragraph].style;
    int index = CharFormat::font(typing);
    std::string family = index && index <= (int)note.fonts.size() ? note.fonts[index - 1] : s.family;
    int f = family.empty() ? -1 : fonts.findFamily(family);
    std::string font = f >= 0 && f < (int)fonts.families.size() ? fonts.families[f].label : "";
    // The size typing takes, in points, as the reader's own settings give sizes.
    int typed = pixelsFor(s) * (CharFormat::size(typing) ? CharFormat::size(typing) : 100) / 100;
    std::string size = std::to_string(lround(typed * 72 / FontHandler::PANEL_DPI)) + " pt";
    if (typing & CharFormat::BOLD) size += " bold";
    if (typing & CharFormat::ITALIC) size += " italic";
    std::string before = std::string(NoteStyle::name(s.kind)) + " · ";
    std::string after = size + " · " + ALIGNS[s.align];
    int pixels = r.uiPixels();
    std::string text = before + after;
    if (!font.empty()) {
        int room = TEXT_W - r.uiTextWidth(before + " · " + after, false, pixels);
        if (room > r.uiTextWidth("M…", false, pixels)) text = before + r.fitUiText(font, false, pixels, room) + " · " + after;
    }
    text = r.fitUiText(text, false, pixels, TEXT_W);
    r.drawUiText((PAGE_W - r.uiTextWidth(text, false, pixels)) / 2, up(PAGE_H - 16), text, pixels, false);
    (void)page;
}

void NoteEditor::draw()
{
    owed = true;
    if (Device::getInstance().deferDraws) Device::getInstance().drawOwed = true;
    else drawOwed();
}

// Typing paused: the drafted pages in gray, in one update, which powers the panels down.
void NoteEditor::finishDrafts()
{
    drafting = false;
    Epd &epd = renderer().epd;
    bool left = epd.drafted(true), right = epd.drafted(false);
    epd.deferFullRefresh = true;
    if (left && right) epd.DisplayPictureBoth(shown[0], shown[1]);
    else if (left || right) epd.DisplayPicture(left, shown[left ? 0 : 1]);
    epd.deferFullRefresh = false;
}

void NoteEditor::drawOwed()
{
    bool was = owed;
    owed = false;
    if (was && opened && Device::getInstance().state == Device::State::Notes) show();
}

void NoteEditor::show()
{
    layout();
    Renderer &r = renderer();
    MenuHandler *menu = Device::getInstance().menuHandler;
    unsigned char *pageBuffers[2] = {menu->leftPageFrameBuffer, menu->rightPageFrameBuffer};
    FontHandler &fonts = r.fontHandler;
    int cursorLine = lineOf(paragraph, position);
    int cursorPage = lines[cursorLine].page;
    int spread = cursorPage / 2;
    for (int side = 0; side < 2; side++) {
        unsigned char *buffer = pageBuffers[side];
        int page = spread * 2 + side;
        r.framebuffer = buffer;
        r.clearScreenBuffer(buffer);
        for (const Line &line : lines) {
            if (line.page != page) continue;
            const NoteParagraph &p = note.paragraphs[line.paragraph];
            int drawn = line.last || line.next == line.start || p.text[line.next - 1] != ' ' ? line.next : line.next - 1;
            // Each character's x is the last's plus its width, as xOf adds them up, measured
            // once: xOf for each character measured its line again from its start.
            bool justify = p.style.align == NoteStyle::JUSTIFY && !line.last && line.spaces > 0;
            int indent = line.start == 0 ? pixelsFor(p.style) * p.style.indent / 100 : 0;
            int extra = justify ? TEXT_W - indent - line.width : 0, space = 0;
            int x = lineX(line);
            for (int i = line.start; i < drawn; i++) {
                FontHandler::TextStyle style = shownStyle(p.text[i], textStyle(note, p.style, p.marks[i]));
                int next = x + fonts.textWidth(p.text[i], style);
                if (justify && p.text[i] == ' ') {
                    next += extra / line.spaces + (space < extra % line.spaces ? 1 : 0);
                    space++;
                }
                bool inverted = selected(line.paragraph, i);
                if (inverted) fill(x, line.y, next - x, line.height, true);
                if (p.text[i] != ' ') r.drawTextCharacter(x, up(line.y + line.baseline), p.text[i], style, !inverted);
                x = next;
            }
        }
        if (page == cursorPage) {
            const Line &line = lines[cursorLine];
            fill(xOf(line, position), line.y, 2, line.height, true);
        }
        bool keyboardHere = softShown && !menuOpen && (side == 0 || soft->spread());
        if (page == cursorPage && !keyboardHere) drawFormatBar(page);
        else if (page < pages && !keyboardHere) {
            char number[32];
            snprintf(number, sizeof number, "%d / %d", page + 1, pages);
            int pixels = r.uiPixels();
            r.drawUiText((PAGE_W - r.uiTextWidth(number, false, pixels)) / 2, up(PAGE_H - 16), number, pixels, false);
        }
        if (menuOpen && side == 1) drawMenu(buffer);  // the menus have the right page, leaving the text's start in view
    }
    if (softShown && !menuOpen) soft->draw(pageBuffers[0], pageBuffers[1]);
    r.framebuffer = pageBuffers[0];
    if (spread != shownSpread) {
        drafting = false;   // the turn sets every pixel of both pages
        r.epd.DisplayPictureBoth(pageBuffers[0], pageBuffers[1]);
        for (int side = 0; side < 2; side++) memcpy(shown[side], pageBuffers[side], PAGE_BYTES);
        shownSpread = spread;
        return;
    }
    // A change on the spread shown is a draft, finished in gray once typing pauses.
    for (int side = 0; side < 2; side++) {
        if (memcmp(shown[side], pageBuffers[side], PAGE_BYTES) == 0) continue;
        memcpy(shown[side], pageBuffers[side], PAGE_BYTES);
        r.epd.draftPicture(side == 0, shown[side]);
        drafting = true;
    }
    if (drafting) finishAt = esp_timer_get_time() + FINISH_PAUSE_US;
    (void)fonts;
}
