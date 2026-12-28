#include "notificationHandler.h"
#include "translation.h"
#include "frame.h"
#include "engravings.h"
#include "menuHandler.h"
#include "device.h"
#include "esp_app_desc.h"
#include "esp_timer.h"

static const char *TAG = "notice";


NotificationHandler::NotificationHandler(Renderer *renderer)
{
    this->renderer = renderer;
    // Made now, with the other frames, rather than when the first engraving is drawn: the
    // first book opened did, which left a frame for good in the middle of the free memory
    // the books that follow need whole.
    // A board of one page keeps no copy: a notice over the engraving draws it again.
    if (BOARD_PAGES > 1) artLeft = (unsigned char *)heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_CONTENT);
}

// Notices are centered lines above a rule, in the interface font at the menu text size,
// about a third of the way down the left page. A long line, such as a book title, wraps
// onto as many lines as it needs. Choices and progress bars go below the rule.
struct NoticeLine { std::string text; bool bold; };

static const int NOTICE_SIDE = boardPixels(2*GLYPH_WIDTH); // pixels between the page edge and the rules
static const int NOTICE_TOP = boardPixels(184);            // pixels from the top of the page to the notice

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

// Show a notice drawn on the left page, with the given right page. A notice over the
// interface, such as "Connecting to Wi-Fi", is part of using it, so it never flashes
// (Epd::chooseFullRefresh).
static void showNotice(Renderer *renderer, unsigned char *right)
{
    Device::getInstance().dropOwedDraws();
    renderer->epd.DisplayPictureBoth(renderer->framebuffer, right);
}

void NotificationHandler::noticeShown()
{
    noticeEver = true;
    noticeUpdates = renderer->epd.updates;
}

bool NotificationHandler::onPanels() const
{
    return noticeEver && renderer->epd.updates == noticeUpdates;
}

// A book is loaded over the hedgehog reading, and opened, laid out as it goes, over the
// squirrel typesetting (drawBookOpeningNotification).
void NotificationHandler::drawIndexingNotification(const std::string &bookTitle)
{
    drawSplashNotice(ENGRAVING_READING_LEFT, ENGRAVING_READING_RIGHT, {{_("Loading book:"), true}, {bookTitle, true}}, 0);
    showSplashNotice();
}

// The notice is drawn at 0 percent, with the bar below the title. Later calls for the
// same book redraw only the bar, at most once a second (and when it is full), refreshing it
// partially and without waiting for the panel.
// The manual's reader paginates every chapter at once, with this progress. atOnce draws the
// bar without the first second's wait, for the console's "show indexing".
void NotificationHandler::drawIndexingNotification(const std::string &bookTitle, int percent, bool atOnce)
{
    if(bookTitle != indexingTitle || indexingBarY < 0) drawBookOpeningNotification(bookTitle);
    if(atOnce) indexingBarAt = esp_timer_get_time() - 1000000;
    bookProgress(bookTitle, percent);
}

void NotificationHandler::bookProgress(const std::string &bookTitle, int percent)
{
    Device::startupProgress("paginating"); // a book reopened at boot may be paginated again
    if(bookTitle != indexingTitle || indexingBarY < 0) return;
    // At most once a second, the first a second after the notice: most books open sooner.
    if(esp_timer_get_time() - indexingBarAt < 1000000) return;
    indexingBarAt = esp_timer_get_time();
    int barHeight = std::max(8, renderer->uiPixels() * 2 / 3);
    renderer->framebuffer = noticeLeft;
    renderer->drawProgressBar(indexingBarY, percent);
    renderer->epd.deferFullRefresh = true;
    int barX, barWidth;
    renderer->progressBarSpan(barX, barWidth);
    renderer->epd.DisplayPicturePartial(true, renderer->framebuffer, barX, indexingBarY, barX + barWidth, indexingBarY + barHeight);
    renderer->epd.deferFullRefresh = false;
    shownUpdates = renderer->epd.updates; // the engraving is still shown
    noticeShown();
}

void NotificationHandler::endIndexing()
{
    if (indexingBarY >= 0) ESP_LOGI(TAG, "done: opening %s", indexingTitle.c_str());
    indexingBarY = -1;
    std::string().swap(indexingTitle);   // the book's mode's, which it would outlive
}

void NotificationHandler::drawBookOpeningNotification(const std::string &bookTitle, bool engraved)
{
    ESP_LOGI(TAG, "busy: opening %s", bookTitle.c_str());
    int barHeight = std::max(8, renderer->uiPixels() * 2 / 3);
    // Only a page known to be on the panel can have the band drawn over it; at boot the
    // panel still shows what the last start left there.
    renderer->epd.finishRefresh(); // and the page sent last is on it
    engraved = engraved || !renderer->epd.shownKnown(true);
    int top = drawSplashNotice(engraved ? ENGRAVING_TYPESETTING_LEFT : nullptr, engraved ? ENGRAVING_TYPESETTING_RIGHT : nullptr,
                               {{_("Opening book:"), true}, {bookTitle, true}}, barHeight);
    indexingTitle = bookTitle;
    indexingBarY = top - barHeight;
    indexingBarAt = esp_timer_get_time();
    showSplashNotice();
}


// Errors are shown over the hedgehog and the sheets blown off the line, in the band at the
// foot of the left page, below its picture.
void NotificationHandler::drawErrorNotification(const std::string &bookTitle, const std::string &reason)
{
    ESP_LOGW("Notification", "Cannot open book: %s: %s", bookTitle.c_str(), reason.empty() ? "error" : reason.c_str());
    if (!reason.empty())
        drawSplashNotice(ENGRAVING_ERROR_LEFT, ENGRAVING_ERROR_RIGHT,
                         {{_("Cannot open book:"), true}, {bookTitle, true}, {reason, false}}, 0);
    else
        drawSplashNotice(ENGRAVING_ERROR_LEFT, ENGRAVING_ERROR_RIGHT,
                         {{_("Error rendering book:"), true}, {bookTitle, true}, {_("Please inform the Diptyx development team"), false}}, 0);
    showSplashNotice();
}

// A notice on the left page shows the apprentice on the right, in place of what the menu
// left there. These notices come from the menu, or at boot before it exists, and never
// over a book.
void NotificationHandler::drawNotification(std::string notificationText)
{
    MenuHandler *menu = Device::getInstance().menuHandler;
    Reader *reader = Device::getInstance().reader;
    unsigned char *right = menu ? menu->rightPageFrameBuffer : reader->rightPageFrameBuffer;
    renderer->framebuffer = right;
    renderer->clearScreenBuffer();
    renderer->drawInset(ENGRAVING_NOTICE_INSET);
    renderer->framebuffer = reader->leftPageFrameBuffer;
    renderer->clearScreenBuffer();
    // A board of one page shows the inset on its page, below the notice near the top.
    if (BOARD_PAGES == 1) renderer->drawInset(ENGRAVING_NOTICE_INSET);
    // Its text may be marked only (N_), and translated here.
    drawNotice(renderer, {{Translation::text(notificationText), true}});
    showNotice(renderer, right);
    noticeShown();
}

void NotificationHandler::drawSDcardErrorNotification()
{
    drawSplashNotice(ENGRAVING_ERROR_LEFT, ENGRAVING_ERROR_RIGHT,
                     {{_("Error mounting SD card, shutting down :("), true}, {_("Please refer to the Diptyx documentation"), false}}, 0);
    showSplashNotice(true);
}

// USB drive mode, entered by buttons held at power on, looks like file transfer, with the
// text on the right page above the USB connector.
void NotificationHandler::drawStorageAccessNotication()
{
    drawSplashNotice(ENGRAVING_TRANSFER_LEFT, ENGRAVING_TRANSFER_RIGHT,
                     {{_("Debug storage access"), true}, {_("Unplug USB cable to restart device"), false}}, 0, true);
    showSplashNotice(true);
}

// This notice is shown as the Diptyx turns off, over the engraver and the bookbinder. It
// sits at the bottom of the right page, with a button labeled Power at its left edge below
// the text, above the power button.
void NotificationHandler::drawPowerOffNotification()
{
    if (BOARD_PAGES == 1) {
        // One page, the X3's: off is deep sleep, which a held power button ends.
        drawSplashNotice(ENGRAVING_POWER_OFF_LEFT, ENGRAVING_POWER_OFF_RIGHT, {{_("Off; hold the power button to start it"), true}}, 0);
        showSplashNotice(true);
        return;
    }
    int pixels = renderer->uiPixels(), ascender, descender, lineHeight;
    renderer->fontHandler.uiLineMetrics(pixels, ascender, descender, lineHeight);
    int pad = std::max(4, pixels / 2);
    int width = renderer->uiTextWidth("Power", true, pixels) + 4 * pad, height = lineHeight + 2 * pad;
    int top = drawSplashNotice(ENGRAVING_POWER_OFF_LEFT, ENGRAVING_POWER_OFF_RIGHT, {{_("Powered off"), true}}, height, true);
    int x = Renderer::POWER_BUTTON_X - width / 2, y = top - height;   // centered over the power button
    renderer->drawPaddedBox(x, y, width, height, 1, true);
    renderer->drawUiText(x + 2 * pad, y + pad - descender, _("Power"), pixels, true);
    showSplashNotice(true);
}


// The splash is shown at boot while the fonts and library load. It is the logo, the dormouse
// asleep on its name, on the left page (art.h), with a white band at the bottom of the page
// holding what is happening, a progress bar, and the firmware version. It is
// drawn with a full refresh over whatever the panels held, which the loading then overlaps.
void NotificationHandler::drawSplash()
{
    Reader *reader = Device::getInstance().reader;
    renderer->framebuffer = reader->rightPageFrameBuffer;
    renderer->clearScreenBuffer();
    renderer->drawBitmap(ENGRAVING_LIBRARY_RIGHT);
    renderer->framebuffer = reader->leftPageFrameBuffer;
    renderer->clearScreenBuffer();
    renderer->drawBitmap(ENGRAVING_LIBRARY_LEFT);

    int pixels = renderer->uiPixels(), small = pixels * 3 / 4;
    int ascender, descender, lineHeight;
    renderer->fontHandler.uiLineMetrics(pixels, ascender, descender, lineHeight);
    int pad = std::max(4, pixels / 2);
    int barHeight = std::max(8, pixels * 2 / 3);
    int band = pad + lineHeight + pad + barHeight + pad + small + pad;
    renderer->drawRectangle(0, 0, EPD_HEIGHT, band, false);

    auto centered = [&](const std::string &text, int baseline, int size) {
        renderer->drawUiText((EPD_HEIGHT - renderer->uiTextWidth(text, false, size)) / 2, baseline, text, size, false);
    };
    int y = band - pad;
    centered(_("Loading library…"), y - ascender, pixels);
    y -= lineHeight + pad;
    splashBarY = y - barHeight;
    renderer->drawProgressBar(splashBarY, 0);
    centered(esp_app_get_description()->version, pad, small);

    Epd &epd = renderer->epd;
    epd.forceRefresh();
    epd.idleFullRefresh = true;
    epd.DisplayPictureBoth(reader->leftPageFrameBuffer, reader->rightPageFrameBuffer);
    epd.idleFullRefresh = false;
    splashShown = true;
    splashBarAt = esp_timer_get_time();
}

// Draw a notice over a picture's pages (engravings.h). The notice's lines are centered in a
// white band at the bottom of the left page, at the bottom of the right page with bandRight
// (on a board of one page, of its page, which shows the right page's picture), or across
// the middle of the page if centered, above room for `below` pixels of choices. Returns the y of that room's top, with the renderer drawing on the
// band's page. The notice is drawn into the menu's page buffers, which the menu or the book
// redraws afterward, or into the reader's before the menu exists, early in startup.
int NotificationHandler::drawSplashNotice(const Engraving *left, const Engraving *right,
                                          const std::vector<std::pair<std::string, bool>> &lines, int below,
                                          bool bandRight, bool centered)
{
    // For a host following the device: what the notice says first
    if (!lines.empty()) ESP_LOGI(TAG, "notice: %s", lines[0].first.c_str());
    MenuHandler *menu = Device::getInstance().menuHandler;
    Reader *reader = Device::getInstance().reader;
    noticeLeft = menu ? menu->leftPageFrameBuffer : reader->leftPageFrameBuffer;
    noticeRight = menu ? menu->rightPageFrameBuffer : reader->rightPageFrameBuffer;
    indexingBarY = -1; // a new notice replaces any progress bar
    // An engraving still shown, as the last notice drew it.
    bool artShown = shownArt && renderer->epd.updates == shownUpdates;
    const Engraving *art = left;
    if (left) {
        renderer->framebuffer = noticeRight;
        renderer->clearScreenBuffer();
        renderer->drawBitmap(right);
        renderer->framebuffer = noticeLeft;
        renderer->clearScreenBuffer();
        renderer->drawBitmap(left);
        if (BOARD_PAGES > 1 && !artLeft) artLeft = (unsigned char *)heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_CONTENT);
        if (artLeft) memcpy(artLeft, noticeLeft, FRAME_BYTES);
    } else {
        // Over the engraving still shown, from its copy, or drawn again; otherwise over the
        // page shown, which on a board of one page is still in the frame.
        const unsigned char *shown = renderer->epd.shown(true);
        if (artShown && artLeft) {
            memcpy(noticeLeft, artLeft, FRAME_BYTES);
            art = shownArt;
        } else if (artShown && BOARD_PAGES == 1) {
            renderer->framebuffer = noticeLeft;
            renderer->clearScreenBuffer();
            renderer->drawBitmap(shownArt);
            art = shownArt;
        } else if (shown == noticeLeft) {
        } else if (shown) {
            memcpy(noticeLeft, shown, FRAME_BYTES);
            if (DisplayList::recording(noticeLeft)) DisplayList::spoil("a shown page copied in");
        }
        else {
            renderer->framebuffer = noticeLeft;
            renderer->clearScreenBuffer();
        }
        renderer->framebuffer = noticeLeft;
    }
    if (BOARD_PAGES == 1) bandRight = false;
    if (bandRight) renderer->framebuffer = noticeRight;

    int pixels = renderer->uiPixels(), ascender, descender, lineHeight;
    renderer->fontHandler.uiLineMetrics(pixels, ascender, descender, lineHeight);
    int pad = std::max(4, pixels / 2);
    std::vector<std::pair<std::string, bool>> wrapped;
    for (const auto &line : lines)
        for (const auto &part : renderer->wrapUiText(line.first, line.second, pixels, EPD_HEIGHT - 2 * NOTICE_SIDE))
            wrapped.push_back({part, line.second});
    int room = below ? below + pad : 0;
    int band = 2 * pad + wrapped.size() * lineHeight + room;
    int bottom = centered ? (EPD_WIDTH - band) / 2 : 0;
    // Over the engraving still shown, with its band at the bottom of the left page as
    // before, only the band changes. The redrawn area is as tall as this band or the last,
    // whichever is taller.
    // Without engravings, only the left page changes, wherever its band is.
    bool sameArt = (shownArt == art && artShown) || !left;
    bandOnly = sameArt && !bandRight && !centered;
    redrawTop = !left ? EPD_WIDTH : sameArt ? std::max(shownBandTop, bottom + band) : bottom + band;
    shownBandTop = bottom + band;
    shownArt = (bandRight || centered) ? nullptr : art;
    renderer->drawRectangle(0, bottom, EPD_HEIGHT, band, false);
    // A band at the bottom of a page has a rule along its top, as the notices' rules are
    // drawn, setting it apart from what it is drawn over (the library, an engraving).
    if (!centered) renderer->drawRectangle(NOTICE_SIDE, bottom + band - 1, EPD_HEIGHT - 2 * NOTICE_SIDE, 1, true);
    int baseline = bottom + band - pad - ascender;
    for (const auto &line : wrapped) {
        renderer->drawUiText((EPD_HEIGHT - renderer->uiTextWidth(line.first, line.second, pixels)) / 2, baseline, line.first, pixels, line.second);
        baseline -= lineHeight;
    }
    return bottom + pad + below;
}

// Show the last engraving notice on both pages. With full, the panels refresh fully, as a
// screen the device stays on (file transfer, power off) should. Otherwise the notice takes
// a full refresh the interface owes, as showNotice does.
void NotificationHandler::showSplashNotice(bool full)
{
    Device::getInstance().dropOwedDraws();
    Epd &epd = renderer->epd;
    if (!full && bandOnly) {
        // Update only the band, partially, so the engraving stays as it is, without a flash.
        epd.deferFullRefresh = true;
        epd.DisplayPicturePartial(true, noticeLeft, 0, 0, EPD_HEIGHT, redrawTop);
        epd.deferFullRefresh = false;
        shownUpdates = epd.updates;
        noticeShown();
        return;
    }
    bool owed = epd.idleRefreshPending;
    if (full || owed) {
        epd.forceRefresh();
        epd.idleFullRefresh = true;
    }
    epd.DisplayPictureBoth(noticeLeft, noticeRight);
    epd.idleFullRefresh = false;
    if (owed) epd.idleRefreshPending = false;
    shownUpdates = epd.updates;
    noticeShown();
}

// File transfer gives the card to the computer, as the drive DIPTYX, until it is ejected
// or the cable is unplugged; the device then restarts. The text is on the right page,
// above the USB connector. Entered from the menu before a cable is connected, it asks for
// one on the left page, with Exit above the Page Right button, which leaves.
void NotificationHandler::drawFileTransferNotification(bool cabled)
{
    if (cabled) {
        drawSplashNotice(ENGRAVING_TRANSFER_LEFT, ENGRAVING_TRANSFER_RIGHT, {{_("Connected to computer"), true},
                          {_("Your Diptyx appears as the drive DIPTYX. Add or remove books there, then eject it to return to reading."), false}}, 0, true);
        showSplashNotice(true);
        return;
    }
    // Without a cable, the notice is on the left page, with Exit below it at the right
    // edge, above the Page Right button.
    int pixels = renderer->uiPixels(), ascender, descender, lineHeight;
    renderer->fontHandler.uiLineMetrics(pixels, ascender, descender, lineHeight);
    int pad = std::max(4, pixels / 2);
    int width = renderer->uiTextWidth("Exit", true, pixels) + 4 * pad, height = lineHeight + 2 * pad;
    int top = drawSplashNotice(ENGRAVING_TRANSFER_LEFT, ENGRAVING_TRANSFER_RIGHT, {{_("Connect to your computer"), true},
                      {_("Plug the USB cable into your computer, and your Diptyx will be the drive DIPTYX there."), false}}, height);
    int x = EPD_HEIGHT - NOTICE_SIDE - width, y = top - height;
    renderer->drawPaddedBox(x, y, width, height, 1, true);
    renderer->drawUiText(x + 2 * pad, y + pad - descender, _("Exit"), pixels, true);
    showSplashNotice(true);
}


// Memory ran out (Memory::recover in main.cpp). The notice waits for a press, so, as other
// notices that wait do, it is in the band at the bottom of the left page, with its key above
// the button that answers it: Close, above Page Left, which closes things.
void NotificationHandler::drawMemoryNotice(bool bookClosed)
{
    int pixels = renderer->uiPixels(), ascender, descender, lineHeight;
    renderer->fontHandler.uiLineMetrics(pixels, ascender, descender, lineHeight);
    int pad = std::max(4, pixels / 2);
    int width = renderer->uiTextWidth("Close", true, pixels) + 4 * pad, height = lineHeight + 2 * pad;
    int top = drawSplashNotice(ENGRAVING_ERROR_LEFT, ENGRAVING_ERROR_RIGHT,
                               {{_("Not enough memory"), true},
                                {bookClosed ? _("There was not enough memory, so the book was closed. Close returns to the library.")
                                            : _("There was not enough memory to finish that. Close returns to the menu."), false}},
                               height);
    int x = NOTICE_SIDE, y = top - height;
    renderer->drawPaddedBox(x, y, width, height, 1, true);
    renderer->drawUiText(x + 2 * pad, y + pad - descender, _("Close"), pixels, true);
    showSplashNotice(true);
}

void NotificationHandler::splashWhenSlow()
{
    if (!splashDueAt || splashShown || esp_timer_get_time() < splashDueAt) return;
    splashDueAt = 0;
    drawSplash();
}

void NotificationHandler::drawSplashProgress(int percent)
{
    Device::startupProgress("loading"); // fonts and the library; shown or not (it is not when USB was plugged in at boot)
    splashWhenSlow();
    if (!splashShown || esp_timer_get_time() - splashBarAt < 1000000) return;
    splashBarAt = esp_timer_get_time();
    renderer->framebuffer = Device::getInstance().reader->leftPageFrameBuffer;
    renderer->drawProgressBar(splashBarY, std::min(100, std::max(0, percent)));
    int barHeight = std::max(8, renderer->uiPixels() * 2 / 3);
    renderer->epd.deferFullRefresh = true;
    int barX, barWidth;
    renderer->progressBarSpan(barX, barWidth);
    renderer->epd.DisplayPicturePartial(true, renderer->framebuffer, barX, splashBarY, barX + barWidth, splashBarY + barHeight);
    renderer->epd.deferFullRefresh = false;
}
