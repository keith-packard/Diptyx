#include "bookMarkMenuHandler.h"
#include "esp_log.h"
#include "device.h"
#include <algorithm>

BookMarkMenuHandler::BookMarkMenuHandler(Book *book, Renderer *renderer,FileParser *fileParser,unsigned char* leftPageFrameBuffer,unsigned char* rightPageFrameBuffer)
{
    this->renderer = renderer;
    this->book = book;
    this->fileParser = fileParser;
    this->leftPageFrameBuffer = leftPageFrameBuffer;
    this->rightPageFrameBuffer = rightPageFrameBuffer;
    this->preservedFramebuffer = (unsigned char*)calloc(EPD_WIDTH * EPD_HEIGHT / 8,sizeof(unsigned char));
    memcpy(preservedFramebuffer, leftPageFrameBuffer, EPD_WIDTH * EPD_HEIGHT / 8);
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
    else if (direction > 0) {
        // Past the end, up continues from the first item, skipping the menu row.
        currentVerticalElementIndex += steps;
        while (currentVerticalElementIndex > maxVerticalElements) currentVerticalElementIndex -= maxVerticalElements;
    } else {
        currentVerticalElementIndex -= steps;
        while (currentVerticalElementIndex < 0) currentVerticalElementIndex += maxVerticalElements + 1;
    }
    device.clearDoubleTap();
    device.monitorDoubleTap(pin);
}

void BookMarkMenuHandler::drawMenu()
{
    memcpy(leftPageFrameBuffer, preservedFramebuffer, EPD_WIDTH * EPD_HEIGHT / 8);

    renderer->framebuffer = leftPageFrameBuffer;
    int ascender, descender, lineHeight;
    renderer->bookTextMetrics(ascender, descender, lineHeight);
    int pad = std::max(3, renderer->bookPixels() / 3);

    for(auto &element : menuElements)
    {
        if(bookMarkOnPage && element.text=="Add bookmark")  element.text="Remove bookmark";
        if(!bookMarkOnPage && element.text=="Remove bookmark")  element.text="Add bookmark";
        if(!Device::getInstance().deviceSettings.showPagePercentage && element.text=="Display pagecount")  element.text="Display percentage";
        if(Device::getInstance().deviceSettings.showPagePercentage && element.text=="Display percentage")  element.text="Display pagecount";
    }
    int menuElementWidth = 0; // the widest action, which sizes the lists
    for(const auto &element : menuElements) menuElementWidth = std::max(menuElementWidth, renderer->bookTextWidth(element.text, true) + 2 * pad);
    menuElementWidth = std::min(menuElementWidth, EPD_HEIGHT * 2 / 3);
    int menuElementHeight = lineHeight + 2 * pad;

    // A rule runs above the bar. Each action is as wide as its label. The selected one is
    // centered and inverted, and the others go outward from it with bars between, wrapping
    // around.
    renderer->drawRectangle(0,0,EPD_HEIGHT,menuElementHeight+2,false);
    renderer->drawRectangle(0,menuElementHeight+1,EPD_HEIGHT,1,true);
    int n = static_cast<int>(menuElements.size());
    auto labelOf = [&](int i) { return renderer->fitBookText(menuElements[i].text, true, EPD_HEIGHT * 2 / 3); };
    auto widthOf = [&](int i) { return renderer->bookTextWidth(labelOf(i), true) + 2 * pad; };
    auto drawAction = [&](int i, int left) {
        bool selected = (i==currentMenuElementIndex);
        int width = widthOf(i);
        if (selected) renderer->drawRectangle(left, 0, width, menuElementHeight + 1, true);
        renderer->drawBookText(left + pad, pad - descender, labelOf(i), true, !selected);
    };
    int selectedWidth = widthOf(currentMenuElementIndex);
    int left = (EPD_HEIGHT - selectedWidth) / 2;
    drawAction(currentMenuElementIndex, left);
    int right = left + selectedWidth;
    int rightBar = EPD_HEIGHT, leftBar = -1; // the outermost separators drawn
    int k;
    for (k = 1; k <= n / 2 && right < EPD_HEIGHT; k++) {
        int i = (currentMenuElementIndex + k) % n;
        if (k > 1) { renderer->drawRectangle(right, pad, 1, menuElementHeight - 2 * pad, true); rightBar = right; }
        drawAction(i, right + 1);
        right += 1 + widthOf(i);
    }
    bool moreRight = right > EPD_HEIGHT || k <= n / 2;
    for (k = 1; k <= (n - 1) / 2 && left > 0; k++) {
        int i = (currentMenuElementIndex - k + n) % n;
        int width = widthOf(i);
        if (k > 1) { renderer->drawRectangle(left - 1, pad, 1, menuElementHeight - 2 * pad, true); leftBar = left - 1; }
        left -= 1 + width;
        drawAction(i, left);
    }
    bool moreLeft = left < 0 || k <= (n - 1) / 2;

    // ❬ and ❭ on white mark the ends of the bar where actions continue past the page edge.
    // They cover a separator that would show less than an em of the action beyond it.
    int pixels = renderer->bookPixels();
    int chevronWidth = renderer->uiTextWidth("❭", false, pixels) + 2 * pad;
    if (moreLeft) {
        int strip = leftBar < chevronWidth + pixels ? std::max(chevronWidth, leftBar + 1) : chevronWidth;
        renderer->drawRectangle(0, 0, strip, menuElementHeight + 1, false);
        renderer->drawUiCharacter(pad, pad - descender, 0x276C, pixels, false);
    }
    if (moreRight) {
        int strip = rightBar > EPD_HEIGHT - chevronWidth - pixels ? std::max(chevronWidth, EPD_HEIGHT - rightBar) : chevronWidth;
        renderer->drawRectangle(EPD_HEIGHT - strip, 0, strip, menuElementHeight + 1, false);
        renderer->drawUiCharacter(EPD_HEIGHT - chevronWidth + pad, pad - descender, 0x276D, pixels, false);
    }

    int subElementHeight = 0;
    int listWidth = std::max(menuElementWidth, EPD_HEIGHT * 3 / 4);
    int scrollOffset = 0;
    if(menuElements[currentMenuElementIndex].ID==MenuElementID::GotoChapter || menuElements[currentMenuElementIndex].ID==MenuElementID::GotoMark)
    {
        // Show as many rows as fit above the bar, less one for the arrows.
        const int MAX_VISIBLE_ITEMS = std::max(3, (EPD_WIDTH - menuElementHeight - 2 * lineHeight) / lineHeight - 1);

        int chapterCount = fileParser->getTOCLength();
        if(menuElements[currentMenuElementIndex].ID==MenuElementID::GotoChapter) maxVerticalElements = chapterCount;
        if(menuElements[currentMenuElementIndex].ID==MenuElementID::GotoMark) maxVerticalElements = book->bookMarks.size();

        // Calculate scroll offset based on current selection
        scrollOffset = 0;
        if (maxVerticalElements > MAX_VISIBLE_ITEMS) {
            // ensure the selected item is visible
            if (currentVerticalElementIndex > MAX_VISIBLE_ITEMS-1)
                scrollOffset = currentVerticalElementIndex - MAX_VISIBLE_ITEMS+1;
        }
        if(currentVerticalElementIndex==maxVerticalElements && scrollOffset!=0) scrollOffset -= 1;

        // Determine how many items to display in this window
        int visibleCount = std::min(maxVerticalElements - scrollOffset, MAX_VISIBLE_ITEMS);

        subElementHeight = (visibleCount + 1) * lineHeight;
        int listLeft = EPD_HEIGHT / 2 - listWidth / 2;

        renderer->drawRectangle(listLeft - 4, menuElementHeight, listWidth + 8, subElementHeight - 2, false);
        renderer->drawPaddedBox(listLeft - 2, menuElementHeight + 1, listWidth + 4, subElementHeight - 3, 1, true);

        int arrowX = EPD_HEIGHT / 2 - renderer->uiTextWidth("⌃", false, pixels) / 2;
        // Draw ⌃ if there are items above.
        if (scrollOffset+MAX_VISIBLE_ITEMS < maxVerticalElements)
            renderer->drawUiCharacter(arrowX, menuElementHeight + (MAX_VISIBLE_ITEMS-1) * lineHeight + 6 - descender, 0x2303, pixels, false);

        // Draw visible chapters
        for (int i = 0; i < visibleCount - (scrollOffset+MAX_VISIBLE_ITEMS < maxVerticalElements); i++) {
            int chapterIndex = i + scrollOffset;
            if(scrollOffset!=0 && i==0) continue;
            bool selected = (chapterIndex == currentVerticalElementIndex - 1);

            std::string itemString;
            if(menuElements[currentMenuElementIndex].ID==MenuElementID::GotoChapter) itemString = fileParser->getTOCItemTitle(chapterIndex);
            if(menuElements[currentMenuElementIndex].ID==MenuElementID::GotoMark) itemString = "Page: " + std::to_string(book->bookMarks[chapterIndex].pageIndex+1) + "-" + std::to_string(book->bookMarks[chapterIndex].pageIndex+2);
            itemString = renderer->fitBookText(itemString, false, listWidth - 2 * pad);

            // Items are left-aligned, with the selection across the list.
            int y = menuElementHeight + i * lineHeight + 6;
            if (selected) renderer->drawRectangle(listLeft + 1, y, listWidth - 2, lineHeight, true);
            renderer->drawBookText(listLeft + pad, y - descender, itemString, false, !selected);
        }

        // Draw ⌄ if there are items below.
        if (scrollOffset!=0)
            renderer->drawUiCharacter(arrowX, menuElementHeight + 6 - descender, 0x2304, pixels, false);
    }

    // Refresh only what the menu covers now or covered before, partially however often.
    // Returning to the book refreshes fully.
    int top = std::max(menuElementHeight + 2, menuElementHeight + subElementHeight);
    renderer->epd.deferFullRefresh = true;
    renderer->epd.DisplayPicturePartial(true, leftPageFrameBuffer, 0, 0, EPD_HEIGHT, std::max(top, drawnTop));
    renderer->epd.deferFullRefresh = false;
    drawnTop = top;
}
