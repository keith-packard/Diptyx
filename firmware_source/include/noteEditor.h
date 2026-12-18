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
#include <string>
#include <vector>

#include "bluetooth.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "note.h"
#include "softKeyboard.h"

// What the editor is asked to do, by whichever keyboard: type a character, or a command.
// Each source translates its own keys, so the editor does not know where they came from: a
// Bluetooth keyboard its usages and modifiers, the soft keyboard its keys.
struct EditorInput {
    enum Command : uint8_t {
        TYPE, ENTER, BACKSPACE, DELETE, LEFT, RIGHT, UP, DOWN, HOME, END, PAGE_UP, PAGE_DOWN, TAB,
        MENU, BOLD, ITALIC, ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT, JUSTIFY, LARGER, SMALLER,
        SPACING_1, SPACING_15, SPACING_2, INDENT_MORE, INDENT_LESS, PARAGRAPH_STYLE, SELECT_ALL, CUT, COPY, PASTE,
        UNDO, REDO, SAVE, CLOSE, OPEN_MENU, NONE
    };
    Command command = NONE;
    int character = 0;   // the code point TYPE types, or the letter of the menu OPEN_MENU opens
    int value = 0;       // the paragraph style PARAGRAPH_STYLE sets
    bool word = false;   // by word, or to the note's start or end, as Ctrl moves
    bool extend = false; // extending the selection, as Shift moves
};

// Writes notes: typing, moving the cursor, selecting, cutting, copying, pasting, undoing, and
// formatting characters (bold, italic, font, size) and paragraphs (style, alignment, line
// spacing, indent), with a word processor's shortcuts or from its menus. The menus are a
// menu bar, File, Edit, and Format, as graphical word processors have, drawn on the right
// page: tapping Alt, Alt with a menu's letter, Escape, the joystick's center, or
// the soft keyboard's Menu key open them; the arrows or buttons move through them, and an
// item's underlined letter chooses it. Each item shows its shortcut, so the menus teach them.
// Typing comes from a Bluetooth keyboard when one is connected, and otherwise from the soft
// keyboard, drawn at the bottom of the pages and typed with the device's buttons. The note
// is laid out across the two pages, the spread holding the cursor shown, and saved a few
// seconds after typing pauses, as it closes, and before standby.
//
// Bluetooth's keys arrive from its task and queue; the main loop takes them all, then draws
// once, so typing never waits for the panels.
class NoteEditor {
public:
    static NoteEditor &instance();
    // Called with the plain text of what is cut or copied, paragraphs on lines of their own,
    // where something wants it: the simulator puts it on the computer's clipboard.
    static void (*copied)(const std::string &text);

    // Open a note, or a new one when path is empty; false if it cannot be read.
    bool open(const std::string &path);
    bool isOpen() const { return opened; }
    // Save, close, and return to the notes menu.
    void close();
    // Take a key, from the main loop's input events: all of them while a note is open.
    // Returns false when no note is open. Escape (or AC Home or Back) closes the menus if
    // open, else ends the selection, else closes the note.
    bool takeKey(const Bluetooth::KeyEvent &event);
    // Take a character typed on the soft keyboard; false when no note is open.
    bool takeText(int character);
    // From the main loop: repeat a held key, save after a pause, and draw what changed.
    // Returns whether anything happened, which counts as using the device.
    bool poll();
    // Whether a key is held, which repeats, so the main loop comes back quickly.
    bool keyHeld() const { return opened && held.usage; }
    // When the note is next due to be saved (esp_timer time), or INT64_MAX.
    int64_t saveDue() const;
    // When the drafts typed are next due to be finished in gray (esp_timer time), or
    // INT64_MAX.
    int64_t finishDue() const { return opened && drafting ? finishAt : INT64_MAX; }
    // A button of the device's own: Up and Down move between lines, Left and Right between
    // characters, and Center opens the menu.
    void button(gpio_num_t pin);
    // Draw the spread again, as after a notice covered it.
    void redraw();
    // Draw the note as it now is, if a draw is owed (see Device::deferDraws).
    void drawOwed();
    void dropOwed() { owed = false; }
    // Save now, if anything changed.
    void save();
    // Console lines that type into the open note, for testing without a keyboard: "type TEXT"
    // types characters, and "key NAME" presses a key, such as "key enter" or "key ctrl+b".
    void console(const char *line);
    // The note as the console's "screen" line gives it: its title, the cursor, the cursor's
    // paragraph and its style, the page, and the menu when it is open.
    std::string screenJson();

private:
    NoteEditor();
    struct Line {
        int paragraph;
        int start, next;  // its characters, through the space a break follows, if any
        int width;        // drawn, without that space
        int spaces;       // spaces that justified text widens
        int y, height, baseline;
        int page;
        bool last;        // a paragraph's last line, which justified text leaves as it is
    };
    struct MenuItem;
    // The note as it was before an edit, to undo it.
    struct Snapshot {
        std::vector<NoteParagraph> paragraphs;
        std::vector<std::string> fonts;
        int paragraph, position;
    };
    enum EditKind { MOVING, TYPING, OTHER };
    void remember(EditKind kind);
    void restore(std::vector<Snapshot> &from, std::vector<Snapshot> &to);
    // The selection, from its start to its end, whichever way it was made; false if none.
    bool selection(int &startParagraph, int &start, int &endParagraph, int &end) const;
    bool selected(int paragraph, int position) const;
    void deleteSelection();
    std::vector<NoteParagraph> copySelection() const;
    void paste();
    // Change the formatting of the selected characters, or of what is typed next.
    template <typename F> void format(F change);
    // Change the style of the paragraphs the selection touches, or the cursor's.
    template <typename F> void formatParagraphs(F change);

    static EditorInput translate(const Bluetooth::KeyEvent &event);
    void input(const EditorInput &in);
    void menuInput(const EditorInput &in);
    int pageBottom(int page) const;  // where text ends on a page, the soft keyboard above it
    void edited();
    void layout();
    void layoutParagraph(int paragraph, std::vector<Line> &out);
    int lineOf(int paragraph, int position) const;
    int xOf(const Line &line, int position) const;
    int positionAt(const Line &line, int x) const;
    int lineX(const Line &line) const;  // where a line's text starts
    void moveVertically(int lines);
    void insert(int codePoint);
    void erase(bool forward);
    void split();
    std::vector<MenuItem> menuItems(int menu);
    void openMenu(int menu);
    void activate(const MenuItem &item);
    void drawFormatBar(int page);
    // Draw the note, or, while the main loop acts on input, owe it.
    void draw();
    void show();
    bool owed = false;
    // Changes on the spread shown are drawn as drafts, in black and white (Epd::draftPicture),
    // and finished in gray once typing pauses (finishAt), the panels then powered down.
    bool drafting = false;
    int64_t finishAt = 0;
    void finishDrafts();
    void drawMenu(unsigned char *page);  // the menu bar and the open menu, filling the page
    int menuRows() const;
    void fontItems(std::vector<MenuItem> &items, uint32_t shown, int group);
    void deleteNote();

    bool opened = false;
    Note note;
    int paragraph = 0, position = 0;  // the cursor: before position's character
    int goalX = -1;                   // where moving up and down aims, kept between moves
    uint32_t typing = 0;              // the CharFormat typed characters take
    std::vector<Line> lines;
    int pages = 1;
    bool dirty = false, unsaved = false;
    int64_t lastEdit = 0;
    bool keyed = false;   // a key changed something since the last poll
    Bluetooth::KeyEvent held = {};
    int64_t heldSince = 0, lastRepeat = 0;
    int shownSpread = -1;
    unsigned char *shown[2] = {};     // the pages as last sent to the panels
    bool menuOpen = false;
    std::vector<int> menuPath;        // the open menu, and the submenus opened from it
    std::vector<int> menuSelected;    // the item highlighted in each
    bool onBar = false;               // whether the menu bar itself is highlighted, to close the menus
    bool deleteArmed = false;         // "Delete note" was chosen once, and is chosen again
    bool altArmed = false;
    bool confirmDelete = false;
    bool selecting = false;           // whether there is a selection, from the anchor to the cursor
    int anchorParagraph = 0, anchorPosition = 0;
    std::vector<Snapshot> undos, redos;
    EditKind lastEdit_ = MOVING;
    SoftKeyboard *soft = nullptr;     // drawn while no Bluetooth keyboard is connected
    bool softShown = false;
};
