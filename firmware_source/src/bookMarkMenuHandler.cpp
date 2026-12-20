#include "frame.h"
#include "bookMarkMenuHandler.h"
#include "esp_log.h"
#include "device.h"
#include <algorithm>
#include "translation.h"

// The in-book menu's words, after their icons in menuElements, for xgettext; each is
// translated as it is drawn.
[[maybe_unused]] static const char *const MENU_WORDS[] = {
    NC_("in-book menu", "Contents"), NC_("in-book menu", "Go to"), NC_("in-book menu", "Add"),
    NC_("in-book menu", "Remove"), NC_("in-book menu", "Settings"),
};

BookMarkMenuHandler::BookMarkMenuHandler(Book *book, Renderer *renderer,FileParser *fileParser,unsigned char* leftPageFrameBuffer,unsigned char* rightPageFrameBuffer)
{
    this->renderer = renderer;
    this->book = book;
    this->fileParser = fileParser;
    this->leftPageFrameBuffer = leftPageFrameBuffer;
    this->rightPageFrameBuffer = rightPageFrameBuffer;
    // The page under the menu, to draw the menu over again. Without PSRAM there is no room
    // for a second frame: on a board of one plane the display list holds the page, drawn
    // again from it under each change (pageMark); else the menu is drawn over a white page.
    this->preservedFramebuffer = BOARD_PSRAM ? (unsigned char*)calloc(FRAME_BYTES,sizeof(unsigned char)) : nullptr;
    if (preservedFramebuffer) memcpy(preservedFramebuffer, leftPageFrameBuffer, FRAME_BYTES);
    else if (DisplayList::recording(leftPageFrameBuffer)) pageMark = DisplayList::mark();
}

BookMarkMenuHandler::~BookMarkMenuHandler()
{
    free(preservedFramebuffer);
}

// The menu is a bar of actions along the bottom of the left page, scrolled with the page
// buttons, with the chapter or bookmark list above it. It is drawn in the book font, since
// it appears over the book.
void BookMarkMenuHandler::moveVertical(int direction, gpio_num_t pin)
{
    Device &device = Device::getInstance();
    int steps = device.doubleTapDetected ? std::max(1, maxVerticalElements / 10)
                                         : device.listSteps(maxVerticalElements);
    if (maxVerticalElements <= 0)
        currentVerticalElementIndex = 0;
    else {
        // Places from the top: the items in order, then the bar (index 0) below them.
        int places = maxVerticalElements + 1;
        int place = currentVerticalElementIndex == 0 ? maxVerticalElements : currentVerticalElementIndex - 1;
        place = ((place + (direction > 0 ? steps : -steps)) % places + places) % places;
        currentVerticalElementIndex = place == maxVerticalElements ? 0 : place + 1;
    }
    device.clearDoubleTap();
    device.monitorDoubleTap(pin);
}

// An action's label: its icon and word, or (brief) its icon alone, \uE000+ and \uE000− for adding
// and removing a bookmark.
std::string BookMarkMenuHandler::label(int index, bool brief) const
{
    const std::string &full = menuElements[index].text;
    size_t space = full.find(' ');
    if (!brief) return space == std::string::npos ? full
                                                  : full.substr(0, space + 1) + C_("in-book menu", full.substr(space + 1));
    if (menuElements[index].ID == MenuElementID::AddMark) return bookMarkOnPage ? "\uE000−" : "\uE000+";
    return full.substr(0, space);
}

void BookMarkMenuHandler::drawMenu()
{
    if (preservedFramebuffer) memcpy(leftPageFrameBuffer, preservedFramebuffer, FRAME_BYTES);
    else if (pageMark >= 0 && DisplayList::rewind(pageMark)) DisplayList::replay(*renderer, leftPageFrameBuffer, 1);
    else {
        memset(leftPageFrameBuffer, 0, FRAME_BYTES);
        if (DisplayList::recording(leftPageFrameBuffer)) DisplayList::clear();
    }

    renderer->framebuffer = leftPageFrameBuffer;
    int ascender, descender, lineHeight;
    renderer->bookTextMetrics(ascender, descender, lineHeight);
    int pad = std::max(3, renderer->bookPixels() / 3);

    for(auto &element : menuElements)
        if(element.ID==MenuElementID::AddMark) element.text = bookMarkOnPage ? "\uE000 Remove" : "\uE000 Add";
    int menuElementWidth = 0; // the widest action, which sizes the lists
    for(const auto &element : menuElements) menuElementWidth = std::max(menuElementWidth, renderer->bookTextWidth(label(&element - menuElements.data(), false), true) + 2 * pad);
    menuElementWidth = std::min(menuElementWidth, EPD_HEIGHT * 2 / 3);
    int menuElementHeight = lineHeight + 2 * pad;

    // A rule runs above the bar, and the selected action is inverted. The bar holds every
    // action, spread across the page, with bars between: each an icon and a word, in the
    // book font, when they all fit; else the icons alone (\uE000+ and \uE000− for adding and removing
    // a bookmark), at the book's size or, with a font too large even for them, the largest
    // size of the interface font at which they fit.
    renderer->drawUiRectangle(0,0,EPD_HEIGHT,menuElementHeight+2,false);
    renderer->drawUiRectangle(0,menuElementHeight+1,EPD_HEIGHT,1,true);
    int n = static_cast<int>(menuElements.size());
    int pixels = renderer->bookPixels();
    // The words are measured with the wider of Add and Remove, so a page's bookmark never
    // changes which form the bar takes. When they do not fit at the book's size, they are set
    // a little smaller, to 85% of it, before the bar gives them up for icons.
    auto wordsWidth = [&]() {
        int full = n - 1; // the bars between
        for (int i = 0; i < n; i++)
            full += (menuElements[i].ID == MenuElementID::AddMark
                         ? std::max(renderer->bookTextWidth("\uE000 Add", true), renderer->bookTextWidth("\uE000 Remove", true))
                         : renderer->bookTextWidth(label(i, false), true)) + 2 * pad;
        return full;
    };
    bool brief = wordsWidth() > EPD_HEIGHT;
    for (int size = pixels - 1; brief && renderer->bookTextInBookFont() && size * 100 >= pixels * 85; size--) {
        renderer->bookTextSize = size;
        brief = wordsWidth() > EPD_HEIGHT;
    }
    if (brief) renderer->bookTextSize = 0;
    int iconPixels = pixels;
    auto width = [&](int i) {
        return (brief ? renderer->uiTextWidth(label(i, true), true, iconPixels) : renderer->bookTextWidth(label(i, false), true)) + 2 * pad;
    };
    auto total = [&]() { int sum = n - 1; for (int i = 0; i < n; i++) sum += width(i); return sum; };
    if (brief)
        while (iconPixels > 8 && total() > EPD_HEIGHT) iconPixels--;
    // The width left over is shared among the actions.
    int spare = std::max(0, EPD_HEIGHT - total()), left = 0;
    for (int i = 0; i < n; i++) {
        int textWidth = width(i) - 2 * pad;
        int cell = width(i) + spare / n + (i < spare % n ? 1 : 0);
        if (i == n - 1) cell = EPD_HEIGHT - left;
        bool selected = i == currentMenuElementIndex;
        if (i > 0) renderer->drawUiRectangle(left - 1, pad, 1, menuElementHeight - 2 * pad, true);
        if (selected) renderer->drawUiRectangle(left, 0, cell, menuElementHeight + 1, true);
        int x = left + (cell - textWidth) / 2;
        if (brief) renderer->drawUiText(x, pad - descender, label(i, true), iconPixels, true, !selected);
        else renderer->drawBookText(x, pad - descender, label(i, false), true, !selected);
        left += cell + 1;
    }
    renderer->bookTextSize = 0;   // the lists above in the book's size

    int subElementHeight = 0;
    int listWidth = std::max(menuElementWidth, EPD_HEIGHT * 3 / 4);
    if(listOpen && (menuElements[currentMenuElementIndex].ID==MenuElementID::GotoChapter || menuElements[currentMenuElementIndex].ID==MenuElementID::GotoMark))
    {
        // Show as many rows as fit above the bar, less one for the arrows.
        const int MAX_VISIBLE_ITEMS = std::max(3, (EPD_WIDTH - menuElementHeight - 2 * lineHeight) / lineHeight - 1);

        int chapterCount = fileParser->getTOCLength();
        if(menuElements[currentMenuElementIndex].ID==MenuElementID::GotoChapter) maxVerticalElements = chapterCount;
        if(menuElements[currentMenuElementIndex].ID==MenuElementID::GotoMark) maxVerticalElements = book->bookMarks.size();

        // The list reads downward to the bar: the first item at the top. Its window keeps
        // the selection in view, centered on it when the list opens, with a row for ⌃ above
        // and ⌄ below when there are items beyond.
        if (menuElements[currentMenuElementIndex].ID != listShown) listFirst = -1;
        listShown = menuElements[currentMenuElementIndex].ID;
        int rowsFree = MAX_VISIBLE_ITEMS - 1;    // room for the items, less one for an arrow
        int selected = currentVerticalElementIndex - 1;
        if (listFirst < 0) listFirst = selected >= 0 ? selected - rowsFree / 2 : 0;
        if (selected >= 0 && selected < listFirst) listFirst = selected;
        if (selected >= rowsFree + listFirst) listFirst = selected - rowsFree + 1;
        listFirst = std::max(0, std::min(listFirst, maxVerticalElements - rowsFree));
        bool above = listFirst > 0;
        int shown = std::min(rowsFree, maxVerticalElements - listFirst);
        bool below = listFirst + shown < maxVerticalElements;
        int rows = shown + above + below;

        subElementHeight = (rows + 1) * lineHeight;
        int listLeft = EPD_HEIGHT / 2 - listWidth / 2;

        renderer->drawUiRectangle(listLeft - 4, menuElementHeight, listWidth + 8, subElementHeight - 2, false);
        renderer->drawPaddedBox(listLeft - 2, menuElementHeight + 1, listWidth + 4, subElementHeight - 3, 1, true);

        // Row r from the top, in the page's coordinates, which run upward from the bar.
        auto rowY = [&](int r) { return menuElementHeight + (rows - 1 - r) * lineHeight + 6; };
        int arrowX = EPD_HEIGHT / 2 - renderer->uiTextWidth("⌃", false, pixels) / 2;
        if (above) renderer->drawUiCharacter(arrowX, rowY(0) - descender, 0x2303, pixels, false);
        if (below) renderer->drawUiCharacter(arrowX, rowY(rows - 1) - descender, 0x2304, pixels, false);
        for (int i = 0; i < shown; i++) {
            int item = listFirst + i;
            bool isSelected = item == selected;
            std::string itemString;
            if(menuElements[currentMenuElementIndex].ID==MenuElementID::GotoChapter) itemString = fileParser->getTOCItemTitle(item);
            // TRANSLATORS: a bookmark in the in-book menu's list: the pages of the spread it marks.
            if(menuElements[currentMenuElementIndex].ID==MenuElementID::GotoMark && BOARD_PAGES > 1) itemString = Translation::format(_("Page: %s-%s"), {std::to_string(book->bookMarks[item].pageIndex+1),
                                                                     std::to_string(book->bookMarks[item].pageIndex+2)});
            // TRANSLATORS: a bookmark in the in-book menu's list, on a reader of one page: its page.
            else if(menuElements[currentMenuElementIndex].ID==MenuElementID::GotoMark) itemString = Translation::format(_("Page: %s"), {std::to_string(book->bookMarks[item].pageIndex+1)});
            itemString = renderer->fitBookText(itemString, false, listWidth - 2 * pad);

            // Items are left-aligned, with the selection across the list.
            int y = rowY(i + above);
            if (isSelected) renderer->drawUiRectangle(listLeft + 1, y, listWidth - 2, lineHeight, true);
            renderer->drawBookText(listLeft + pad, y - descender, itemString, false, !isSelected);
        }
    }

    // Refresh only what the menu covers now or covered before, partially however often.
    // Returning to the book refreshes fully. The bar's first drawing, over the page, is in
    // gray; the moves after it are drafts, in black and white (Epd::draftPicture), which the
    // main loop finishes in gray after a pause, as the menus' are, but in Sunlight mode.
    int top = std::max(menuElementHeight + 2, menuElementHeight + subElementHeight);
    if (drawnTop != 0 && !Device::getInstance().deviceSettings.sunlightMode)
        renderer->epd.draftPicture(true, leftPageFrameBuffer);
    else {
        renderer->epd.deferFullRefresh = true;
        renderer->epd.DisplayPicturePartial(true, leftPageFrameBuffer, 0, 0, EPD_HEIGHT, std::max(top, drawnTop));
        renderer->epd.deferFullRefresh = false;
    }
    drawnTop = top;
}
