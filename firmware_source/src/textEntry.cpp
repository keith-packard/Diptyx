#include "textEntry.h"
#include <ctype.h>
#include <string.h>
#include <algorithm>
#include "UIElements.h"
#include "device.h"

static const int MARGIN = 16;  // pixels around the keys and the text

TextEntry::TextEntry(Renderer *renderer, unsigned char *leftPage, unsigned char *rightPage,
                     std::string title, std::string prompt, std::string initial)
    : renderer(renderer), leftPage(leftPage), rightPage(rightPage), title(std::move(title)), prompt(std::move(prompt)),
      typed(std::move(initial))
{
    cursor = typed.size();
    // Text to start from, such as a saved password, is usually used as it is: start on Done.
    if (!typed.empty()) {
        std::vector<Row> keyRows = rows();
        row = keyRows.size() - 1;
        column = keyRows[row].keys.size() - 1;
    }
}

// A row of character keys, each width wide, after an indent.
static TextEntry::Row characters(const char *keys, int width = 10, int indent = 0)
{
    TextEntry::Row row{indent, {}, 5};
    for (const char *k = keys; *k; k++) row.keys.push_back({std::string(1, *k), TextEntry::Kind::Character, width, 0});
    return row;
}

// The iPhone's layouts. Its letters have rows of ten, nine, and seven keys, the last
// between Shift and Delete; "123" has digits and common symbols, and "#+=" the rest, with
// the backquote where iOS has currency signs and a bullet, so that every printable ASCII
// character can be typed.
std::vector<TextEntry::Row> TextEntry::rows() const
{
    std::vector<Row> rows;
    Key del{"delete", Kind::Delete, 15, 0};
    if (layout == LETTERS) {
        bool upper = shift != LOWER;
        auto letters = [&](const char *keys, int indent) {
            Row row = characters(keys, 10, indent);
            if (upper) for (Key &key : row.keys) key.label[0] = toupper((unsigned char)key.label[0]);
            return row;
        };
        rows.push_back(letters("qwertyuiop", 0));
        rows.push_back(letters("asdfghjkl", 5));
        Row third = letters("zxcvbnm", 0);
        third.keys.insert(third.keys.begin(), {shift == LOCKED ? "CAPS" : upper ? "SHIFT" : "shift", Kind::Shift, 15, 0});
        third.keys.push_back(del);
        third.split = 4;
        rows.push_back(third);
    }
    else {
        rows.push_back(characters(layout == NUMBERS ? "1234567890" : "[]{}#%^*+="));
        rows.push_back(layout == NUMBERS ? characters("-/:;()$&@\"") : characters("_\\|~<>`", 10, 15));
        if (layout == SYMBOLS) rows.back().split = 3;
        Row third = characters(".,?!'", 14);
        third.keys.insert(third.keys.begin(), {layout == NUMBERS ? "#+=" : "123", Kind::Layout, 15, layout == NUMBERS ? SYMBOLS : NUMBERS});
        third.keys.push_back(del);
        third.split = 3;
        rows.push_back(third);
    }
    rows.push_back({0, {{layout == LETTERS ? "123" : "ABC", Kind::Layout, 15, layout == LETTERS ? NUMBERS : LETTERS},
                        {"Cancel", Kind::Cancel, 15, 0},
                        {"←", Kind::Back, 10, 0},
                        {"space", Kind::Space, 30, 0},
                        {"→", Kind::Forward, 10, 0},
                        {"Done", Kind::Done, 20, 0}}, 3});
    return rows;
}

// Keys are square, 2.5 em on a side where an em is the menu text size, half an em apart.
// A key w tenths of a letter key wide spans w / 10 keys and the gaps between them.
static TextEntry::KeySize keySize(const MenuMetrics &m)
{
    return {m.pixels * 5 / 2, m.pixels / 2};
}

// A row of ten keys, the widest, fits on the left page unless the menu text is large.
bool TextEntry::spread() const
{
    MenuMetrics m = menuMetrics(renderer);
    return keySize(m).width(100) > EPD_HEIGHT - 2 * MARGIN;
}

// The keys rise from the bottom of the page, next to the buttons that drive them, over
// what the page showed. Above them, centered between them and the page's title, a framed
// box holds the title, the prompt, and the box holding what has been typed. When these do
// not fit, keys and gaps shrink together. y grows up the page.
TextEntry::Panel TextEntry::panel() const
{
    MenuMetrics m = menuMetrics(renderer);
    Panel p;
    p.size = keySize(m);
    p.prompt = renderer->wrapUiText(prompt, false, m.pixels, EPD_HEIGHT - 4 * MARGIN);
    int rowCount = rows().size();
    p.boxHeight = m.titleAscent + m.titleDescent + 2 * m.pad;
    int dialog = MARGIN + (1 + p.prompt.size()) * m.line + m.pixels / 2 + p.boxHeight + MARGIN;
    int room = EPD_WIDTH - m.titleHeight - dialog - 2 * MARGIN;
    int needed = rowCount * (p.size.key + p.size.gap) - p.size.gap;
    if (needed > room) p.size = {p.size.key * room / needed, p.size.gap * room / needed};
    p.keysTop = MARGIN + rowCount * (p.size.key + p.size.gap) - p.size.gap;
    p.top = p.keysTop + MARGIN;
    int below = (EPD_WIDTH - m.titleHeight - p.top - dialog) / 2;
    p.dialogBottom = p.top + std::max(MARGIN / 2, below);
    p.dialogTop = p.dialogBottom + dialog;
    p.boxBottom = p.dialogBottom + MARGIN;
    return p;
}

// Where each key is drawn: on the left page, centered, or across both pages, each row
// split at the hinge with its halves against it.
std::vector<std::vector<TextEntry::Place>> TextEntry::places(const std::vector<Row> &keyRows) const
{
    Panel p = panel();
    KeySize size = p.size;
    int rowCount = keyRows.size();
    bool both = spread();
    std::vector<std::vector<Place>> placed(rowCount);
    for (int r = 0; r < rowCount; r++) {
        const Row &row = keyRows[r];
        int y = p.keysTop - (r + 1) * size.key - r * size.gap;
        if (!both) {
            int x = (EPD_HEIGHT - size.width(100)) / 2 + row.indent * (size.key + size.gap) / 10;
            for (const Key &key : row.keys) {
                placed[r].push_back({false, x, y, size.width(key.width), size.key});
                x += size.width(key.width) + size.gap;
            }
            continue;
        }
        // The left half ends at the left page's inner margin, and the right half begins at
        // the right page's.
        int leftWidth = -size.gap;
        for (int k = 0; k < row.split; k++) leftWidth += size.width(row.keys[k].width) + size.gap;
        int x = EPD_HEIGHT - MARGIN - leftWidth;
        for (int k = 0; k < (int)row.keys.size(); k++) {
            if (k == row.split) x = MARGIN;
            int width = size.width(row.keys[k].width);
            placed[r].push_back({k >= row.split, x, y, width, size.key});
            x += width + size.gap;
        }
    }
    return placed;
}

// The keyboard's ground, white under a rule, and the text's framed box, over what each
// page showed.
void TextEntry::drawGround(const Panel &p)
{
    memcpy(leftPage, leftUnder.data(), leftUnder.size());
    renderer->framebuffer = leftPage;
    renderer->drawRectangle(0, 0, EPD_HEIGHT, p.top, false);
    renderer->drawRectangle(0, p.top, EPD_HEIGHT, 2, true);
    int x = MARGIN / 2, width = EPD_HEIGHT - MARGIN;
    renderer->drawRectangle(x - 4, p.dialogBottom - 4, width + 8, p.dialogTop - p.dialogBottom + 8, false);
    renderer->drawRectangle(x, p.dialogBottom, width, p.dialogTop - p.dialogBottom, true);
    renderer->drawRectangle(x + 2, p.dialogBottom + 2, width - 4, p.dialogTop - p.dialogBottom - 4, false);
    if (spread()) {
        memcpy(rightPage, rightUnder.data(), rightUnder.size());
        renderer->framebuffer = rightPage;
        renderer->drawRectangle(0, 0, EPD_HEIGHT, p.top, false);
        renderer->drawRectangle(0, p.top, EPD_HEIGHT, 2, true);
    }
}

// The title, the prompt, and the box holding what has been typed.
void TextEntry::drawText(const Panel &p)
{
    MenuMetrics m = menuMetrics(renderer);
    int width = EPD_HEIGHT - 4 * MARGIN;
    renderer->framebuffer = leftPage;
    int baseline = p.dialogTop - MARGIN - m.ascent;
    renderer->drawUiText(2 * MARGIN, baseline, renderer->fitUiText(title, true, m.pixels, width), m.pixels, true);
    for (const std::string &line : p.prompt) {
        baseline -= m.line;
        renderer->drawUiText(2 * MARGIN, baseline, line, m.pixels, false);
    }
    // The box shows the end of the text when all of it does not fit.
    renderer->drawRectangle(2 * MARGIN, p.boxBottom, width, p.boxHeight, true);
    renderer->drawRectangle(2 * MARGIN + 2, p.boxBottom + 2, width - 4, p.boxHeight - 4, false);
    // The text shown starts early enough to keep the insertion point in the box, and the
    // insertion point is a bar between characters.
    int room = width - 2 * m.pad - 8;
    size_t start = 0;
    while (start < cursor && renderer->uiTextWidth(typed.substr(start, cursor - start), false, m.titlePixels) > room) start++;
    std::string shown = typed.substr(start);
    while (!shown.empty() && renderer->uiTextWidth(shown, false, m.titlePixels) > room) shown.pop_back();
    int x = 2 * MARGIN + m.pad + 4;
    baseline = p.boxBottom + m.pad + m.titleDescent;
    renderer->drawUiText(x, baseline, shown, m.titlePixels, false);
    int bar = x + renderer->uiTextWidth(typed.substr(start, cursor - start), false, m.titlePixels);
    renderer->drawRectangle(bar - 1, baseline - m.titleDescent, 2, m.titleAscent + m.titleDescent, true);
}

// The keys, each a box with its label centered, the highlighted one inverted.
void TextEntry::drawKeys()
{
    MenuMetrics m = menuMetrics(renderer);
    std::vector<Row> keyRows = rows();
    auto placed = places(keyRows);
    for (int r = 0; r < (int)keyRows.size(); r++) {
        for (int c = 0; c < (int)keyRows[r].keys.size(); c++) {
            const Key &key = keyRows[r].keys[c];
            const Place &p = placed[r][c];
            renderer->framebuffer = p.right ? rightPage : leftPage;
            bool selected = r == row && c == column;
            renderer->drawRectangle(p.x, p.y, p.width, p.height, true);
            if (!selected) renderer->drawRectangle(p.x + 2, p.y + 2, p.width - 4, p.height - 4, false);
            bool character = key.kind == Kind::Character;
            int pixels = character ? m.titlePixels : m.pixels;
            int ascent = character ? m.titleAscent : m.ascent;
            std::string label = renderer->fitUiText(key.label, character, pixels, p.width - 6);
            int labelWidth = renderer->uiTextWidth(label, character, pixels);
            renderer->drawUiText(p.x + (p.width - labelWidth) / 2, p.y + (p.height - ascent) / 2, label, pixels,
                                 character, !selected);
        }
    }
}

// Draw the panel over what the pages showed, and send the pages that changed: the left
// page holds the text and the keyboard, and the right page, when spread, half the keys.
// These are partial updates, however many, with no full refresh, as for an open picker.
void TextEntry::redraw(bool text, bool keys)
{
    Panel p = panel();
    drawGround(p);
    drawText(p);
    drawKeys();
    renderer->framebuffer = leftPage;
    renderer->epd.deferFullRefresh = true;
    renderer->epd.DisplayPicturePartial(true, leftPage, 0, 0, EPD_HEIGHT, EPD_WIDTH);
    if (keys && spread()) renderer->epd.DisplayPicturePartial(false, rightPage, 0, 0, EPD_HEIGHT, EPD_WIDTH);
    renderer->epd.deferFullRefresh = false;
}

// The panel rises over the page as it is, keeping a copy of the page to draw it on.
void TextEntry::show()
{
    leftUnder.assign(leftPage, leftPage + EPD_WIDTH * EPD_HEIGHT / 8);
    rightUnder.assign(rightPage, rightPage + EPD_WIDTH * EPD_HEIGHT / 8);
    redraw(true, true);
}

// After a repeat, redraw with the cleanup table, restoring what the fast updates left faint.
void TextEntry::cleanup()
{
    renderer->epd.cleanupPartial = true;
    redraw(true, true);
    renderer->epd.cleanupPartial = false;
}

void TextEntry::updateText()
{
    redraw(true, false);
}

void TextEntry::updateKeys()
{
    redraw(false, true);
}

// Move the highlight, wrapping around the row or the rows. Moving to another row selects
// the key nearest the middle of the highlighted one, across both pages. A held button
// repeats with the fast waveform, as in a long list, and along a row skips up to three
// keys a step as the repeat goes on.
TextEntry::Outcome TextEntry::move(int rowStep, int columnStep)
{
    static const int KEYS = 40; // about as many as a layout has
    int steps = std::min(3, Device::getInstance().listSteps(KEYS));
    columnStep *= steps;
    std::vector<Row> keyRows = rows();
    if (rowStep) {
        auto placed = places(keyRows);
        auto middle = [](const Place &p) { return (p.right ? EPD_HEIGHT : 0) + p.x + p.width / 2; };
        int from = middle(placed[row][column]);
        row = (row + rowStep + (int)keyRows.size()) % (int)keyRows.size();
        int best = 0;
        for (int c = 1; c < (int)placed[row].size(); c++)
            if (abs(middle(placed[row][c]) - from) < abs(middle(placed[row][best]) - from)) best = c;
        column = best;
    }
    int count = keyRows[row].keys.size();
    column = (column + columnStep + count) % count;
    updateKeys();
    return Outcome::Typing;
}

TextEntry::Outcome TextEntry::up() { return move(-1, 0); }
TextEntry::Outcome TextEntry::down() { return move(1, 0); }
TextEntry::Outcome TextEntry::left() { return move(0, -1); }
TextEntry::Outcome TextEntry::right() { return move(0, 1); }

TextEntry::Outcome TextEntry::press()
{
    const Key key = rows()[row].keys[column];
    switch (key.kind) {
    case Kind::Character:
        typed.insert(cursor, key.label);
        cursor += key.label.size();
        // As on the iPhone, Shift capitalizes one letter unless it is locked.
        if (shift == ONCE) {
            shift = LOWER;
            updateKeys();
        }
        updateText();
        return Outcome::Typing;
    case Kind::Shift:
        shift = shift == LOWER ? ONCE : shift == ONCE ? LOCKED : LOWER;
        updateKeys();
        return Outcome::Typing;
    case Kind::Layout:
        layout = (Layout)key.layout;
        column = std::min(column, (int)rows()[row].keys.size() - 1);
        updateKeys();
        return Outcome::Typing;
    case Kind::Space:
        typed.insert(cursor++, 1, ' ');
        updateText();
        return Outcome::Typing;
    case Kind::Delete:
        if (cursor > 0) typed.erase(--cursor, 1);
        updateText();
        return Outcome::Typing;
    case Kind::Back:
        if (cursor > 0) cursor--;
        updateText();
        return Outcome::Typing;
    case Kind::Forward:
        if (cursor < typed.size()) cursor++;
        updateText();
        return Outcome::Typing;
    case Kind::Cancel:
        return Outcome::Cancelled;
    default:
        return Outcome::Done;
    }
}
