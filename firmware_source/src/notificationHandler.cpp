#include "notificationHandler.h"
#include "menuHandler.h"
#include "device.h"


NotificationHandler::NotificationHandler(Renderer *renderer)
{
    this->renderer = renderer;
}

// Notices are centered lines above a rule, in the interface font at the menu text size,
// about a third of the way down the left page. A long line, such as a book title, wraps
// onto as many lines as it needs. Choices and progress bars go below the rule.
struct NoticeLine { std::string text; bool bold; };

static const int NOTICE_SIDE = 2*GLYPH_WIDTH; // pixels between the page edge and the rules
static const int NOTICE_TOP = 184;            // pixels from the top of the page to the notice

// Draw the notice and return the y of its rule.
static int drawNotice(Renderer *renderer, const std::vector<NoticeLine> &lines)
{
    int pixels = renderer->uiPixels(), ascender, descender, lineHeight;
    renderer->fontHandler.uiLineMetrics(pixels, ascender, descender, lineHeight);
    int pad = std::max(4, pixels / 2);
    int width = EPD_HEIGHT - 2 * NOTICE_SIDE;
    std::vector<NoticeLine> wrapped;
    for (const auto &line : lines)
        for (const auto &part : renderer->wrapUiText(line.text, line.bold, pixels, width - 2 * pad))
            wrapped.push_back({part, line.bold});
    int height = wrapped.size() * lineHeight + 2 * pad;
    int top = EPD_WIDTH - NOTICE_TOP;
    renderer->drawRectangle(NOTICE_SIDE, top - height - 1, width, 1, true);
    int baseline = top - pad - ascender;
    for (const auto &line : wrapped) {
        renderer->drawUiText((EPD_HEIGHT - renderer->uiTextWidth(line.text, line.bold, pixels)) / 2, baseline, line.text, pixels, line.bold, true);
        baseline -= lineHeight;
    }
    return top - height - 1;
}

// Draw choices in a row under the notice's rule, centered, with bars between them. The
// selected one, if any, is inverted.
static void drawNoticeChoices(Renderer *renderer, int noticeBottom, const std::vector<std::string> &labels, int selected)
{
    int pixels = renderer->uiPixels(), ascender, descender, lineHeight;
    renderer->fontHandler.uiLineMetrics(pixels, ascender, descender, lineHeight);
    int pad = std::max(4, pixels / 2);
    int height = lineHeight + 2 * pad;
    std::vector<int> widths;
    int total = 0;
    for (const auto &label : labels) {
        widths.push_back(renderer->uiTextWidth(label, true, pixels) + 4 * pad);
        total += widths.back();
    }
    total += labels.size() - 1;
    int x = (EPD_HEIGHT - total) / 2;
    int y = noticeBottom - height;
    for (size_t i = 0; i < labels.size(); i++) {
        if (i > 0) { renderer->drawRectangle(x, y, 1, height, true); x++; }
        bool inverted = (int)i == selected;
        if (inverted) renderer->drawRectangle(x, y, widths[i], height, true);
        renderer->drawUiText(x + 2 * pad, y + pad - descender, labels[i], pixels, true, !inverted);
        x += widths[i];
    }
}

void NotificationHandler::drawUSBQuery()
{
    renderer->framebuffer = Device::getInstance().menuHandler->leftPageFrameBuffer;
    renderer->clearScreenBuffer();

    Device::usbState selectionState = Device::getInstance().usb_state;
    int bottom = drawNotice(renderer, {{"Charge device or transfer files?", true}});
    bool chargingSelected = selectionState==Device::usbState::Charging;
    bool transferSelected = selectionState==Device::usbState::FileTransfer;
    drawNoticeChoices(renderer, bottom, {"Charge", "Transfer"}, chargingSelected ? 0 : transferSelected ? 1 : -1);

    if(!transferSelected && !chargingSelected) renderer->epd.forceRefresh();
    renderer->epd.DisplayPicture(true,renderer->framebuffer);
    if(transferSelected || chargingSelected) renderer->epd.forceRefresh();
}

void NotificationHandler::drawManualFileTransfer(bool disconnect)
{
    renderer->framebuffer = Device::getInstance().menuHandler->leftPageFrameBuffer;
    renderer->clearScreenBuffer();

    int bottom = drawNotice(renderer, {{"You may now connect a USB type-C cable", true}});
    bool transferSelected = !disconnect;
    drawNoticeChoices(renderer, bottom, {"Exit"}, transferSelected ? -1 : 0);

    if(transferSelected) renderer->epd.forceRefresh();
    renderer->epd.DisplayPicture(true,renderer->framebuffer);
}

// Show a notice drawn on the left page (with the menu's right page, if both). A notice
// over the interface, such as "Connecting to Wi-Fi", is part of using it, so it never
// flashes; if the interface owes a full refresh (Epd::chooseFullRefresh), the notice is
// drawn as a cleanup update, clearing what partial updates left behind.
static void showNotice(Renderer *renderer, bool both)
{
    Epd &epd = renderer->epd;
    bool owed = epd.idleRefreshPending && epd.uiActive();
    if (owed) epd.cleanupPartial = true;
    if (both) epd.DisplayPictureBoth(renderer->framebuffer, Device::getInstance().menuHandler->rightPageFrameBuffer);
    else epd.DisplayPicture(true, renderer->framebuffer);
    if (owed) {
        epd.cleanupPartial = false;
        epd.idleRefreshPending = false;
    }
}

void NotificationHandler::drawIndexingNotification(std::string bookTitle)
{
    renderer->framebuffer = Device::getInstance().menuHandler->leftPageFrameBuffer;
    renderer->clearScreenBuffer();
    drawNotice(renderer, {{"Loading book:", true}, {bookTitle, true}});
    showNotice(renderer, true);
}

// The notice is drawn at 0 percent; later calls for the same book redraw only the bar,
// refreshing it partially and without waiting for the panel
void NotificationHandler::drawIndexingNotification(std::string bookTitle, int percent)
{
    renderer->framebuffer = Device::getInstance().menuHandler->leftPageFrameBuffer;
    int barHeight = std::max(8, renderer->uiPixels() * 2 / 3);
    if(percent > 0 && bookTitle == indexingTitle && indexingBarY >= 0)
    {
        renderer->drawProgressBar(indexingBarY, percent);
        renderer->epd.deferFullRefresh = true;
        renderer->epd.DisplayPicturePartial(true, renderer->framebuffer, 0, indexingBarY, EPD_HEIGHT, indexingBarY + barHeight);
        renderer->epd.deferFullRefresh = false;
        return;
    }
    renderer->clearScreenBuffer();
    int bottom = drawNotice(renderer, {{"Indexing book:", true}, {bookTitle, true}});
    indexingTitle = bookTitle;
    indexingBarY = bottom - renderer->uiPixels() * 2;
    renderer->drawProgressBar(indexingBarY, percent);
    showNotice(renderer, false);
}

void NotificationHandler::drawBookOpeningNotification(std::string bookTitle)
{
    renderer->framebuffer = Device::getInstance().menuHandler->leftPageFrameBuffer;
    renderer->clearScreenBuffer();
    drawNotice(renderer, {{"Opening book:", true}, {bookTitle, true}});
    showNotice(renderer, false);
}


void NotificationHandler::drawErrorNotification(std::string bookTitle, const std::string &reason)
{
    renderer->framebuffer = Device::getInstance().menuHandler->leftPageFrameBuffer;
    renderer->clearScreenBuffer();
    if (!reason.empty())
        drawNotice(renderer, {{"Cannot open book:", true}, {bookTitle, true}, {reason, false}});
    else
        drawNotice(renderer, {{"Error rendering book:", true}, {bookTitle, true}, {"Please inform the Diptyx development team", false}});
    showNotice(renderer, false);
}

void NotificationHandler::drawNotification(std::string notificationText)
{
    renderer->framebuffer = Device::getInstance().reader->leftPageFrameBuffer;
    renderer->clearScreenBuffer();
    drawNotice(renderer, {{notificationText, true}});
    showNotice(renderer, false);
}

void NotificationHandler::drawSDcardErrorNotification()
{
    renderer->framebuffer = Device::getInstance().reader->leftPageFrameBuffer;
    renderer->clearScreenBuffer();
    drawNotice(renderer, {{"Error mounting SD card, shutting down :(", true}, {"Please refer to the Diptyx documentation", false}});
    showNotice(renderer, false);
}

void NotificationHandler::drawStorageAccessNotication()
{
    renderer->framebuffer = Device::getInstance().reader->leftPageFrameBuffer;
    renderer->clearScreenBuffer();
    drawNotice(renderer, {{"Debug storage access", true}, {"Unplug USB cable to restart device", false}});
    showNotice(renderer, false);
}
