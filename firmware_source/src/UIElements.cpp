#include <cmath>
#include <cwctype>
#include "UIElements.h"
#include "device.h"
#include "engravings.h"
#include "menuTitle.h"
#include <algorithm>
#include <strings.h>
#include "esp_log.h"

// Menus are laid out in the interface font at the menu text size. Each item has a line for
// its name and one for each description, rules separate the items, and the selected item is
// inverted. y grows up the page, and an item is drawn above the y it is given.
MenuMetrics menuMetrics(Renderer *renderer)
{
    MenuMetrics m;
    m.pixels = renderer->uiPixels();
    renderer->fontHandler.uiLineMetrics(m.pixels, m.ascent, m.descent, m.line);
    m.descent = -m.descent;
    m.pad = std::max(2, m.pixels / 3);
    m.titlePixels = m.pixels * 3 / 2;
    int titleAscent, titleDescent, titleLine;
    renderer->fontHandler.uiLineMetrics(m.titlePixels, titleAscent, titleDescent, titleLine);
    m.titleAscent = titleAscent;
    m.titleDescent = -titleDescent;
    m.titleHeight = titleLine + 2 * m.pad;
    m.statusTop = renderer->menuStatusHeight();
    return m;
}

// Returns the text, shortened with an ellipsis if needed to fit a width. Menus' own text should
// always fit at the default menu font and size, so each text shortened is logged once, for a
// test to catch (book titles and file names may legitimately be long).
static std::string fitText(Renderer *renderer, std::string text, bool bold, int pixels, int width)
{
    if (renderer->uiTextWidth(text, bold, pixels) <= width) return text;
    // The texts logged, by their hashes, the last 32: a set of the texts themselves kept every
    // long title the menus had shown, for as long as the firmware ran.
    static uint32_t logged[32];
    static unsigned nextLogged = 0;
    uint32_t hash = 2166136261u;   // FNV-1a
    for (unsigned char c : text) hash = (hash ^ c) * 16777619u;
    if (std::find(std::begin(logged), std::end(logged), hash) == std::end(logged)) {
        logged[nextLogged++ % 32] = hash;
        ESP_LOGW("menu", "shortened to fit: %s", text.c_str());
    }
    while (!text.empty() && renderer->uiTextWidth(text + "…", bold, pixels) > width) {
        while (!text.empty() && (text.back() & 0xC0) == 0x80) text.pop_back();
        if (!text.empty()) text.pop_back();
    }
    return text + "…";
}

static const int MENU_SIDE = boardPixels(8); // pixels between the page edge and an item
static const int MENU_GAP = boardPixels(2);  // pixels between a rule and a highlighted item

int UIElement::textLines() const
{
    return 1 + !elementDescription.empty() + !elementExtraDescription.empty();
}

int UIElement::getElementHeight() const
{
    MenuMetrics m = menuMetrics(renderer);
    return textLines() * m.line + 2 * m.pad;
}

// Draws an item's lines, the name in bold, inverted when highlighted. The reserve is the
// width kept free at the right of every line for a value or a mark.
void UIElement::drawLines(int y, bool highlight, const std::vector<std::string> &lines, int reserve)
{
    MenuMetrics m = menuMetrics(renderer);
    int height = getElementHeight();
    // The highlight is inset so the rules above and below stay distinct from it.
    if (highlight) renderer->drawUiRectangle(MENU_SIDE, y + MENU_GAP, EPD_HEIGHT - 2 * MENU_SIDE, height - 2 * MENU_GAP, true);
    int baseline = y + height - m.pad - m.ascent;
    int x = MENU_SIDE + m.pad;
    for (size_t i = 0; i < lines.size(); i++) {
        if (lines[i].empty()) continue;
        int width = EPD_HEIGHT - MENU_SIDE - m.pad - x - reserve;
        renderer->drawUiText(x, baseline, fitText(renderer, lines[i], i == 0, m.pixels, width), m.pixels, i == 0, !highlight);
        baseline -= m.line;
    }
}

// Draws ❭ at the right of an item that leads somewhere, centered on its height.
void UIElement::drawOpenMark(int y, bool highlight)
{
    MenuMetrics m = menuMetrics(renderer);
    int x = EPD_HEIGHT - MENU_SIDE - m.pad - renderer->uiTextWidth("❭", false, m.pixels);
    renderer->drawUiCharacter(x, y + getElementHeight() / 2 - m.ascent / 2, 0x276D, m.pixels, false, !highlight);
}

static int openMarkWidth(Renderer *renderer, const MenuMetrics &m)
{
    return renderer->uiTextWidth("❭", false, m.pixels) + m.pad;
}

// The menu is drawn into the renderer's framebuffer, the left page. Given the right page,
// the items continue there, in the same rows as on the left.
// The end of a column of items beginning at first: items fill a page between the title and
// the bottom, leaving a row above for ⌃ and one below for ⌄ and, but in the main menu, ↩.
// The creature standing beside a menu's title, by its heading in English (art/vignettes.5c's
// titles), whatever language shows it; -1 for a menu without one.
static int titleCreature(const char *title)
{
    static const struct {
        const char *title;
        Art::Creature creature;
    } pairs[] = {
        {"library", Art::SQUIRREL},       {"book settings", Art::HEDGEHOG},  {"settings", Art::BADGER},
        {"device settings", Art::BADGER}, {"e-ink settings", Art::MOLE},     {"catalog", Art::MOLE},
        {"network libraries", Art::RABBIT}, {"wi-fi", Art::RABBIT},          {"saved networks", Art::RABBIT},
        {"join a network", Art::RABBIT},  {"bluetooth", Art::WREN},          {"notes", Art::WREN},
    };
    if (title)
        for (const auto &pair : pairs)
            if (strcmp(title, pair.title) == 0) return pair.creature;
    return -1;
}

// The picture on a menu's otherwise empty right page: for a menu with a creature by its
// title, that creature at its business, so the page shows the one beside the title; else the
// menu's own.
static const Engraving *menuInset(const char *title, const Engraving *own)
{
    switch (titleCreature(title)) {
    case Art::SQUIRREL: return &menu_inset;      // reading
    case Art::HEDGEHOG: return &hedgehog_inset;  // reading at its stump
    case Art::BADGER: return &settings_inset;    // at its press
    case Art::MOLE: return &mole_inset;          // at its type case
    case Art::RABBIT: return &library_inset;     // the librarian
    case Art::WREN: return &notice_inset;        // bringing a letter
    default: return own;
    }
}

int MenuElement::titleBand(const MenuMetrics &m) const
{
    return m.statusTop + m.titleHeight + (subtitle.empty() ? 0 : m.line);
}

int MenuElement::columnEnd(int first, const MenuMetrics &m)
{
    int top = EPD_WIDTH - titleBand(m) - m.line;
    int bottom = elementName != "Diptyx E-reader" ? m.titleHeight : m.line;
    int used = 0, end = first;
    while (end < (int)children.size() && (end == first || used + children[end]->getElementHeight() + 1 <= top - bottom)) {
        used += children[end]->getElementHeight() + 1;
        end++;
    }
    return end;
}

int MenuElement::spreadsNeeded()
{
    MenuMetrics m = menuMetrics(renderer);
    int spreads = 0;
    for (int first = 0; first < (int)children.size(); spreads++)
        for (int c = 0; c < BOARD_PAGES; c++) first = columnEnd(first, m);
    return spreads;
}

void MenuElement::renderElement(unsigned char *rightPage)
{
    unsigned char *leftPage = renderer->framebuffer;
    renderer->clearScreenBuffer();
    if (rightPage) renderer->clearScreenBuffer(rightPage);
    rows.clear();
    drawnSelection = -1;
    // A spread begins on the page its language reads first: the right, in a right-to-left
    // interface, the items going on to the left, as the pages of a book in its script do.
    unsigned char *firstPage = leftPage, *secondPage = rightPage;
    if (rightPage && renderer->mirroring()) std::swap(firstPage, secondPage);
    renderer->framebuffer = firstPage;
    MenuMetrics m = menuMetrics(renderer);

    // The title is centered. Except in the main menu, ↩ at the bottom left labels the left
    // page button, which goes back; mirrored, ↪ at the bottom right labels the right one.
    int titleBaseline = EPD_WIDTH - m.statusTop - m.pad - m.titleAscent;
    bool back = elementName != "Diptyx E-reader";
    if (back) renderer->drawUiCharacter(MENU_SIDE + m.pad, m.pad + m.titleDescent, renderer->mirroring() ? 0x21AA : 0x21A9, m.titlePixels, false);
    // The title spans the page at the title size if it fits, else at the text size,
    // shortened if it still does not fit (below, for each kind of menu). The
    // main menu's is the logo on one line, centered in the title's band: the larger
    // only when it is at most a quarter taller than the title's text, so the logo grows with
    // the menu text size rather than with the panel's density.
    int titleWidth = EPD_HEIGHT - 2 * MENU_SIDE;
    if (!back) {
        // The logo's letters take its top 60 of 72 units; below them hangs the dormouse's
        // tail (art/logo.5c's line_after), so the letters are what is centered and compared.
        auto letters = [](Art::Picture logo) { return Art::height(logo) * 60 / 72; };
        Art::Picture logo = letters(Art::LOGO_LINE) * 4 <= m.titlePixels * 5 ? Art::LOGO_LINE : Art::LOGO_LINE_SMALL;
        int band = EPD_WIDTH - m.statusTop;   // the band's top
        renderer->drawPicture(logo, (EPD_HEIGHT - Art::width(logo)) / 2, band - (m.titleHeight - letters(logo)) / 2);
    }
    // A titled menu's heading is a picture of it set in the titles' face, made once and kept
    // on the card (menuTitle.h), so drawing the menu opens no face for it. A menu named for
    // what it holds (an author, a folder, a catalog) is headed by its name in the interface's
    // bold, as the menus' text is: names are many, and each would make a picture.
    MenuTitle heading;
    bool titled = back && title;
    if (back && !titled) {
        std::string name = shownName();
        int titlePixels = renderer->uiTextWidth(name, true, m.titlePixels) <= titleWidth ? m.titlePixels : m.pixels;
        std::string shown = fitText(renderer, name, true, titlePixels, titleWidth);
        renderer->drawUiText((EPD_HEIGHT - renderer->uiTextWidth(shown, true, titlePixels)) / 2, titleBaseline, shown,
                             titlePixels, true);
    } else if (titled) {
        // Its creature stands after the word, a third of an em from it, its feet on the
        // baseline, word and creature centered together; in a right-to-left interface, before
        // the word, facing it. The larger creature, by the logo's rule, with larger text.
        int creature = titleCreature(title);
        Art::Picture picture = Art::TITLES;
        int pictureWidth = 0, gap = 0;
        if (creature >= 0) {
            bool mirrored = renderer->mirroring();
            // The large picture once the title is nearer the size it is drawn for.
            picture = Art::title(Art::Creature(creature), mirrored,
                                 m.titlePixels * 2 >= BOARD_TITLE_EM_SMALL + BOARD_TITLE_EM_LARGE);
            pictureWidth = Art::width(picture);
            gap = m.titlePixels / 3;
        }
        int textRoom = titleWidth - pictureWidth - gap;
        if (menuTitle(*renderer, shownTitle(), m.titlePixels, m.pixels, textRoom, heading)) {
            int left = (EPD_HEIGHT - heading.width - gap - pictureWidth) / 2;
            bool before = renderer->mirroring();
            int textLeft = before ? left + pictureWidth + gap : left;
            renderer->drawPicture(heading.picture, textLeft - heading.margin, titleBaseline + heading.ascent - 1);
            if (pictureWidth)
                renderer->drawPicture(picture, before ? left : left + heading.width + gap, titleBaseline + Art::height(picture) - 1);
        }
    }
    if (!subtitle.empty()) {
        std::string line = fitText(renderer, subtitle, false, m.pixels, titleWidth);
        renderer->drawUiText((EPD_HEIGHT - renderer->uiTextWidth(line, false, m.pixels)) / 2,
                             EPD_WIDTH - m.statusTop - m.titleHeight - m.ascent, line, m.pixels, false);
    }

    if(selectedChildIndex<0) selectedChildIndex=0;
    if(children.size()==0) {
        // An empty menu, such as Favorite Books before any are chosen, shows only the inset
        // on the right page.
        if (rightPage) {
            renderer->framebuffer = secondPage;
            renderer->drawInset(menuInset(title, inset));
        }
        renderer->framebuffer = leftPage;
        return;
    }
    if(selectedChildIndex>=(int)children.size()) selectedChildIndex=children.size()-1;

    // Items fill pages between the title and the bottom, in one column or two, each page
    // leaving a row above for ⌃ and one below for ⌄ and ↩. Find the page holding the
    // selected item.
    int top = EPD_WIDTH - titleBand(m) - m.line;
    int bottom = back ? m.titleHeight : m.line;
    int columns = rightPage ? 2 : 1;
    auto fill = [&](int first) { return columnEnd(first, m); };
    std::vector<int> breaks; // where each column of the page starts, then where the page ends
    int start = 0, spread = 0;
    pageStarts.clear();
    while (true) {
        pageStarts.push_back(start);
        breaks.assign(1, start);
        for (int c = 0; c < columns; c++) breaks.push_back(fill(breaks.back()));
        if (selectedChildIndex < breaks.back() || breaks.back() >= (int)children.size()) break;
        start = breaks.back();
        spread++;
    }
    int end = breaks.back();

    // Across a spread, the right page's title band holds guide words (the first and last
    // items drawn) and which spread of how many this is. A menu that fits one spread shows
    // its number of items instead.
    if (rightPage) {
        int spreads = 0;
        for (int first = 0; first < (int)children.size(); spreads++)
            for (int c = 0; c < columns; c++) first = fill(first);
        renderer->framebuffer = secondPage;
        int baseline = EPD_WIDTH - m.titleHeight / 2 - (m.ascent - m.descent) / 2;
        std::string count = spreads > 1 ? std::to_string(spread + 1) + " / " + std::to_string(spreads)
                                        : Translation::format(Translation::ngettext("%s item", "%s items", children.size()),
                                                                              {std::to_string(children.size())});
        int countWidth = renderer->uiTextWidth(count, false, m.pixels);
        renderer->drawUiText(EPD_HEIGHT - MENU_SIDE - m.pad - countWidth, baseline, count, m.pixels, false);
        if (spreads > 1) {
            // The guide words give the range of the list's content in its order. Controls,
            // such as the library's sorting, and the favorites kept ahead of it are not entries.
            auto entry = [&](int i) { return children[i]->isEntry() ? children[i]->shownName() : std::string(); };
            std::string firstName, lastName;
            for (int i = start; i < end && firstName.empty(); i++) firstName = entry(i);
            for (int i = end - 1; i >= start && lastName.empty(); i--) lastName = entry(i);
            std::string guide = firstName == lastName ? Renderer::isolated(firstName)
                                                      : Renderer::isolated(firstName) + " – " + Renderer::isolated(lastName);
            int width = EPD_HEIGHT - 2 * MENU_SIDE - 3 * m.pad - countWidth;
            renderer->drawUiText(MENU_SIDE + m.pad, baseline, fitText(renderer, guide, true, m.pixels, width), m.pixels, true);
        }
        // When the items all fit on the left page, the right page shows a small engraving,
        // centered.
        if (breaks[1] == breaks[2]) renderer->drawInset(menuInset(title, inset));
        renderer->framebuffer = firstPage;
    }

    int arrowX = EPD_HEIGHT / 2 - renderer->uiTextWidth("⌃", false, m.pixels) / 2;
    if (start > 0) renderer->drawUiCharacter(arrowX, top + m.descent, 0x2303, m.pixels, false);

    std::vector<std::pair<int, int>> controls; // the controls drawn, and where
    for (int c = 0; c < columns; c++) {
        renderer->framebuffer = c ? secondPage : firstPage;
        int y = top;
        for (int i = breaks[c]; i < breaks[c + 1]; i++) {
            if (i > breaks[c]) {
                y -= 1;
                if (rules) renderer->drawUiRectangle(MENU_SIDE, y, EPD_HEIGHT - 2 * MENU_SIDE, 1, true); // the rule between items
            }
            y -= children[i]->getElementHeight();
            children[i]->onRight = renderer->framebuffer == rightPage;
            children[i]->renderIcon(y, selectedChildIndex == i);
            rows.push_back({children[i].get(), y, renderer->framebuffer});
            if (children[i]->getType() == UIElementType::HorizontalMenu) controls.push_back({i, y});
        }
    }
    // An open dropdown, such as the library's sorting, covers the items below it, so the
    // controls are drawn again over them.
    for (auto [i, y] : controls) {
        renderer->framebuffer = children[i]->onRight ? rightPage : leftPage;
        children[i]->renderIcon(y, selectedChildIndex == i);
    }
    if (end < (int)children.size()) renderer->drawUiCharacter(arrowX, bottom / 2 - (m.ascent - m.descent) / 2, 0x2304, m.pixels, false);

    // An open picker covers the items beside it, so it is drawn after them, on their page.
    if(children[selectedChildIndex]->getType()==UIElementType::Value)
    {
        auto value = std::static_pointer_cast<ValueElement>(children[selectedChildIndex]);
        renderer->framebuffer = value->onRight ? rightPage : leftPage;
        if(value->picker && value->selected) value->renderPicker();
    }
    renderer->framebuffer = leftPage;

    pageStart = start;
    pageEnd = end;
    drawnSelection = selectedChildIndex;
    firstElementOnPage = (selectedChildIndex==start);
    lastElementOnPage = (selectedChildIndex==end-1);
}

// Redrawing the whole menu for a move took 94 ms in the main menu on the device, and 173 in the
// library; the two rows take a fraction of it.
bool MenuElement::renderSelection(unsigned char *leftPage, unsigned char *rightPage)
{
    int from = drawnSelection, to = selectedChildIndex;
    if (from < 0 || pageStart < 0 || (int)rows.size() != pageEnd - pageStart) return false;
    if (to < pageStart || to >= pageEnd || from < pageStart || from >= pageEnd) return false;
    if (pageEnd > (int)children.size()) return false;
    for (int i = pageStart; i < pageEnd; i++) {
        const Row &row = rows[i - pageStart];
        if (row.item != children[i].get()) return false;
        if (row.page != leftPage && row.page != rightPage) return false;
        // An open dropdown or picker is drawn over the items around it.
        if (children[i]->getType() == UIElementType::HorizontalMenu) {
            auto control = std::static_pointer_cast<HorizontalMenuElement>(children[i]);
            for (auto &choice : control->children)
                if (choice->getType() == UIElementType::DropdownSub && std::static_pointer_cast<DropdownElement>(choice)->selected)
                    return false;
        }
        if (children[i]->getType() == UIElementType::Value) {
            auto value = std::static_pointer_cast<ValueElement>(children[i]);
            if (value->picker && value->selected) return false;
        }
    }
    unsigned char *framebuffer = renderer->framebuffer;
    for (int i : {from, to}) {
        if (i == from && from == to) continue;
        const Row &row = rows[i - pageStart];
        renderer->framebuffer = row.page;
        // An item draws within its own rows; the rules between items are outside them.
        renderer->drawUiRectangle(0, row.y, EPD_HEIGHT, children[i]->getElementHeight(), false);
        children[i]->renderIcon(row.y, i == to);
    }
    renderer->framebuffer = framebuffer;
    drawnSelection = to;
    firstElementOnPage = (to == pageStart);
    lastElementOnPage = (to == pageEnd - 1);
    return true;
}

// A double press of down selects the first item of the next page, or the last item on the
// last page; when the first press already moved onto a new page, it stays there. Where the
// first press started tells, as the page drawn since shows only where it ended.
void MenuElement::nextPage()
{
    if (pageStart < 0) return;
    if (stepFrom >= 0 && stepFrom < pageStart) return;
    selectedChildIndex = std::min(pageEnd, (int)children.size() - 1);
}

// A double press of up selects the first item of the previous page; when the first press
// already moved onto the previous page, it selects that page's first item.
void MenuElement::prevPage()
{
    if (pageStart < 0) return;
    if (pageStarts.size() < 2 || stepFrom >= pageEnd) selectedChildIndex = pageStart;
    else selectedChildIndex = pageStarts[pageStarts.size() - 2];
}

void MenuElement::pageDown()
{
    if (pageStart < 0) return;
    selectedChildIndex = std::min(pageEnd, (int)children.size() - 1);
}

void MenuElement::pageUp()
{
    if (pageStart < 0) return;
    // On a page's first item, the previous page's first; otherwise this page's.
    if (selectedChildIndex == pageStart && pageStarts.size() >= 2) selectedChildIndex = pageStarts[pageStarts.size() - 2];
    else selectedChildIndex = pageStart;
}

void UIElement::renderIcon(int y, bool highlight)
{
    MenuMetrics m = menuMetrics(renderer);
    drawLines(y, highlight, {shownName(), shownDescription(), shownExtra()}, openMarkWidth(renderer, m));
    if (leads()) drawOpenMark(y, highlight);
}

void MenuElement::renderIcon(int y, bool highlight)
{
    MenuMetrics m = menuMetrics(renderer);
    drawLines(y, highlight, {shownName(), shownDescription()}, openMarkWidth(renderer, m));
    drawOpenMark(y, highlight);
}

int MenuElement::textLines() const
{
    return 1 + !elementDescription.empty();
}

// Returns the reading progress, as a percentage or as page of pages. It is blank until the
// book has been paginated, which opening it does.
static std::string readingProgress(const Book *book)
{
    if (book->totalPageCount <= 0) return "";
    if (Device::getInstance().deviceSettings.showPagePercentage)
        return std::to_string(book->currentPage + 1) + "/" + std::to_string(book->totalPageCount);
    return std::to_string(100 * book->currentPage / std::max(1, book->totalPageCount - 2)) + "%";
}

// Draws the title, then its series, place, and year, as the X3's catalog shows them
// (BookHandler::detail), and the reading progress, with ❤ at the right of a favorite's title.
void BookElement::renderIcon(int y, bool highlight)
{
    MenuMetrics m = menuMetrics(renderer);
    std::string detail = BookHandler::detail(*book), progress = readingProgress(book);
    this->elementDescription = detail.empty() || progress.empty() ? detail + progress : detail + " · " + progress;
    int heart = renderer->uiTextWidth("❤", false, m.pixels) + m.pad;
    drawLines(y, highlight, {elementName, elementDescription}, openMarkWidth(renderer, m) + heart);
    if (book->favorite)
        renderer->drawUiCharacter(EPD_HEIGHT - MENU_SIDE - m.pad - openMarkWidth(renderer, m) - heart + m.pad,
                                  y + getElementHeight() - m.pad - m.ascent, 0x2764, m.pixels, false, !highlight);
    drawOpenMark(y, highlight);
}

void RecentBookElement::renderIcon(int y, bool highlight)
{
    MenuMetrics m = menuMetrics(renderer);
    this->book = Device::getInstance().bookHandler->findBookByPath(Device::getInstance().recentBookPath);
    if(book!=nullptr)
    {
        this->elementName = N_("Recently opened");
        this->elementDescription = book->title;
        this->elementExtraDescription = readingProgress(book);
    }
    else
    {
        this->elementName = N_("No recently opened books");
        this->elementDescription = "";
        this->elementExtraDescription = "";
    }
    // The heading is interface text; the title below it is the book's.
    drawLines(y, highlight, {Translation::text(elementName), elementDescription, elementExtraDescription}, openMarkWidth(renderer, m));
    if (leads()) drawOpenMark(y, highlight);
}


// Returns the width of the widest value as drawn while selected, with its < > marks.
int ValueElement::valueWidth() const
{
    MenuMetrics m = menuMetrics(renderer);
    int widest = 0;
    for(int i = 0; i < (int)valueDescriptions.size(); i++) widest = std::max(widest, renderer->uiTextWidth("< " + shownValue(i) + " >", true, m.pixels));
    return widest + m.pad;
}

int ValueElement::textLines() const
{
    return 1 + !elementDescription.empty();
}

// Draws the name and description, with the value at the right, centered on them. While the
// value is being changed in place, it is boxed and marked with < >. The value takes at most
// half the item, shortened if it is wider.
void ValueElement::renderIcon(int y, bool highlight)
{
    MenuMetrics m = menuMetrics(renderer);
    std::string valueString = shownValue(selectedValueIndex);
    if(selected && !picker)
    {
        if(selectedValueIndex > 0 || infinitescrolling==true) valueString = "< " + valueString;
        if(selectedValueIndex<values.size()-1  || infinitescrolling==true) valueString = valueString + " >";
    }
    int itemWidth = EPD_HEIGHT - 2 * MENU_SIDE - 2 * m.pad;
    valueString = fitText(renderer, valueString, true, m.pixels, itemWidth / 2);
    int stringWidth = renderer->uiTextWidth(valueString, true, m.pixels);
    drawLines(y, highlight, {shownName(), shownDescription()}, stringWidth + 2 * m.pad);

    int baseline = y + getElementHeight() / 2 - (m.ascent - m.descent) / 2; // centered on the item
    int x = EPD_HEIGHT - MENU_SIDE - m.pad - stringWidth;
    bool boxed = selected && !picker;
    if (boxed) renderer->drawUiRectangle(x - m.pad / 2, baseline - m.descent, stringWidth + m.pad, m.line, false);
    renderer->drawUiText(x, baseline, valueString, m.pixels, true, boxed || !highlight);
    int partialWidth = std::min(valueWidth(), itemWidth / 2 + m.pad);
    drawValueXPos = EPD_HEIGHT - MENU_SIDE - m.pad - partialWidth;
    drawValueYPos = baseline - m.descent;
    drawValueHeight = m.line;
}

// Draws the values around the selected one in a bordered list beside the item, centered on
// it where the page allows. ⌃ and ⌄ mark values beyond either end.
void ValueElement::renderPicker()
{
    MenuMetrics m = menuMetrics(renderer);
    const int rows = 9, rowHeight = m.line + m.pad, padding = 4;
    int count = values.size();
    int shown = std::min(rows, count);
    int first = std::max(0, std::min(selectedValueIndex - shown / 2, count - shown));
    bool above = first > 0, below = first + shown < count;

    int widest = 0;
    for(int i = 0; i < (int)valueDescriptions.size(); i++) widest = std::max(widest, renderer->uiTextWidth(shownValue(i), true, m.pixels));
    pickerWidth = widest + 4 * m.pad;
    pickerHeight = (shown + 2) * rowHeight + 2 * padding; // a row above and below for ⌃ and ⌄
    pickerX = EPD_HEIGHT - MENU_SIDE - pickerWidth;
    int top = drawValueYPos + drawValueHeight / 2 + pickerHeight / 2; // y grows up the page
    top = std::min(top, EPD_WIDTH - m.statusTop - m.titleHeight);     // below the title
    top = std::max(top, pickerHeight + padding);
    pickerY = top - pickerHeight;

    renderer->drawUiRectangle(pickerX, pickerY, pickerWidth, pickerHeight, false);
    renderer->drawPaddedBox(pickerX, pickerY, pickerWidth, pickerHeight, 2, true);
    int centerX = pickerX + pickerWidth / 2;
    int rowY = top - padding - rowHeight; // the ⌃ row; text sits on the row's baseline
    int lift = (rowHeight - m.line) / 2 + m.descent;
    if(above) renderer->drawUiCharacter(centerX - renderer->uiTextWidth("⌃", false, m.pixels) / 2, rowY + lift, 0x2303, m.pixels, false);
    for(int i = first; i < first + shown; i++)
    {
        rowY -= rowHeight;
        int x = centerX - renderer->uiTextWidth(shownValue(i), true, m.pixels) / 2;
        if(i == selectedValueIndex) renderer->drawUiRectangle(pickerX + padding, rowY, pickerWidth - 2 * padding, rowHeight, true);
        renderer->drawUiText(x, rowY + lift, shownValue(i), m.pixels, true, i != selectedValueIndex);
    }
    rowY -= rowHeight;
    if(below) renderer->drawUiCharacter(centerX - renderer->uiTextWidth("⌄", false, m.pixels) / 2, rowY + lift, 0x2304, m.pixels, false);
}

void ValueElement::writeValue()
{
    if(!this->values.empty()) *(this->valueAdress) = this->values[this->selectedValueIndex];
}

void ValueElement::ReadValue()
{
    for(int i=0;i<values.size();i++)
    {
        if(*(this->valueAdress) == this->values[i]) this->selectedValueIndex = i;
    }
}




int FontEntryElement::getElementHeight() const
{
    MenuMetrics m = menuMetrics(renderer);
    return (heading.empty() ? 1 : 2) * (m.line + 2 * m.pad);
}

void FontEntryElement::renderIcon(int y, bool highlight)
{
    MenuMetrics m = menuMetrics(renderer);
    int rowHeight = m.line + 2 * m.pad; // the name's row, at the bottom; the heading's above it
    if (!heading.empty()) {
        // The heading in its own row, set as the menu's text is in a row, a rule below it.
        renderer->drawUiText(MENU_SIDE + m.pad, y + 2 * rowHeight - m.pad - m.ascent, heading, m.pixels, false, true);
        renderer->drawUiRectangle(MENU_SIDE, y + rowHeight, EPD_HEIGHT - 2 * MENU_SIDE, 1, true);
    }
    if (highlight) renderer->drawUiRectangle(MENU_SIDE, y + MENU_GAP, EPD_HEIGHT - 2 * MENU_SIDE, rowHeight - 2 * MENU_GAP, true);
    int x = MENU_SIDE + 2 * m.pad, width = EPD_HEIGHT - MENU_SIDE - m.pad - x;
    int cap = renderer->fontHandler.uiCapHeight(m.pixels);
    // The name's capitals centered in its row, as the menu's text sits in its own.
    int baseline = y + (rowHeight - cap) / 2;
    // A card font's name is drawn from its picture, made once (opening the face) and kept.
    if (const FontHandler::NamePicture *picture = renderer->fontHandler.namePicture(family, elementName, cap)) {
        if (picture->left + picture->width <= width) {
            renderer->drawNamePicture(*picture, x, baseline, !highlight);
            return;
        }
    } else if (OutlineFont *face = renderer->fontHandler.previewFace(family, cap)) {
        int textWidth = renderer->faceTextWidth(*face, elementName);
        if (textWidth >= 0 && textWidth <= width && renderer->drawFaceText(*face, x, baseline, elementName, !highlight) >= 0)
            return;
    }
    renderer->drawUiText(x, baseline, fitText(renderer, elementName, true, m.pixels, width), m.pixels, true, !highlight);
}

// A dropdown shows its label, then the value centered in a column as wide as the widest
// value, then ▼. When selected, the values open as a list in that column, starting at the
// row's top and covering the row and the items below it.
int DropdownElement::labelWidth() const
{
    return renderer->uiTextWidth(shownName() + ":", true, menuMetrics(renderer).pixels);
}

int DropdownElement::columnWidth() const
{
    int pixels = menuMetrics(renderer).pixels;
    int widest = 0;
    for(int i = 0; i < (int)valueDescriptions.size(); i++) widest = std::max(widest, renderer->uiTextWidth(Translation::text(valueDescriptions[i]), true, pixels));
    return widest;
}

int DropdownElement::getElementWidth() const
{
    MenuMetrics m = menuMetrics(renderer);
    return labelWidth() + 2 * m.pad + columnWidth() + renderer->uiTextWidth(" ▼", true, m.pixels) + 2 * m.pad;
}

void DropdownElement::renderIcon(int y, int startX, bool highlight)
{
    MenuMetrics m = menuMetrics(renderer);
    int height = m.line + 2 * m.pad;
    int baseline = y + m.pad + m.descent;
    std::string valueString = Translation::text(valueDescriptions[selectedValueIndex]);

    bool inverted = highlight && !selected;
    if (inverted) renderer->drawUiRectangle(startX - m.pad, y, getElementWidth(), height, true);
    renderer->drawUiText(startX, baseline, shownName() + ":", m.pixels, true, !inverted);

    int columnCenter = startX + labelWidth() + 2 * m.pad + columnWidth()/2;
    if (!selected)
    {
        renderer->drawUiText(columnCenter - renderer->uiTextWidth(valueString, true, m.pixels)/2, baseline, valueString + " ▼", m.pixels, true, !inverted);
        return;
    }
    int rowHeight = m.line;
    int boxWidth = columnWidth() + 2 * m.pad;
    int boxHeight = rowHeight * values.size() + 4;
    int boxX = columnCenter - boxWidth/2;
    int boxTop = y + height;
    renderer->drawUiRectangle(boxX, boxTop - boxHeight, boxWidth, boxHeight, false);
    renderer->drawPaddedBox(boxX, boxTop - boxHeight, boxWidth, boxHeight, 2, true);
    for(int i=0;i<(int)valueDescriptions.size();i++)
    {
        int rowY = boxTop - 2 - rowHeight * (i + 1);
        int x = columnCenter - renderer->uiTextWidth(Translation::text(valueDescriptions[i]), true, m.pixels)/2;
        if (i == selectedValueIndex) renderer->drawUiRectangle(boxX + 2, rowY, boxWidth - 4, rowHeight, true);
        renderer->drawUiText(x, rowY + m.descent, Translation::text(valueDescriptions[i]), m.pixels, true, i != selectedValueIndex);
    }
}

void DropdownElement::writeValue()
{
    if(!this->values.empty()) *(this->valueAdress) = this->values[this->selectedValueIndex];
}

void DropdownElement::ReadValue()
{
    for(int i=0;i<values.size();i++)
    {
        if(*(this->valueAdress) == this->values[i]) this->selectedValueIndex = i;
    }
}

// Returns a book's title as it sorts: as the book gives it, else without a leading article.
const char *sortTitle(const Book *book)
{
    if (!book->sortTitle.empty()) return book->sortTitle.c_str();
    const char *t = book->title.c_str();
    for (const char *article : {"The ", "An ", "A "}) {
        size_t n = strlen(article);
        if (strncasecmp(t, article, n) == 0 && t[n]) return t + n;
    }
    return t;
}

const char *withoutArticle(const char *t)
{
    for (const char *article : {"The ", "An ", "A "}) {
        size_t n = strlen(article);
        if (strncasecmp(t, article, n) == 0 && t[n]) return t + n;
    }
    return t;
}

// A key as code points, in capitals, for comparing letters whatever their case.
static std::u32string foldedKey(const std::string &key)
{
    std::u32string out;
    for (size_t i = 0; i < key.size();) {
        unsigned char c = key[i];
        int length = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        char32_t code = length == 1 ? c : c & (0x7F >> length);
        for (int k = 1; k < length && i + k < key.size(); k++) code = code << 6 | (key[i + k] & 0x3F);
        i += length;
        out.push_back(towupper(code));
    }
    return out;
}

// The first count letters of a folded key as a label shows them: the first a capital, the
// rest small ("Sa").
static std::string labelPrefix(const std::u32string &key, size_t count)
{
    std::string out;
    for (size_t i = 0; i < std::min(count, key.size()); i++) {
        char32_t c = i == 0 ? key[i] : towlower(key[i]);
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) { out += (char)(0xC0 | c >> 6); out += (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { out += (char)(0xE0 | c >> 12); out += (char)(0x80 | (c >> 6 & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
        else { out += (char)(0xF0 | c >> 18); out += (char)(0x80 | (c >> 12 & 0x3F)); out += (char)(0x80 | (c >> 6 & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
    }
    return out.empty() ? "#" : out;
}

// A library too long for one spread is shown as ranges of about equal size, as a dictionary's
// guide words divide it: each cut falls where the keys' first letters change, if such a place
// is within three quarters of a range of where an even cut would fall, else where their first two letters
// change, then three, else at the even cut; and each range is labeled by the shortest
// prefixes of its first and last keys that tell them from the keys beyond it.
std::vector<LetterRange> letterRanges(const std::vector<std::string> &keys, int groups)
{
    std::vector<LetterPrefix> folded;
    folded.reserve(keys.size());
    for (const std::string &key : keys) folded.push_back(letterPrefix(key));
    return letterRanges(folded, groups);
}

LetterPrefix letterPrefix(const std::string &key)
{
    std::u32string folded = foldedKey(key);
    LetterPrefix prefix = {};
    for (size_t i = 0; i < prefix.size() && i < folded.size(); i++) prefix[i] = folded[i];
    return prefix;
}

// The first count letters of a prefix as a label shows them (labelPrefix).
static std::string prefixLabel(const LetterPrefix &prefix, size_t count)
{
    std::u32string letters;
    for (size_t i = 0; i < prefix.size() && prefix[i]; i++) letters += prefix[i];
    return labelPrefix(letters, count);
}

std::string prefixLabelOf(const std::string &key)
{
    return prefixLabel(letterPrefix(key), 3);
}

// Only the keys' first three letters are looked at: cuts are found where up to three letters
// change, and labels are at most three letters.
std::vector<LetterRange> letterRanges(const std::vector<LetterPrefix> &folded, int groups)
{
    int n = folded.size();
    auto differs = [&](int b, size_t letters) {
        return !std::equal(folded[b - 1].begin(), folded[b - 1].begin() + letters, folded[b].begin());
    };
    std::vector<LetterRange> ranges;
    for (int start = 0, g = 0; start < n; g++) {
        int left = std::max(1, groups - g), end = n;
        if (left > 1) {
            int size = std::max(1, (n - start + left / 2) / left);
            int even = std::min(n - 1, start + size);
            end = -1;
            for (size_t letters = 1; letters <= 3 && end < 0; letters++)
                for (int d = 0; d <= size * 3 / 4 && end < 0; d++)
                    for (int b : {even - d, even + d})
                        if (b > start && b < n && differs(b, letters)) {
                            end = b;
                            break;
                        }
            if (end < 0) end = std::max(start + 1, even);
        }
        LetterRange range;
        range.first = start;
        range.end = end;
        ranges.push_back(range);
        start = end;
    }
    auto common = [&](int a, int b) {
        size_t k = 0;
        while (k < folded[a].size() && folded[a][k] && folded[a][k] == folded[b][k]) k++;
        return k;
    };
    for (LetterRange &range : ranges) {
        // At most three letters, so a cut inside a long shared prefix (a family's surname)
        // is labeled by its start rather than the whole of it.
        size_t firstLetters = range.first == 0 ? 1 : std::min<size_t>(3, common(range.first - 1, range.first) + 1);
        size_t lastLetters = range.end == n ? 1 : std::min<size_t>(3, common(range.end - 1, range.end) + 1);
        std::string first = prefixLabel(folded[range.first], firstLetters);
        std::string last = prefixLabel(folded[range.end - 1], lastLetters);
        range.label = first == last ? first : first + "–" + last;
    }
    return ranges;
}

// The order the catalog's keys give (BookHandler::catalogFields): by title; by date, those
// without one last; or by title, a series' books together where the series' name falls, in
// their order in it.
std::vector<Book*> sortedBooks(std::vector<Book*> books, BookOrder order)
{
    std::stable_sort(books.begin(), books.end(), [order](const Book *a, const Book *b) {
        if (!a || !b) return a != nullptr && b == nullptr;
        if (order == BookOrder::Date && a->published != b->published) {
            if (a->published.empty() || b->published.empty()) return b->published.empty();
            return a->published < b->published;
        }
        bool bySeries = order == BookOrder::Series;
        bool aSeries = bySeries && !a->series.empty(), bSeries = bySeries && !b->series.empty();
        const char *ak = aSeries ? withoutArticle(a->series.c_str()) : sortTitle(a);
        const char *bk = bSeries ? withoutArticle(b->series.c_str()) : sortTitle(b);
        int byName = strcasecmp(ak, bk);
        if (byName != 0) return byName < 0;
        if (aSeries != bSeries) return bSeries;   // a book titled as a series comes before it
        if (aSeries && a->seriesIndex != b->seriesIndex) return a->seriesIndex < b->seriesIndex;
        return strcasecmp(sortTitle(a), sortTitle(b)) < 0;
    });
    return books;
}

// Books sort by title; but unless the library is sorted by title, in the order chosen for an
// author's books.
std::vector<Book*> sortedByTitle(std::vector<Book*> books)
{
    const Device::DeviceSettings &settings = Device::getInstance().deviceSettings;
    return sortedBooks(std::move(books), settings.bookSortingMethod == BookSortingMethod::Alphabetical ? BookOrder::Title
                                                                                                       : settings.bookOrder);
}

void FavoritesFolderElement::initChildren() {
        children.clear();

        int favoriteCount = 0;

        for (auto book : sortedByTitle(Device::getInstance().bookHandler->bookList)) {
            if (book != nullptr && book->favorite) {
                auto bookElement = std::make_shared<BookElement>(renderer, book);
                addChild(bookElement);
                favoriteCount++;
            }
        }

        elementDescription = Translation::format(_("Books: %s"), {std::to_string(favoriteCount)});
        elementName = N_("Favorite Books");
        if(selectedChildIndex>children.size()-1) selectedChildIndex = children.size()-1;
        if(children.size()==0) selectedChildIndex=0;
}

int HorizontalMenuElement::getElementHeight() const
{
    MenuMetrics m = menuMetrics(renderer);
    return m.line + 2 * m.pad;
}

// Draws the children spread across one row.
void HorizontalMenuElement::renderIcon(int y, bool highlight)
{
    if(children.size() == 0) return;
    int padding = 100;
    int horizontalSpacing;
    int startX;
    if(children.size() == 1)
    {
        horizontalSpacing = 0;
        startX = padding + (EPD_HEIGHT-2*padding)/2;
    }
    else {
        horizontalSpacing = (EPD_HEIGHT-2*padding) / (children.size()-1);
        startX = padding;
    }

    for (int i = 0; i<children.size();i++) {
        bool elementHighlight = highlight && i==selectedChildIndex;
        children[i]->renderIcon(y,startX + horizontalSpacing*i - children[i]->getElementWidth()/2,elementHighlight);
    }
}

void UIHorizontalElement::renderIcon(int y, int startX, bool highlight)
{
    MenuMetrics m = menuMetrics(renderer);
    std::string name = shownName();
    if (highlight) renderer->drawUiRectangle(startX - m.pad, y, renderer->uiTextWidth(name, true, m.pixels) + 2 * m.pad, m.line + 2 * m.pad, true);
    renderer->drawUiText(startX, y + m.pad + m.descent, name, m.pixels, true, !highlight);
}
