#include "cacheStats.h"
#include "profile.h"
#include "lineBreak.h"
#include "contentParser.h"
#include "hyphenator.h"
#include "bidi.h"
#include "bidiStored.h"
#include "orthography.h"
#include <hb.h>
#include "esp_log.h"
#include <stdio.h>
#include <math.h>
#include <algorithm>
#include <climits>
#include <device.h>

static const char *TAG = "contentParser";

namespace {
// Without PSRAM, a layout's text buffer, made once, in what lasts, and lent to each layout's
// parser: made for each, a word's characters were asked for in one piece, which on the X3,
// once the heap had broken up, a layout could fail to have. A buffer that grew in a layout
// moved into its arena, and is let go rather than kept; the next layout makes it again, in
// what lasts. A parser made while the buffer is lent (one within another's layout) makes its
// own. A paragraph's text is gathered on the card (ContentParser::Gathered). A line keeps no
// characters, but for one drawn as it ends (a line held for its paragraph's resolution, or
// reordered), which grows to its length.
struct TextBuffers {
    std::vector<TextCharacter> word;
    bool lent = false;
} spare;

// While no layout has it, it gives way as the caches do: kept in what lasts between books,
// the buffers' 16 KB were two of the X3's pages that a book's opening then lacked.
bool releaseSpare()
{
    if (spare.lent || !spare.word.capacity()) return false;
    std::vector<TextCharacter>().swap(spare.word);
    return true;
}
} // namespace

#if !BOARD_PSRAM
// A layout's paragraphs' text gathered on the card, shared by its parser and the parser's
// copies, and the levels of a paragraph whose lines were held, resolved as it ends.
struct ContentParser::Gathered {
    Bidi::Stored text;
    BookArray<uint8_t> levels{BookArrays::bidi};
};

bool ContentParser::BidiLog::find(int node, int offset, Entry &found) const
{
    for (size_t i = entries.size(); i-- > 0;) {
        Entry e = entries[i];
        if (e.node == node && e.offset == offset) {
            found = e;
            return true;
        }
    }
    return false;
}
#endif

ContentParser::ContentParser(Renderer* renderer)
{
    this->renderer = renderer;
    this->currentLine = 0;
    this->currentTextBlockIndex = 0;
    if (!BOARD_PSRAM && !spare.lent) {
        static bool registered = false;
        if (!registered) Memory::onShortage(releaseSpare);
        registered = true;
        // Lent before it is made: making it may make memory short, and the caches giving way
        // (releaseSpare among them) took back buffers just made, freeing even the one being
        // made, from under its own reserve; Cats in Space's parsers then gathered paragraphs
        // in arrays that grew, and 1,123 chapters were left short. Made, it is kept lent
        // unless making it fails.
        spare.lent = true;
        auto unlend = Memory::onUnwind([] { spare.lent = false; });
        {
            Memory::Region::Use region(Memory::modePool());
            // A word's characters, which grew by doubling as longer ones came.
            spare.word.reserve(WORD_RESERVED);
        }
        word.swap(spare.word);
        borrowed = true;
    } else if (!BOARD_PSRAM) {
        word.reserve(WORD_RESERVED);
    }
}

void ContentParser::restoreFrom(ContentParser &saved)
{
    // The buffers lent to this parser keep their storage, which is as large as the saved text
    // can be, so nothing is allocated.
    std::vector<uint32_t> text = std::move(paragraphText);
    std::vector<Character> characters = std::move(word);
    *this = std::move(saved);
    text.assign(paragraphText.begin(), paragraphText.end());
    characters.assign(word.begin(), word.end());
    paragraphText.swap(text);
    word.swap(characters);
#if !BOARD_PSRAM
    // What was gathered after the state was saved is dropped, as the layout after it is.
    if (gathered) gathered->text.truncate(paragraphFrom + paragraphLength);
#endif
}

ContentParser::~ContentParser()
{
    if (!borrowed) return;
    // Given back emptied, each only if it did not grow, so it is still the block made in what
    // lasts; one that grew is freed with the parser.
    auto giveBack = [](auto &mine, auto &theirs, size_t reserved) {
        if (mine.capacity() != reserved) return;
        mine.clear();
        theirs.swap(mine);
    };
    giveBack(word, spare.word, WORD_RESERVED);
    spare.lent = false;
}

// Return the lines used on this page, counting block spacing and the extra height of the
// line being set as the whole lines they reach into.
int ContentParser::linesUsed() const
{
    int extra = lineEmpty() ? 0 : std::max(0, lineHeight - fontHeight);
    // Floats at the page's foot keep their height from the lines.
    return currentLine + (pageSpacing + extra + footReserved + fontHeight - 1) / fontHeight;
}

// The space at each side of the text and above and below it. The margins are set in
// points, so they keep text clear of the bezel whatever the font size.
static int horizontalMargin()
{
    return Style::pageMargin();
}

static int verticalMargin()
{
    return lround(Device::getInstance().renderSettings.marginsVertical * FontHandler::PANEL_DPI / (72 * SPACING_ONE));
}

void ContentParser::updateMetrics()
{
    // A page is counted in lines of the book font, at the chosen line height; a line set
    // taller or shorter than that moves those after it.
    fontHeight = renderer->fontHandler.currentFont.lineHeight;
    fontHeight = std::max(1, spacingRounded(Device::getInstance().renderSettings.lineHeight, fontHeight));
    // The top margin is counted in pageSpacing. The bottom one is above the status line
    // (page number and battery).
    maxLines = (EPD_WIDTH - verticalMargin() - renderer->statusHeight())/fontHeight;
    if(this->currentLine==0 && pageSpacing==0) pageSpacing = verticalMargin(); // a new page
}

void ContentParser::addSpace(int pixels)
{
    pendingSpace = std::max(pendingSpace, pixels);
}

// Add the space before a line or image, dropping it at the top of a page that the layout
// began, as CSS truncates margins at a page break, but keeping it at the top of one a forced
// break began (a chapter's first page, or break-before), where CSS keeps them: a chapter's
// heading is set as far down its page as the book asks.
void ContentParser::applySpace()
{
    if (currentLine > 0 || pageSpacing > verticalMargin() || forcedBreak) pageSpacing += pendingSpace;
    pendingSpace = 0;
    forcedBreak = false;
}

void ContentParser::startLine(const Style &style, bool firstLine)
{
    if (lineStarted) return;
    lineStarted = true;
    lineDirection = style.paragraphDirection;
    applySpace();
    blockLeft = style.left;
    blockRight = style.right;
    fitLine();
    lineIndent = 0;
    int paragraphIndent = Device::getInstance().renderSettings.paragraphIndent;
    // The first block after a heading starts flush, as is customary.
    bool firstAfterHeading = afterHeading && firstLine;
    if (firstLine) afterHeading = false;
    if (!firstLine) return;
    if (paragraphIndent >= 0 && style.paragraph)
    {
        // The reader's indent replaces the book's on the first line of a paragraph aligned at
        // its start (the left, or in right-to-left text the right), or justified.
        FontHandler::TextStyle em;
        em.pixels = style.pixels;
        // Nor beside a float at its start, such as a drop cap, which begins the line.
        if ((style.align == style.startAlign() || style.align == JUSTIFIED) && !firstAfterHeading && lineLeft == blockLeft)
            lineIndent = spacingOf(paragraphIndent, renderer->fontHandler.textWidth('M', em));
    }
    else lineIndent = style.indent;
    lineBufferWidth = lineIndent;
}

// Whether a word may be cut between a and b: b begins a character of its own, not a mark
// on a, an emoji's skin tone, nor either side of a joiner.
static bool wordStartsCluster(int a, int b)
{
    if (a == 0x200D || b == 0x200D || a == 0x200C || b == 0x200C) return false;
    if (b >= 0x1F3FB && b <= 0x1F3FF) return false;
    switch (hb_unicode_general_category(hb_unicode_funcs_get_default(), b)) {
    case HB_UNICODE_GENERAL_CATEGORY_NON_SPACING_MARK:
    case HB_UNICODE_GENERAL_CATEGORY_SPACING_MARK:
    case HB_UNICODE_GENERAL_CATEGORY_ENCLOSING_MARK:
        return false;
    default:
        return true;
    }
}

static bool closingPunctuation(int c)
{
    switch (c) {
    case ',': case '.': case ';': case ':': case '!': case '?': case ')': case ']': case '}':
    case '\'': case '"': case 0x2019: case 0x201D: case 0x2026: case 0x00BB: case 0x203A:
        return true;
    }
    return false;
}

// Case mapping for the scripts books mostly use: Latin, Greek, and Cyrillic.
static bool isLower(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 0xDF && c <= 0xFF && c != 0xF7) ||
           (c >= 0x100 && c <= 0x17F && c != 0x138 && ((c < 0x139 || c > 0x148) && (c < 0x179) ? (c & 1) : !(c & 1))) ||
           (c >= 0x3B1 && c <= 0x3C9) || (c >= 0x430 && c <= 0x45F);
}

static int toUpper(int c)
{
    if ((c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7) || (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) || (c >= 0x430 && c <= 0x44F)) return c - 0x20;
    if (c == 0x3C2) return 0x3A3;           // final sigma
    if (c == 0xFF) return 0x178;
    if (c >= 0x450 && c <= 0x45F) return c - 0x50;
    if (c >= 0x100 && c <= 0x137 && (c & 1)) return c - 1;
    if (c >= 0x139 && c <= 0x148 && !(c & 1)) return c - 1;
    if (c >= 0x14A && c <= 0x177 && (c & 1)) return c - 1;
    if (c >= 0x179 && c <= 0x17E && !(c & 1)) return c - 1;
    return c;
}

static int toLower(int c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7) || (c >= 0x391 && c <= 0x3A9) || (c >= 0x410 && c <= 0x42F)) return c + 0x20;
    if (c == 0x178) return 0xFF;
    if (c >= 0x400 && c <= 0x40F) return c + 0x50;
    if (c >= 0x100 && c <= 0x137 && !(c & 1)) return c + 1;
    if (c >= 0x139 && c <= 0x148 && (c & 1)) return c + 1;
    if (c >= 0x14A && c <= 0x177 && !(c & 1)) return c + 1;
    if (c >= 0x179 && c <= 0x17E && (c & 1)) return c + 1;
    return c;
}

// Return a character as its style sets it: transformed, with small caps set as smaller
// capitals.
ContentParser::Character ContentParser::character(int index, const Style &style, bool &wordStart) const
{
    int family = renderer->fontHandler.runFamily(style.fontClass, style.namedFamily, style.bodyClass,
                                                 Device::getInstance().renderSettings.fontUsage);
    return character(index, style, wordStart, family);
}

ContentParser::Character ContentParser::character(int index, const Style &style, bool &wordStart, int family) const
{
    return character(index, style, wordStart, family, textContext(style));
}

ContentParser::Character ContentParser::character(int index, const Style &style, bool &wordStart, int family,
                                                  const TextContext &context) const
{
    Character c;
    c.style.pixels = style.pixels;
    c.style.bold = style.bold;
    c.style.italic = style.italic;
    c.style.family = family;
    c.rise = style.rise;
    // Letter-spacing in whole pixels, a fraction carried from character to character within a
    // word (begun afresh at each, so a page laid out from its start sets it alike).
    if (style.letterSpacing == 0 || wordStart) spacingCarry = 0;
    if (style.letterSpacing != 0) {
        int total = spacingCarry + style.letterSpacing;
        c.spacing = total / 64;
        spacingCarry = total - c.spacing * 64;
    }
    if (style.lineHeightPixels == 0) c.lineHeight = spacingRounded(style.lineHeightFactor, style.pixels);
    else c.lineHeight = style.lineHeightPixels;
    bool space = index == ' ' || index == 0x00A0;
    if (style.transform == TRANSFORM_UPPERCASE) index = toUpper(index);
    else if (style.transform == TRANSFORM_LOWERCASE) index = toLower(index);
    else if (style.transform == TRANSFORM_CAPITALIZE && wordStart) index = toUpper(index);
    if (style.smallCaps && isLower(index)) {
        index = toUpper(index);
        c.style.pixels = std::max(1, style.pixels * 4 / 5);
    }
    wordStart = space;
    c.index = index;
    renderer->text.chooseFace(c, context);
    renderer->text.finish(c);
    if (index == 0xFFFC && pendingPicture) {
        c.picture = pendingPicture;
        c.advance = pendingPicture->width;
        c.rise = pendingPictureRise;
    }
    return c;
}

bool ContentParser::setInlinePicture(Image &image, Style &style)
{
    updateMetrics();
    imageSize(image, style);
    if (style.width <= 0 || style.height <= 0) return false;
    // Counted, and limited while a figure is fitted, as a block picture is (parseImage).
    images++;
    imageHeight = style.height;
    if (imageHeightLimit > 0 && style.height > imageHeightLimit) {
        style.width = std::max(1, (int)((int64_t)style.width * imageHeightLimit / style.height));
        style.height = imageHeightLimit;
    }
    auto picture = std::make_shared<InlinePicture>();
    picture->path = image.path();
    picture->base = image.base();
    picture->zip = image.zip;
    picture->width = style.width;
    picture->height = style.height;
    // Its foot on the baseline, or as vertical-align sets it against the text's face: its
    // middle at half the x-height above the baseline, its top at the ascender (text-top),
    // its foot at the descender (text-bottom); or against the line box (top, bottom), once
    // the line is complete.
    bool start = false;
    Character strut = character(' ', style, start);
    int ascender, descender, height;
    renderer->fontHandler.textMetrics(strut.style, ascender, descender, height);
    int h = style.height;
    pendingStrutAscent = ascender;
    pendingStrutDescent = descender;
    picture->lineAlign = style.pictureAlign == Style::ALIGN_TOP ? 1 : style.pictureAlign == Style::ALIGN_BOTTOM ? 2 : 0;
    pendingPictureRise = style.pictureAlign == Style::ALIGN_MIDDLE ? renderer->fontHandler.xHeight(strut.style) / 2 - h / 2 :
                         style.pictureAlign == Style::ALIGN_TEXT_TOP ? ascender - h :
                         style.pictureAlign == Style::ALIGN_TEXT_BOTTOM ? descender : style.rise;
    pendingPicture = picture;
    return true;
}

bool ContentParser::pictureNeedsNextPage() const
{
    if (!pendingPicture) return false;
    int ascender = pendingStrutAscent, descender = pendingStrutDescent;
    int h = pendingPicture->height, rise = pendingPictureRise;
    bool boxAligned = pendingPicture->lineAlign != 0;
    int above = std::max({lineEmpty() ? 0 : lineAscent, ascender, boxAligned ? 0 : h + rise});
    int below = std::max({lineEmpty() ? 0 : lineDescent, -descender, boxAligned ? 0 : -rise});
    int tall = std::max({above + below, boxAligned ? h : 0, lineTopTall, lineBottomTall});
    // Something above it on this page, and its line would reach past the page's foot.
    bool setAbove = currentLine > 0 || lineTop() > verticalMargin() || !floats.empty();
    return setAbove && lineTop() + tall > textBottom();
}

void ContentParser::setInlineBox(int width, int height, int baseline, std::shared_ptr<std::vector<unsigned char>> pixels,
                                 std::shared_ptr<const BoxSource> box, int sourceX, int sourceY, const Style &style)
{
    updateMetrics();
    auto picture = std::make_shared<InlinePicture>();
    picture->width = width;
    picture->height = height;
    picture->pixels = pixels;
    picture->box = box;
    picture->sourceX = sourceX;
    picture->sourceY = sourceY;
    bool start = false;
    Character strut = character(' ', style, start);
    int ascender, descender, lineHeight;
    renderer->fontHandler.textMetrics(strut.style, ascender, descender, lineHeight);
    pendingStrutAscent = ascender;
    pendingStrutDescent = descender;
    // Its baseline on the line's, or as vertical-align sets it, as a picture's foot is.
    int below = height - baseline;
    picture->lineAlign = style.pictureAlign == Style::ALIGN_TOP ? 1 : style.pictureAlign == Style::ALIGN_BOTTOM ? 2 : 0;
    pendingPictureRise = style.pictureAlign == Style::ALIGN_MIDDLE ? renderer->fontHandler.xHeight(strut.style) / 2 - height / 2 :
                         style.pictureAlign == Style::ALIGN_TEXT_TOP ? ascender - height :
                         style.pictureAlign == Style::ALIGN_TEXT_BOTTOM ? descender : style.rise - below;
    pendingPicture = picture;
}

void ContentParser::drawInlinePicture(const InlinePicture &picture, int x, int baseline)
{
    if (picture.pixels) {
        renderer->copyRect(picture.pixels->data(), picture.sourceX, picture.sourceY, picture.width, picture.height, x,
                           EPD_WIDTH - baseline - picture.height);
        return;
    }
    if (picture.box) {
        if (owedBoxes) owedBoxes->push_back({picture.box, x, EPD_WIDTH - baseline - picture.height, renderer->framebuffer});
        return;
    }
    if (picture.path.empty()) return;
    Image image(picture.path, picture.base);
    image.zip = picture.zip;
    // The page row of the framebuffer's baseline is EPD_WIDTH - baseline (drawImage).
    image.draw(*renderer, x, EPD_WIDTH - baseline - picture.height, picture.width, picture.height, false);
}

int ContentParser::characterWidth(const Character &c) const
{
    return renderer->text.width(c);
}

const TextContext &ContentParser::textContext(const Style &style) const
{
    if (style.language == lastContextLanguage && style.namedFamily == lastContextNamed &&
        style.fontClass == lastContextClass && lineDirection == lastContextDirection && bidiParagraph == lastContextParagraph)
        return lastContext;
    lastContextLanguage = style.language;
    lastContextNamed = style.namedFamily;
    lastContextClass = style.fontClass;
    lastContextDirection = lineDirection;
    lastContextParagraph = bidiParagraph;
    TextContext &context = lastContext;
    context = TextContext();
    context.namedFamily = style.namedFamily;
    context.language = Hyphenator::languageTag(style.language);
    context.orthography = Orthography::find(context.language);
    context.fontClass = style.fontClass >= OutlineFont::SERIF && style.fontClass <= OutlineFont::MONOSPACE
                            ? style.fontClass : OutlineFont::SERIF;
    context.alwaysResolve = lineDirection != DIRECTION_LTR;
    context.base = lineDirection == DIRECTION_RTL ? 1 : lineDirection == DIRECTION_AUTO ? bidiParagraph : 0;
    return context;
}

void ContentParser::addCharacter(const Character &c)
{
    int ascender, descender, height;
    renderer->fontHandler.textMetrics(c.style, ascender, descender, height);
    // As CSS sets a line: the text's line height (the book's, else its font's), less the
    // height of its glyphs, is leading, half above them and half below; the reader's line
    // height scales it. Raised and lowered text (superscripts, subscripts) is measured at the
    // baseline, so it may reach into the leading and the lines of a paragraph with footnote
    // marks stay evenly spaced.
    int used = spacingRounded(Device::getInstance().renderSettings.lineHeight, c.lineHeight >= 0 ? c.lineHeight : height);
    int leading = used - (ascender - descender);
    lineAscent = std::max(lineAscent, ascender + leading / 2);
    lineDescent = std::max(lineDescent, -descender + leading - leading / 2);
    if (c.picture && c.picture->lineAlign == 1) lineTopTall = std::max(lineTopTall, c.picture->height);
    else if (c.picture && c.picture->lineAlign == 2) lineBottomTall = std::max(lineBottomTall, c.picture->height);
    else if (c.picture) {
        // A picture's height is its own, whatever the line height.
        lineAscent = std::max(lineAscent, c.picture->height + c.rise);
        lineDescent = std::max(lineDescent, -c.rise);
    }
    lineHeight = std::max(0, lineAscent + lineDescent);
    // Whether the line is drawn as it is set is settled by its first character: its record,
    // where the measuring found it, says so.
    if (lineAdds == 0) {
        const LineRecord *record = placeLines ? lineRecord(const_cast<LineTable *>(placeLines)) : nullptr;
        drawingLine = record && record->known && record->streamed ? record : nullptr;
    }
    if (drawingLine) {
        // Drawn now, placed as drawLine would place it, if it is one that stays on the line.
        const LineRecord &r = *drawingLine;
        if (lineAdds >= r.first && lineAdds < r.first + r.end) {
            if (lineAdds == r.first) {
                drawX = r.x;
                drawSpaces = 0;
            }
            // In its page's frame, which the HTML parser may not have moved to yet.
            unsigned char *framebuffer = renderer->framebuffer;
            renderer->framebuffer = placeLines->frames[linePage - placeLines->page];
            if (c.picture) {
                int rise = c.picture->lineAlign == 1 ? r.ascent - c.picture->height : c.picture->lineAlign == 2 ? -r.descent : c.rise;
                drawInlinePicture(*c.picture, drawX, r.baseline + rise);
            }
            drawX += renderer->text.draw(drawX, r.baseline, c, false);
            if (c.index == ' ' && r.spaces) {
                drawX += r.extra / r.spaces + (drawSpaces < r.extra % r.spaces);
                drawSpaces++;
            }
            renderer->framebuffer = framebuffer;
        }
    } else if (keepCharacters || (placeLines && linePage >= placeLines->page - 1)) {
        // Kept to be drawn as it ends: drawing, a line of the spread no measuring recorded, or
        // begun on the page before it.
        line.push_back(c);
    }
    lineAdds++;
    int width = characterWidth(c);
    lineBufferWidth += width;
    noteCharacter(c, width);
    if (c.index != ' ') lineHasText = true;
    lineOnlyMarker = false;
}

ContentParser::LineRecord *ContentParser::lineRecord(LineTable *table) const
{
    if (!table) return nullptr;
    int page = linePage - table->page;
    // Only the pages drawn: a single page's layout lays the next out only up to where it ends.
    if (page < 0 || page >= BOARD_PAGES || !table->frames[page] || currentLine < 0 || currentLine >= LINES_MOST) return nullptr;
    return &table->lines[page][currentLine];
}

void ContentParser::noteCharacter(const Character &c, int width)
{
    bool space = c.index == ' ';
    // A word begins after a space, at the line's start, or where the line may break before
    // it: the line as it was is kept, for the word carried away.
    if (!space && (track.count == 0 || track.last == ' ' || breakBetween(track.last, c.index))) {
        tailAt = track;
        tailCount = 0;
        tailOverflowed = false;
    }
    if (space) {
        tailCount = 0;
        tailOverflowed = false;
    } else if (tailCount < TAIL_MOST) {
        tail[tailCount++] = c;
    } else {
        tailOverflowed = true;
    }
    track.count++;
    track.last = c.index;
    track.width += width;
    if (space) {
        track.trailing++;
        track.trailingWidth += width;
        track.spaces++;
    } else {
        track.trailing = 0;
        track.trailingWidth = 0;
        track.lastSpacing = c.spacing;
    }
    Bidi::Class k = Bidi::classOf(c.index);
    track.resolving |= Bidi::needsResolving(k);
    // The first strong letter outside isolates, as Bidi::firstStrongLevel finds it.
    if (track.firstStrong == -1) {
        if (k == Bidi::LRI || k == Bidi::RLI || k == Bidi::FSI) track.firstIsolates++;
        else if (k == Bidi::PDI) {
            if (track.firstIsolates > 0) track.firstIsolates--;
        } else if (k == Bidi::B) track.firstStrong = -2;
        else if (track.firstIsolates == 0) {
            if (k == Bidi::L) track.firstStrong = 0;
            else if (k == Bidi::R || k == Bidi::AL) track.firstStrong = 1;
        }
    }
    // The last strong letter outside embeddings and isolates, as finishLine finds it.
    if ((k >= Bidi::LRE && k <= Bidi::RLO) || (k >= Bidi::LRI && k <= Bidi::FSI)) track.lastDepth++;
    else if ((k == Bidi::PDF || k == Bidi::PDI) && track.lastDepth > 0) track.lastDepth--;
    else if (track.lastDepth == 0 && (k == Bidi::L || k == Bidi::R || k == Bidi::AL)) track.lastStrong = k;
}

void ContentParser::clearLineTrack()
{
    track = LineTrack();
    tailAt = LineTrack();
    tailCount = 0;
    tailOverflowed = false;
    lineAdds = lineFirst = 0;
    drawingLine = nullptr;
}

#ifdef DIPTYX_SIMULATOR
void ContentParser::checkLineTrack(const char *where) const
{
    size_t end = line.size();
    int trailingWidth = 0;
    while (end > 0 && line[end - 1].index == ' ') trailingWidth += characterWidth(line[--end]);
    int spaces = 0, lastStrong = -1, depth = 0;
    bool resolving = false;
    std::vector<uint8_t> classes(line.size());
    for (size_t i = 0; i < line.size(); i++) {
        Bidi::Class c = Bidi::classOf(line[i].index);
        classes[i] = c;
        resolving |= Bidi::needsResolving(c);
        if (i < end) {
            spaces += line[i].index == ' ';
            if ((c >= Bidi::LRE && c <= Bidi::RLO) || (c >= Bidi::LRI && c <= Bidi::FSI)) depth++;
            else if ((c == Bidi::PDF || c == Bidi::PDI) && depth > 0) depth--;
            else if (depth == 0 && (c == Bidi::L || c == Bidi::R || c == Bidi::AL)) lastStrong = c;
        }
    }
    int first = Bidi::firstStrongLevel(reinterpret_cast<const Bidi::Class *>(classes.data()), 0, end, -1);
    int tracked = track.firstStrong >= 0 ? track.firstStrong : -1;
    bool same = (int)line.size() == track.count && (int)end == track.count - track.trailing &&
                trailingWidth == track.trailingWidth && (end == 0 || line[end - 1].spacing == track.lastSpacing) &&
                spaces == track.spaces - track.trailing && lastStrong == track.lastStrong && first == tracked &&
                (line.empty() || line.back().index == track.last) &&
                // The bidirectional algorithm's characters other than the trailing spaces: none.
                resolving == track.resolving;
    if (same) return;
    fprintf(stderr, "linetrack %s: count %zu/%d end %zu/%d trailing %d/%d spaces %d/%d last %d/%d first %d/%d resolving %d/%d\n",
            where, line.size(), track.count, end, track.count - track.trailing, trailingWidth, track.trailingWidth, spaces,
            track.spaces - track.trailing, lastStrong, track.lastStrong, first, tracked, resolving, track.resolving);
    abort();
}
#endif


void ContentParser::finishLine(bool draw, int align, bool wrapped)
{
    ProfileSpan span(PROFILE_LINE);
#ifdef DIPTYX_SIMULATOR
    // Where the line's characters were kept, what was tracked of them is what they say.
    if ((int)line.size() == track.count) checkLineTrack("finishLine");
#endif
    // A line's trailing spaces are not set.
    int width = lineBufferWidth - track.trailingWidth;
    size_t end = track.count - track.trailing;
    // No letter-spacing ends a line (CSS Text).
    if (end > 0) width -= track.lastSpacing;
    // Pictures aligned to the line box's top or bottom: the line grows below its other
    // content to hold the tallest at its top, and above it for the tallest at its foot.
    if (lineTopTall > lineAscent + lineDescent) lineDescent = lineTopTall - lineAscent;
    if (lineBottomTall > lineAscent + lineDescent) lineAscent = lineBottomTall - lineDescent;
    lineHeight = std::max(0, lineAscent + lineDescent);
    // A line taller or shorter than one of the book font moves the lines after it.
    if (!lineEmpty()) pageSpacing += lineHeight - fontHeight;
    // A paragraph of direction auto takes it from its first strong letter (rules P2 and P3),
    // whichever line that is on, and keeps it; one with none on its first lines sets them
    // left to right, as P3 would were there none at all. (Resolved whole, the paragraph
    // takes it from its first strong letter wherever it is.)
    if (lineDirection == DIRECTION_AUTO && bidiParagraph < 0 && end > 0)
        bidiParagraph = track.firstStrong >= 0 ? track.firstStrong : -1;
    // The line's last strong letter outside embeddings and isolates begins the next line's
    // resolution, for a paragraph resolved a line at a time.
    int lastStrong = track.lastStrong >= 0 ? track.lastStrong : bidiBefore;
    if (end > 0) {
        widestLine = std::max(widestLine, lineLeft + std::max(0, lineIndent) + width);
        lastBaselineRow = (currentLine + 1) * fontHeight + pageSpacing - lineDescent;
    }
    // Its record, as the measuring keeps it for the drawing: where drawLine would place it,
    // for a line it draws in order, neither held for its paragraph nor reordered.
    if (recordLines || placeLines) {
        LineRecord record;
        record.known = true;
        int left = horizontalMargin() + lineLeft, room = EPD_HEIGHT - left - horizontalMargin() - lineRight;
        int level = lineDirection == DIRECTION_RTL ? 1 : lineDirection == DIRECTION_AUTO ? std::max(bidiParagraph, 0) : 0;
        bool held = paragraphLength > 0 && paragraphFits() && (lineDirection != DIRECTION_LTR || paragraphBidi);
        bool reordered = level == 1 || bidiBefore == Bidi::R || bidiBefore == Bidi::AL || track.resolving;
        record.streamed = !held && !reordered && end <= 0xFFFF && lineFirst <= 0xFFFF;
        int x = std::max(horizontalMargin(), left + lineIndent);
        if (align == RIGHT_ALIGN) x = left + room - width;
        if (align == CENTERED) x = left + (room - width) / 2;
        int spaces = 0, extra = 0;
        if (align == JUSTIFIED && wrapped) {
            spaces = track.spaces - track.trailing;
            extra = std::max(0, room - width);
            if (extra > room / 3) spaces = 0;   // too loose: leave it ragged
        }
        record.x = (int16_t)x;
        record.baseline = (int16_t)(EPD_WIDTH - (currentLine + 1) * fontHeight - pageSpacing + lineDescent);
        record.ascent = (int16_t)lineAscent;
        record.descent = (int16_t)lineDescent;
        record.extra = (int16_t)extra;
        record.spaces = (uint16_t)spaces;
        record.first = (uint16_t)lineFirst;
        record.end = (uint16_t)end;
        if (LineRecord *kept = lineRecord(recordLines)) *kept = record;
#ifdef DIPTYX_SIMULATOR
        // Drawing, the line is the one the measuring recorded.
        if (const LineRecord *measured = lineRecord(const_cast<LineTable *>(placeLines)); measured && measured->known &&
            !(*measured == record)) {
            fprintf(stderr, "linetable: page %d line %d drawn otherwise than measured: x %d/%d baseline %d/%d first %d/%d end %d/%d streamed %d/%d ascent %d/%d descent %d/%d; spacing %d\n",
                    linePage, currentLine, measured->x, record.x, measured->baseline, record.baseline, measured->first, record.first,
                    measured->end, record.end, measured->streamed, record.streamed, measured->ascent, record.ascent,
                    measured->descent, record.descent, pageSpacing);
            abort();
        }
#endif
    }
#if !BOARD_PSRAM
    // Measuring, the paragraph of a line the drawing will hold is resolved as it ends, the
    // HTML parser reading on to there (holdingLines).
    if (recordBidi && end > 0 && !paragraphHeld && paragraphLength > 0 && (lineDirection != DIRECTION_LTR || paragraphBidi)) {
        paragraphHeld = true;
        heldDirection = lineDirection;
    }
#endif
    // A line drawn as it was set is drawn already.
    if(draw && end > 0 && !drawingLine)
    {
        HeldLine held;
        held.end = end;
        held.left = horizontalMargin() + lineLeft;
        held.room = EPD_HEIGHT - held.left - horizontalMargin() - lineRight;
        held.baseline = EPD_WIDTH-(this->currentLine+1)*fontHeight-pageSpacing + lineDescent;
        held.ascent = lineAscent;
        held.descent = lineDescent;
        held.width = width;
        held.align = align;
        held.indent = lineIndent;
        held.wrapped = wrapped;
        held.direction = lineDirection;
        held.paragraph = lineDirection == DIRECTION_RTL ? 1 : lineDirection == DIRECTION_AUTO ? std::max(bidiParagraph, 0) : 0;
        held.before = bidiBefore;
        held.after = bidiAfter;
        held.framebuffer = renderer->framebuffer;
        // A line of a paragraph that needs the algorithm waits for its paragraph's end. The
        // lines of a left-to-right paragraph before its first right-to-left letter, Arabic
        // number, or formatting character need not: resolved whole, none of them can be
        // anything but left to right, as nothing before them is.
        bool holds = paragraphLength > 0 && paragraphFits() && (lineDirection != DIRECTION_LTR || paragraphBidi);
#if !BOARD_PSRAM
        // Its paragraph resolved by the measuring, it is drawn now, from the levels logged.
        BidiLog::Entry logged;
        if (holds && placeBidi && placeBidi->find(paragraphNode, paragraphOffset, logged)) {
            holds = false;
            if (logged.whole) {
                bidiLineFromLevels(line, end, logged.level, placeBidi->levels, logged.at, logged.length);
                drawLine(held, line, logged.level);            } else drawLine(held, line, bidiLine(held, line));
        } else
#endif
        if (holds)
        {
            held.chars = std::move(line);
            // Without PSRAM, held at its own length: a paragraph's lines wait together.
            if (!BOARD_PSRAM) held.chars.shrink_to_fit();
            heldLines.push_back(std::move(held));        }
        else drawLine(held, line, bidiLine(held, line));
    }
    bidiBefore = lastStrong;
    bidiAfter = -1;
    this->currentLine++;
    line.clear();
    clearLineTrack();
    // A line's characters, at 60 bytes each: with PSRAM, room for a typical line. Without it, a
    // line keeps its characters only to be drawn as it ends, and grows to its length.
#if BOARD_PSRAM
    line.reserve(100);
#endif
    lineBufferWidth=0;
    lineIndent=0;
    lineHeight = 0;
    lineAscent = 0;
    lineDescent = 0;
    lineTopTall = lineBottomTall = 0;
    lineHasText = false;
    lineOnlyMarker = false;
    lineStarted = false;
}

// Draw a line, in visual order when paragraph is 0 or more (walked from bidiLevels, which
// also mirror): from the right in a right-to-left paragraph, its first line's indent there,
// and its last line, justified, against it.
void ContentParser::drawLine(const HeldLine &held, const LineChars &chars, int paragraph)
{
    unsigned char *framebuffer = renderer->framebuffer;
    renderer->framebuffer = held.framebuffer;
    int align = held.align;
    size_t end = held.end;
    int left = held.left, room = held.room, width = held.width, baseline = held.baseline;
    bool rtl = paragraph == 1;
    if(rtl && align == LEFT_ALIGN && held.direction == DIRECTION_AUTO) align = RIGHT_ALIGN;
    int x = std::max(horizontalMargin(), left + (rtl ? 0 : held.indent));
    if(align==RIGHT_ALIGN || (rtl && align==JUSTIFIED && !held.wrapped)) x = left + room - width;
    if(align==CENTERED) x = left + (room - width) / 2;
    // A justified line's spaces share the room left, the first ones a pixel more.
    int spaces = 0, extra = 0;
    if(align==JUSTIFIED && held.wrapped)
    {
        for(size_t i = 0; i < end; i++) spaces += chars[i].index == ' ';
        extra = std::max(0, room - width);
        if(extra > room / 3) spaces = 0; // too loose: leave it ragged
    }
    int spacesSeen = 0;
    auto drawAt = [&](size_t i) {
        const Character c = chars[i];
        if (c.picture) {
            int rise = c.picture->lineAlign == 1 ? held.ascent - c.picture->height :
                       c.picture->lineAlign == 2 ? -held.descent : c.rise;
            drawInlinePicture(*c.picture, x, baseline + rise);
        }
        // A character at an odd level is drawn mirrored (rule L4): "(" as ")".
        x += renderer->text.draw(x, baseline, c, paragraph >= 0 && ((uint8_t)bidiLevels[i] & 1));
        if(c.index == ' ' && spaces)
        {
            x += extra / spaces + (spacesSeen < extra % spaces);
            spacesSeen++;
        }
    };
    if (paragraph >= 0) Bidi::visualEach(bidiLevels, 0, end, drawAt);
    else
        for (size_t i = 0; i < end; i++) drawAt(i);
    renderer->framebuffer = framebuffer;
}

#if !BOARD_PSRAM
#ifdef DIPTYX_SIMULATOR
// The simulator's (tools/simulator/host/sim.h): while one lives, this thread's allocations are
// the host's, outside the device's heap.
namespace Sim {
struct HostMemory {
    HostMemory();
    ~HostMemory();
};
}
// The simulator's check of a paragraph resolved on the card: resolved again in memory (the
// host's, not the modeled heap's or pools', as Bidi::resolve's vectors were, which took 4 KB
// of the layout's arena), from what was gathered, each level the same.
static void checkResolved(const Bidi::Stored &text, size_t from, size_t n, int base, const BookArray<uint8_t> &out,
                          size_t at, int level)
{
    Memory::OutsidePools outside;
    Sim::HostMemory host;
    Bidi::Class *classes = static_cast<Bidi::Class *>(malloc(n + 1));
    uint32_t *codes = static_cast<uint32_t *>(malloc(4 * n + 4));
    uint8_t *levels = static_cast<uint8_t *>(malloc(n + 1));
    for (size_t i = 0; i < n; i++) {
        classes[i] = (Bidi::Class)(uint8_t)text.classes[from + i];
        codes[i] = 0;
    }
    for (size_t i = 0; i < text.brackets.size(); i++) {
        Bidi::Stored::Bracket b = text.brackets[i];
        if (b.at >= from && b.at < from + n) codes[b.at - from] = b.code;
    }
    int expected = Bidi::resolve(classes, codes, n, base, levels);
    bool same = expected == level;
    size_t i = 0;
    for (; same && i < n; i++) same = levels[i] == (uint8_t)out[at + i];
    if (!same) {
        fprintf(stderr, "bidi: a paragraph of %u resolved on the card differs from memory's, level %d/%d, at %u\n", (unsigned)n,
                level, expected, (unsigned)i);
        abort();
    }
    free(classes);
    free(codes);
    free(levels);
}
#endif

void ContentParser::noteClass(int c)
{
    paragraphBidi |= Bidi::needsResolving((Bidi::Class)c);
    paragraphLeft |= c == Bidi::L;
    paragraphExplicit |= c >= Bidi::LRE && c <= Bidi::PDI;
}

int ContentParser::collectText(int node, const std::vector<int> &text, bool skipped)
{
    if (paragraphLength == 0) {
        paragraphNode = node;
        paragraphOffset = 0;
        paragraphGathered = gathering();
    }
    collectedNode = node;
    int base = paragraphLength;
    collectedBase = base;
    if (paragraphGathered && !gathered) gathered = std::make_shared<Gathered>();
    if (paragraphGathered) {
        // The store is the paragraph's from paragraphFrom on: what follows it there was dropped
        // by a state restored, or is the end of a layout tried and not kept.
        gathered->text.truncate(paragraphFrom + paragraphLength);
        for (int c : text) {
            gathered->text.add((uint32_t)c);
            noteClass(Bidi::classOf((uint32_t)c));
        }
    } else
        for (int c : text) noteClass(Bidi::classOf((uint32_t)c));
    paragraphLength += text.size();
    if (skipped)
        for (size_t i = text.size(); i-- > 0;)
            if (text[i] == '\n') {
                base -= endBidiParagraph(false, base + i + 1);
                noteRest(text, i + 1);
                break;
            }
    return base;
}

void ContentParser::noteRest(const std::vector<int> &text, size_t from)
{
    if (paragraphGathered) return;   // noted from what was gathered (endBidiParagraph)
    for (size_t i = from; i < text.size(); i++) noteClass(Bidi::classOf((uint32_t)text[i]));
}

int ContentParser::endBidiParagraph(bool block, int keepFrom)
{
    releaseHeldLines(true);
    bidiBefore = -1;
    if (block) bidiParagraph = -1;
    int moved = 0;
    if (keepFrom >= 0 && keepFrom <= paragraphLength) {
        // What follows keepFrom begins the next paragraph, in the node gathered last.
        paragraphFrom += keepFrom;
        paragraphLength -= keepFrom;
        moved = keepFrom;
        paragraphNode = collectedNode;
        paragraphOffset = keepFrom - collectedBase;
        collectedBase -= keepFrom;
    } else {
        paragraphFrom += paragraphLength;
        paragraphLength = 0;
    }
    // With no saved state sharing it, what was gathered is spent once no paragraph is open.
    // (Paragraphs begun one after another in a preformatted block's lines leave it to grow
    // with what the layout reads, on the card.)
    if (gathered && gathered.use_count() == 1 && paragraphLength == 0) {
        gathered->text.clear();
        paragraphFrom = 0;
    }
    paragraphBidi = paragraphLeft = paragraphExplicit = false;
    // The flags of what follows keepFrom: from what was gathered, else from the node's text
    // (noteRest, which the callers call after this).
    if (gathered && paragraphGathered)
        for (int i = 0; i < paragraphLength; i++) noteClass(gathered->text.classes[paragraphFrom + i]);
    if (paragraphLength == 0) paragraphGathered = false;
    return moved;
}

void ContentParser::releaseHeldLines(bool whole)
{
    bool measured = recordBidi && paragraphHeld;
    if (heldLines.empty() && !measured) return;
    ProfileSpan span(PROFILE_BIDI);
    int direction = measured ? heldDirection : heldLines.front().direction;
    // A right-to-left paragraph whose strong letters are all right to left, without explicit
    // formatting, resolves a line at a time as it does whole: its neutrals lie between right-
    // to-left letters, numbers (which rule N1 counts as such), or the paragraph's own
    // direction, and its numbers are at level 2 either way. It is spared resolving whole.
    if (whole && direction != DIRECTION_LTR && !paragraphLeft && !paragraphExplicit) whole = false;
    // Resolved whole only from its text gathered; a paragraph not gathered (drawing, where the
    // measuring should have logged it) is resolved a line at a time.
    whole = whole && gathered && paragraphGathered;
    int base = direction == DIRECTION_RTL ? 1 : direction == DIRECTION_AUTO ? -1 : 0;
    if (measured) {
        // Measuring, the paragraph's levels are logged for the drawing, which draws its lines
        // as they end.
        paragraphHeld = false;
        BidiLog::Entry entry;
        entry.node = paragraphNode;
        entry.offset = paragraphOffset;
        entry.whole = whole;
        entry.at = (uint32_t)recordBidi->levels.size();
        entry.length = (uint32_t)paragraphLength;
        if (whole) {
            entry.level = (int8_t)gathered->text.resolve(paragraphFrom, (size_t)paragraphLength, base, recordBidi->levels, entry.at);
#ifdef DIPTYX_SIMULATOR
            checkResolved(gathered->text, paragraphFrom, (size_t)paragraphLength, base, recordBidi->levels, entry.at, entry.level);
#endif
        }
        recordBidi->entries.push_back(entry);        if (heldLines.empty()) return;
    }
    if (whole) {
        int paragraph = gathered->text.resolve(paragraphFrom, (size_t)paragraphLength, base, gathered->levels, 0);
#ifdef DIPTYX_SIMULATOR
        checkResolved(gathered->text, paragraphFrom, (size_t)paragraphLength, base, gathered->levels, 0, paragraph);
#endif
        for (const HeldLine &held : heldLines) {
            bidiLineFromLevels(held.chars, held.end, paragraph, gathered->levels, 0, (size_t)paragraphLength);
            drawLine(held, held.chars, paragraph);
        }
    } else
        for (const HeldLine &held : heldLines) drawLine(held, held.chars, bidiLine(held, held.chars));
    heldLines.clear();
}

void ContentParser::bidiLineFromLevels(const LineChars &chars, size_t end, int paragraph, const BookArray<uint8_t> &levels,
                                       size_t at, size_t length)
{
    // Each character takes its level in the paragraph. A run of characters the layout added
    // (a list marker, a tab) is resolved alone, at the paragraph's level, as a marker is
    // outside the paragraph's text.
    bidiLevels.resize(end);
    for (size_t i = 0; i < end;) {
        Character c = chars[i];
        int place = c.bidiIndex;
        if (place >= 0 && place < (int)length) {
            bidiLevels[i] = levels[at + place];
#ifdef __LINUX__
            // On the host, each character must be of the class its place's has, or a hyphen
            // that a line break added after it.
            bool hyphen = i > 0 && c.bidiIndex == chars[i - 1].bidiIndex;
            if (!hyphen && gathered && paragraphGathered && paragraphFrom + place < gathered->text.size() &&
                (int)gathered->text.classes[paragraphFrom + place] != (int)Bidi::classOf(c.index)) {
                fprintf(stderr, "bidi: character U+%04X at %d is not of its paragraph's class there\n", c.index, place);
                abort();
            }
#endif
            i++;
            continue;
        }
#ifdef __LINUX__
        if (place >= 0) {
            fprintf(stderr, "bidi: character U+%04X at %d is outside its paragraph's text\n", c.index, place);
            abort();
        }
#endif
        size_t from = i;
        while (i < end && chars[i].bidiIndex < 0) i++;
        bidiText.resize(i - from);
        bidiClasses.resize(i - from);
        for (size_t k = from; k < i; k++) {
            bidiText[k - from] = chars[k].index;
            bidiClasses[k - from] = Bidi::classOf(bidiText[k - from]);
        }
        std::vector<uint8_t> run(i - from);
        Bidi::resolve(reinterpret_cast<const Bidi::Class *>(bidiClasses.data()), bidiText.data(), i - from, paragraph, run.data());
        for (size_t k = from; k < i; k++) bidiLevels[k] = run[k - from];
    }
    Bidi::lineLevelsOf([&](size_t i) { return Bidi::classOf(chars[i].index); }, 0, end, paragraph, bidiLevels);
}

ContentParser::LineChars &ContentParser::LineChars::operator=(const LineChars &other)
{
    if (this == &other) return *this;
    chars.clear();
    parked.clear();
    for (size_t i = 0; i < other.size(); i++) parked.push_back(other.isParked ? other.parked[i] : other.chars[i]);
    isParked = true;
    pictures = other.pictures;
    shapedWords = other.shapedWords;
    return *this;
}

void ContentParser::LineChars::unpark()
{
    if (!isParked) return;
    chars.clear();
    for (size_t i = 0; i < parked.size(); i++) chars.push_back(parked[i]);
    parked.clear();
    isParked = false;
}

ContentParser::Character ContentParser::LineChars::operator[](size_t i) const
{
    Packed p = isParked ? parked[i] : chars[i];
    Character c;
    c.index = p.index;
    c.bidiIndex = p.bidiIndex;
    c.style = p.style;
    c.rise = p.rise;
    c.advance = p.advance;
    c.width = p.width;
    c.lineHeight = p.lineHeight;
    c.spacing = p.spacing;
    c.shapedPart = p.shapedPart;
    if (p.picture >= 0) c.picture = pictures[p.picture];
    if (p.shaped >= 0) c.shaped = shapedWords[p.shaped];
    return c;
}

void ContentParser::LineChars::push_back(const Character &c)
{
    Packed p{c.index, c.bidiIndex, c.style, c.rise, c.advance, c.width, c.lineHeight, c.spacing, -1, -1, c.shapedPart};
    if (c.picture) {
        p.picture = (int16_t)pictures.size();
        pictures.push_back(c.picture);
    }
    if (c.shaped) {
        p.shaped = (int16_t)shapedWords.size();
        shapedWords.push_back(c.shaped);
    }
    unpark();
    chars.push_back(p);
}

void ContentParser::LineChars::resize(size_t n)
{
    unpark();
    // The lists lose what the characters left out held: theirs are the lists' last.
    for (size_t i = n; i < chars.size(); i++) {
        Packed p = chars[i];
        if (p.picture >= 0 && (size_t)p.picture < pictures.size()) pictures.resize(p.picture);
        if (p.shaped >= 0 && (size_t)p.shaped < shapedWords.size()) shapedWords.resize(p.shaped);
    }
    if (n < chars.size()) chars.resize(n);
}

void ContentParser::LineChars::clear()
{
    chars.clear();
    parked.clear();
    isParked = false;
    pictures.clear();
    shapedWords.clear();
}
#else
int ContentParser::collectText(int node, const std::vector<int> &text, bool skipped)
{
    if (paragraphLength == 0) paragraphNode = node;
    collectedNode = node;
    // A paragraph this node takes past the limit keeps only the end of the node's text, from
    // after a preformatted line break in it that begins another paragraph, and at most what
    // the array was made to hold. Gathered whole first, a node of 1,000 characters after 500
    // (Fugitive Telemetry, page 7) grew the array to 6 KB in one piece, which the X3's heap
    // lacked, and the rest of the chapter was left out.
    size_t from = 0;
    if (paragraphLength + text.size() > (size_t)BIDI_PARAGRAPH_LIMIT) {
        paragraphDropped += paragraphText.size();
        paragraphText.clear();
        if (skipped)
            for (size_t i = text.size(); i-- > 0;)
                if (text[i] == '\n') {
                    from = i + 1;
                    break;
                }
        const size_t kept = BIDI_PARAGRAPH_LIMIT + 256;
        if (text.size() - from > kept) from = text.size() - kept;
        paragraphDropped += from;
    }
    int base = paragraphLength;
    paragraphText.insert(paragraphText.end(), text.begin() + from, text.end());
    paragraphLength += text.size();
    noteParagraphText(paragraphText.data() + paragraphText.size() - (text.size() - from), text.size() - from);
    // Lines held for a paragraph that turns out too long are drawn each on its own.
    if (!paragraphFits()) releaseHeldLines(false);
    if (skipped)
        for (size_t i = text.size(); i-- > 0;)
            if (text[i] == '\n') {
                base -= endBidiParagraph(false, base + i + 1);
                break;
            }
    return base;
}

int ContentParser::endBidiParagraph(bool block, int keepFrom)
{
    releaseHeldLines(paragraphFits());
    bidiBefore = -1;
    if (block) bidiParagraph = -1;
    int moved = 0;
    if (keepFrom >= 0 && keepFrom <= paragraphLength) {
        // What follows keepFrom begins the next paragraph; any of it not kept stays dropped
        // (a paragraph already past the limit).
        paragraphText.erase(paragraphText.begin(), paragraphText.begin() + std::max(0, keepFrom - paragraphDropped));
        paragraphDropped = std::max(0, paragraphDropped - keepFrom);
        paragraphLength -= keepFrom;
        moved = keepFrom;
        paragraphNode = collectedNode;
    } else {
        paragraphText.clear();
        paragraphLength = 0;
        paragraphDropped = 0;
    }
    paragraphBidi = paragraphLeft = paragraphExplicit = false;
    noteParagraphText(paragraphText.data(), paragraphText.size());
    return moved;
}

void ContentParser::noteParagraphText(const uint32_t *text, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        Bidi::Class c = Bidi::classOf(text[i]);
        paragraphBidi |= Bidi::needsResolving(c);
        paragraphLeft |= c == Bidi::L;
        paragraphExplicit |= c >= Bidi::LRE && c <= Bidi::PDI;
    }
}

void ContentParser::releaseHeldLines(bool whole)
{
    if (heldLines.empty()) return;
    ProfileSpan span(PROFILE_BIDI);
    // A right-to-left paragraph whose strong letters are all right to left, without explicit
    // formatting, resolves a line at a time as it does whole: its neutrals lie between right-
    // to-left letters, numbers (which rule N1 counts as such), or the paragraph's own
    // direction, and its numbers are at level 2 either way. It is spared resolving whole.
    if (whole && heldLines.front().direction != DIRECTION_LTR && !paragraphLeft && !paragraphExplicit) whole = false;
    if (whole) {
        // The paragraph resolved whole, at its direction's level, or for auto its first
        // strong letter's (rules P2 and P3).
        size_t n = paragraphText.size();
        bidiClasses.resize(n);
        for (size_t i = 0; i < n; i++) bidiClasses[i] = Bidi::classOf(paragraphText[i]);
        std::vector<uint8_t> levels(n);
        int direction = heldLines.front().direction;
        int base = direction == DIRECTION_RTL ? 1 : direction == DIRECTION_AUTO ? -1 : 0;
        int paragraph = Bidi::resolve(reinterpret_cast<const Bidi::Class *>(bidiClasses.data()), paragraphText.data(), n,
                                      base, levels.data());
        for (const HeldLine &held : heldLines) {
            bidiLineFromParagraph(held.chars, held.end, paragraph, levels);
            drawLine(held, held.chars, paragraph);
        }
    } else
        for (const HeldLine &held : heldLines) drawLine(held, held.chars, bidiLine(held, held.chars));
    heldLines.clear();
}

void ContentParser::bidiLineFromParagraph(const std::vector<Character> &chars, size_t end, int paragraph,
                                          const std::vector<uint8_t> &levels)
{
    // Each character takes its level in the paragraph. A run of characters the layout added
    // (a list marker, a tab) is resolved alone, at the paragraph's level, as a marker is
    // outside the paragraph's text.
    bidiClasses.resize(end);
    bidiLevels.resize(end);
    for (size_t i = 0; i < end; i++) bidiClasses[i] = Bidi::classOf(chars[i].index);
    for (size_t i = 0; i < end;) {
        int at = chars[i].bidiIndex - paragraphDropped;
        if (chars[i].bidiIndex >= 0 && at >= 0 && at < (int)levels.size()) {
            bidiLevels[i] = levels[at];
#ifdef __LINUX__
            // On the host (tools/layout-check), each character must be the one its place
            // names, or of its class (a letter in another case), or a hyphen that a line
            // break added after it.
            bool hyphen = i > 0 && chars[i].bidiIndex == chars[i - 1].bidiIndex;
            if (!hyphen && Bidi::classOf(paragraphText[at]) != bidiClasses[i]) {
                fprintf(stderr, "bidi: character U+%04X at %d is U+%04X in its paragraph's text\n", chars[i].index,
                        chars[i].bidiIndex, paragraphText[at]);
                abort();
            }
#endif
            i++;
            continue;
        }
#ifdef __LINUX__
        if (chars[i].bidiIndex >= 0) {
            fprintf(stderr, "bidi: character U+%04X at %d is outside its paragraph's text\n", chars[i].index, chars[i].bidiIndex);
            abort();
        }
#endif
        size_t from = i;
        while (i < end && chars[i].bidiIndex < 0) i++;
        bidiText.resize(i - from);
        for (size_t k = from; k < i; k++) bidiText[k - from] = chars[k].index;
        Bidi::resolve(reinterpret_cast<const Bidi::Class *>(bidiClasses.data()) + from, bidiText.data(), i - from, paragraph,
                      bidiLevels.data() + from);
    }
    const Bidi::Class *classes = reinterpret_cast<const Bidi::Class *>(bidiClasses.data());
    Bidi::lineLevels(classes, 0, end, paragraph, bidiLevels.data());
}
#endif

// A line resolved on its own, at its paragraph's level, between the strong letters around
// it, each set off by a space as a line break is: before it, the last of the paragraph's
// earlier lines (bidiBefore); after it, the first of the next word (bidiAfter). Without
// one, the paragraph's direction stands in, as sos and eos do. Brackets, embeddings, and
// isolates spanning lines resolve as though each line closed them.
int ContentParser::bidiLine(const HeldLine &held, const LineChars &chars)
{
    size_t end = held.end;
    int paragraph = held.paragraph;
    bool needed = paragraph == 1 || held.before == Bidi::R || held.before == Bidi::AL;
    for (size_t i = 0; i < end && !needed; i++) needed = Bidi::needsResolving(Bidi::classOf(chars[i].index));
    if (!needed) return -1;
    size_t before = held.before >= 0 ? 2 : 0, after = held.after >= 0 ? 2 : 0;
    size_t n = before + end + after;
#if BOARD_PSRAM
    bidiText.resize(n);
    bidiClasses.resize(n);
    bidiLevels.resize(n);
    if (before) {
        bidiText[0] = 0;
        bidiClasses[0] = held.before;
        bidiText[1] = ' ';
        bidiClasses[1] = Bidi::WS;
    }
    for (size_t i = 0; i < end; i++) {
        bidiText[before + i] = chars[i].index;
        bidiClasses[before + i] = Bidi::classOf(chars[i].index);
    }
    if (after) {
        bidiText[before + end] = ' ';
        bidiClasses[before + end] = Bidi::WS;
        bidiText[before + end + 1] = 0;
        bidiClasses[before + end + 1] = held.after;
    }
    const Bidi::Class *classes = reinterpret_cast<const Bidi::Class *>(bidiClasses.data());
    Bidi::resolve(classes, bidiText.data(), n, paragraph, bidiLevels.data());
    Bidi::lineLevels(classes, before, before + end, paragraph, bidiLevels.data());
    if (before) bidiLevels.erase(bidiLevels.begin(), bidiLevels.begin() + before);
#else
    // Resolved in arrays on the card past their first elements (Bidi::Stored), the strong
    // letters around it gathered as classes alone, so a line of any length is resolved in the
    // memory of their blocks; made for the line, as it is not copied with the layout.
    std::unique_ptr<Bidi::Stored> text(new Bidi::Stored);
    if (before) {
        text->addClass((Bidi::Class)held.before);
        text->addClass(Bidi::WS);
    }
    for (size_t i = 0; i < end; i++) text->add((uint32_t)chars[i].index);
    if (after) {
        text->addClass(Bidi::WS);
        text->addClass((Bidi::Class)held.after);
    }
    BookArray<uint8_t> levels{BookArrays::line};
    text->resolve(0, n, paragraph, levels, 0);
    bidiLevels.resize(end);
    for (size_t i = 0; i < end; i++) bidiLevels[i] = levels[before + i];
    Bidi::lineLevelsOf([&](size_t i) { return Bidi::classOf(chars[i].index); }, 0, end, paragraph, bidiLevels);
#endif
    return paragraph;
}

int ContentParser::bidiState() const
{
    return (bidiParagraph + 1) | (bidiBefore < 0 ? 0 : bidiBefore == Bidi::L ? 1 : bidiBefore == Bidi::R ? 2 : 3) << 2;
}

void ContentParser::setBidiState(int state)
{
    bidiParagraph = (state & 3) - 1;
    static const int before[4] = {-1, Bidi::L, Bidi::R, Bidi::AL};
    bidiBefore = before[(state >> 2) & 3];
}

void ContentParser::followedByText(const std::vector<int> &text, int from, int to)
{
    for (int i = from; i < to && bidiAfter < 0; i++) {
        Bidi::Class c = Bidi::classOf(text[i]);
        if (c == Bidi::L) bidiAfter = Bidi::L;
        else if (c == Bidi::R || c == Bidi::AL || c == Bidi::EN || c == Bidi::AN) bidiAfter = Bidi::R;
    }
}

void ContentParser::followedBy(const Character *chars, size_t n)
{
    for (size_t i = 0; i < n && bidiAfter < 0; i++) {
        Bidi::Class c = Bidi::classOf(chars[i].index);
        if (c == Bidi::L) bidiAfter = Bidi::L;
        else if (c == Bidi::R || c == Bidi::AL || c == Bidi::EN || c == Bidi::AN) bidiAfter = Bidi::R;
    }
}

void ContentParser::finishBlock(bool draw, int align)
{
    if(lineOnlyMarker) return; // a list item's marker begins the line of the block in it
    if(!lineEmpty()) finishLine(draw, align);
    lineStarted = false;
    endBidiParagraph(true);
}

int ContentParser::lineRoom(const Style &style) const
{
    return EPD_HEIGHT - 2 * horizontalMargin() - style.left - style.right;
}

void ContentParser::tabTo(int x, const Style &style, bool fresh)
{
    if(fresh && !lineStarted) startLine(style, false);
    if((!fresh && lineEmpty()) || lineBufferWidth >= x) return;
    bool wordStart = false;
    Character tab = character('\t', style, wordStart);
    tab.advance = x - lineBufferWidth;
    addCharacter(tab);
}

void ContentParser::parseMarker(const std::vector<int> &marker, const Style &style, bool draw)
{
    updateMetrics();
    finishBlock(draw, style.align);
    startLine(style, false);
    // Measured, then made again as it is set, from the same state, rather than kept.
    const TextContext context = textContext(style);
    int family = renderer->fontHandler.runFamily(style.fontClass, style.namedFamily, style.bodyClass,
                                                 Device::getInstance().renderSettings.fontUsage);
    bool wordStart = true;
    int carry = spacingCarry;
    int width = 0;
    for(int index : marker) width += characterWidth(character(index, style, wordStart, family, context));
    int measured = spacingCarry;
    spacingCarry = carry;
    wordStart = true;
    lineIndent = -width;
    lineBufferWidth = lineIndent;
    for(int index : marker) addCharacter(character(index, style, wordStart, family, context));
    spacingCarry = measured;
    lineOnlyMarker = true;
}

// Leave the reader's paragraph spacing after a paragraph, except at the top of a page. It
// collapses with a following block's margin, as margins do.
// The reader's paragraph spacing, when set, replaces a paragraph's CSS margins.
bool ContentParser::readerSpacesParagraphs()
{
    return Device::getInstance().renderSettings.paragraphSpacing >= 0;
}

void ContentParser::finishParagraph()
{
    addSpace(spacingOf(Device::getInstance().renderSettings.paragraphSpacing, fontHeight));
}

void ContentParser::finishPage(bool draw)
{
    linePage++;
    currentLine = 0;
    pageSpacing = 0;
    topFloats = footReserved = 0;
    forcedBreak = false;
    floats.clear();
    // A line begun at the foot of the page goes on at the top of the next, clear of this
    // page's floats.
    lineLeft = blockLeft;
    lineRight = blockRight;
    lineNarrowed = false;
    clearOverflow(); //should be cleared already, but why not
}

bool ContentParser::parseRule(const Style &style, bool draw)
{
    updateMetrics();
    finishBlock(draw, style.align);
    applySpace();
    clearFloats(CLEAR_BOTH);
    if(linesUsed() + 1 > maxLines && currentLine > 0) return false;
    if(draw)
    {
        int left = horizontalMargin() + style.left;
        int room = EPD_HEIGHT - left - horizontalMargin() - style.right;
        int width = style.widthSet ? std::min(style.width, room) : room;
        int y = EPD_WIDTH-(this->currentLine+1)*fontHeight-pageSpacing + fontHeight/2;
        renderer->drawRectangle(left + (room - width) / 2, y, width, 1, true);
    }
    currentLine++;
    return true;
}

// Set the size to draw an image at in style's width and height. The size is its CSS width
// and height, or its own, with a missing one following its proportions. Then, keeping its
// proportions, it is no larger than max-width and max-height, the text column, and the
// page. The book's cover fills the panel, margins and all, keeping its proportions in the
// gray of its edges. Other images stay within the text, however large: a large image is
// usually a scan at a high resolution, such as Standard Ebooks' illustrations, and filling
// the panel would cover the status line.
void ContentParser::imageSize(Image &image, Style &style)
{
    double w = style.widthSet ? style.width : image.imageWidth;
    double h = style.heightSet ? style.height : image.imageHeight;
    if (image.imageWidth > 0 && image.imageHeight > 0) {
        if (style.widthSet && !style.heightSet) h = w * image.imageHeight / image.imageWidth;
        if (style.heightSet && !style.widthSet) w = h * image.imageWidth / image.imageHeight;
    }
    if (w <= 0 || h <= 0) {
        style.width = style.height = 0;
        return;
    }
    if (image.cover) {
        style.width = EPD_HEIGHT;
        style.height = EPD_WIDTH;
        return;
    }
    double scale = 1;
    int room = EPD_HEIGHT - 2 * horizontalMargin() - style.left - style.right;
    scale = std::min(scale, room / w);
    scale = std::min(scale, (maxLines - 1) * fontHeight / h);
    if (style.maxWidth) scale = std::min(scale, style.maxWidth / w);
    if (style.maxHeight) scale = std::min(scale, style.maxHeight / h);
    style.width = std::max(1, (int)lround(w * scale));
    style.height = std::max(1, (int)lround(h * scale));
}

// Return where an image width pixels wide starts, aligned in the text column.
int ContentParser::imageLeft(const Style &style, int width)
{
    if (width >= EPD_HEIGHT) return 0;
    int left = horizontalMargin() + style.left;
    int room = EPD_HEIGHT - left - horizontalMargin() - style.right;
    // Auto margins place a block image, as CSS does; otherwise the text's alignment does.
    if (style.autoLeft && style.autoRight) left += (room - width) / 2;
    else if (style.autoLeft) left += room - width;
    else if (style.align == CENTERED) left += (room - width) / 2;
    else if (style.align == RIGHT_ALIGN) left += room - width;
    return std::max(0, left);
}

// Place an image at the size imageSize gives it, which is the size it is decoded at, and
// draw it if the page is drawn. Whether it fits is known before it is decoded: one that flows
// over to the next page is decoded there (parseOverflowedImage), not here as well. Decoding it
// here first cost a second a page turn on the device, wherever a drawn page ended with an image.
void ContentParser::parseImage(Image& image, Style& style,bool draw)
{
    updateMetrics();
    if(!image.cached) image.prepare();
    if (style.floatSide == FLOAT_SNAP && !image.cover) style.floatSide = snapSide(image, style);
    if (style.floatSide != FLOAT_NONE && !image.cover) {
        parseFloatImage(image, style, draw);
        return;
    }
    applySpace();
    // A block image is set below the floats, as a block that makes its own layout is.
    int aboveFloats = lineTop();
    if (!image.cover) clearFloats(CLEAR_BOTH);
    bool belowFloats = lineTop() > aboveFloats;
    ESP_LOGD(TAG, "Image height: %d",image.imageHeight);
    ESP_LOGD(TAG, "Image width: %d",image.imageWidth);
    imageSize(image, style);
    images++;
    imageHeight = style.height;
    if (imageHeightLimit > 0 && style.height > imageHeightLimit) {
        style.width = std::max(1, (int)((int64_t)style.width * imageHeightLimit / style.height));
        style.height = imageHeightLimit;
    }

    int y= (currentLine*fontHeight)+pageSpacing;
    // A cover fills its page, margins and all: this one if nothing is on it yet, or the next.
    if (image.cover && style.width >= EPD_HEIGHT && currentLine == 0) y = 0;
    // An image that would reach the status line goes to the next page whole, as CSS places
    // it, unless it begins this one, where imageSize has already made it fit.
    int bottom = textBottom();

    int w = style.width;
    int h = style.height;
    int x = imageLeft(style, w);

    ESP_LOGD(TAG, "Final image height: %d",h);
    ESP_LOGD(TAG, "Final image width: %d",w);

    // Below lines, or below floats (a page float that took the page's top), it can move on.
    bool overflows = !image.cover && (currentLine > 0 || belowFloats) && y + h > bottom;
    if (image.cover && y != 0) overflows = true;
    currentLine += h/fontHeight+1;
    if(overflows)
    {
        image.imageWidth = w; // the size the next page places it at
        image.imageHeight = h;
        this->imageOverflowBuffer = &image;
        ESP_LOGI(TAG, "Image flows over, dumping it to the next page..");
        return;
    }
    if(draw)
        image.draw(*renderer, x, y, style.width, style.height, image.cover);
    else
    {
        image.imageWidth = w;
        image.imageHeight = h;
    }
}

void ContentParser::parseOverflowedImage(Style style,bool draw)
{
    Image& image = *(this->imageOverflowBuffer);
    int w = image.imageWidth;
    int h = image.imageHeight;
    if (sideFloat(style.floatSide) && !image.cover) {
        // It begins the new page, at its side.
        updateMetrics();
        int x, y, outerW = w + style.ownLeft + style.ownRight, outerH = h + style.marginTop + style.marginBottom;
        if (!placeFloat(style.floatSide == FLOAT_RIGHT, outerW, outerH, style.left - style.ownLeft,
                        style.right - style.ownRight, floatTop(), x, y)) {
            y = floatTop();
            x = style.floatSide == FLOAT_RIGHT ? EPD_HEIGHT - horizontalMargin() - (style.right - style.ownRight) - outerW
                                              : horizontalMargin() + style.left - style.ownLeft;
            floats.push_back({style.floatSide == FLOAT_RIGHT, x, y, outerW, y + outerH});
        }
        FloatBox placed = floats.last();
        shapeFloat(style, placed);
        floats.setLast(placed);
        if (draw) image.draw(*renderer, x + style.ownLeft, y + style.marginTop, w, h, false);
        this->imageOverflowBuffer = nullptr;
        return;
    }
    int x = imageLeft(style, w);

    // Below the page floats that took the new page's top, as on the page it left; should they
    // leave it too little room, it goes on to the next page.
    if (!image.cover) {
        int aboveFloats = lineTop();
        clearFloats(CLEAR_BOTH);
        if (lineTop() > aboveFloats && lineTop() + h > textBottom()) return;
    }
    int y= image.cover && w >= EPD_HEIGHT ? 0 : (currentLine*fontHeight)+pageSpacing;
    currentLine += h/fontHeight+1;
    if(draw)
        image.draw(*renderer, x, y, style.width, style.height, image.cover);
    this->imageOverflowBuffer= nullptr;
}

// Set a text node's characters in lines, breaking them at spaces (or within a word too
// long for a line), and at line breaks in preformatted text. When the page fills, where the
// rest begins is the overflow, for the next page.
void ContentParser::parseTextBlock(const std::vector<int> &textBlock, bool newLine, const Style &style, bool draw, int base,
                                   int from, int to)
{
    updateMetrics();
    if(this->currentLine<0) this->currentLine=0;
    int textBlockSize = to < 0 ? (int)textBlock.size() : to;
    bool pre = style.whiteSpace != WHITE_SPACE_NORMAL;
    if(textBlockSize > from && lineEmpty()) startLine(style, newLine);
    if(linesUsed()>=maxLines)
    {
        if(textBlockSize > from) //only create a new page if there is actually content on the current line
        {
            this->finishPage();
            setOverflow(textBlock, from, base);
        }
        else clearOverflow();
        return;
    }

    int lineWidth = EPD_HEIGHT - 2 * horizontalMargin() - lineLeft - lineRight;
    bool wordStart = lineEmpty() || track.last == ' ';
    int textBlockIndex = from;
    // Where a phrase too long for a line, in a script written without spaces, was cut to
    // begin another word; and a <wbr> before this text, which lets the line break before it.
    int clusterBreak = breakOpportunity ? from : -1;
    breakOpportunity = false;
    // The block's characters share its style, so its family is worked out once, and each
    // word's characters are made and measured once, when its width is found, then added.
    int family = renderer->fontHandler.runFamily(style.fontClass, style.namedFamily, style.bodyClass,
                                                 Device::getInstance().renderSettings.fontUsage);
    // The word's characters after its first, from wordFrom up to wordEnd. Without PSRAM an
    // unshaped word's are not kept: each is made again as it is set (wordChar), from the state
    // its making was in as the word was measured and in the context it was measured in, so it
    // comes out as it was measured. A shaped word's, which shaping changes, are kept (word), as
    // every word's are with PSRAM.
    std::vector<Character> &word = this->word; // kept between blocks, so it is rarely allocated
    word.clear();
#ifdef DIPTYX_SIMULATOR
    // The simulator's check of what is made again: static, in the simulator's own memory, so
    // it takes nothing from the device's heap it models.
    static Character measuredWord[256];
    int measuredCount = 0;
#endif
    int wordFrom = 0, wordEnd = 0;
    bool wordKept = true;
    TextContext wordContext;
    bool chainStart = false;     // the making's state before the word's second character
    int chainCarry = 0;
    int cursor = -1, cursorCarry = 0;   // the character made last, and the state after it
    bool cursorStart = false;
    Character cursorChar;
    auto wordChar = [&](int k) -> Character {
        if (wordKept) return word[k - wordFrom];
        if (cursor != k) {
            int i = wordFrom, carry = chainCarry;
            bool start = chainStart;
            if (cursor >= wordFrom && cursor < k) {
                i = cursor + 1;
                carry = cursorCarry;
                start = cursorStart;
            }
            // Made with the word's own letter-spacing carry, leaving the layout's as the
            // measuring left it.
            int saved = spacingCarry;
            for (; i <= k; i++) {
                spacingCarry = carry;
                cursorChar = character(textBlock[i], style, start, family, wordContext);
                carry = spacingCarry;
            }
            spacingCarry = saved;
            cursor = k;
            cursorCarry = carry;
            cursorStart = start;
        }
#ifdef DIPTYX_SIMULATOR
        // Made again, it is what the measuring made.
        if (k - wordFrom < measuredCount) {
            const Character &m = measuredWord[k - wordFrom];
            if (m.index != cursorChar.index || !(m.style == cursorChar.style) || m.width != cursorChar.width ||
                m.advance != cursorChar.advance || m.spacing != cursorChar.spacing || m.rise != cursorChar.rise ||
                m.lineHeight != cursorChar.lineHeight || m.picture != cursorChar.picture) {
                fprintf(stderr, "wordchar: U+%04X made otherwise than measured: width %d/%d spacing %d/%d\n", m.index, m.width,
                        cursorChar.width, m.spacing, cursorChar.spacing);
                abort();
            }
        }
#endif
        return cursorChar;
    };
    while(textBlockIndex < textBlockSize)
    {
        int index = textBlock[textBlockIndex];
        if(index == '\n') // a preformatted line break
        {
            finishLine(draw, style.align);
            // The text after it begins the next paragraph.
            int moved = endBidiParagraph(false, base < 0 ? -1 : base + textBlockIndex + 1);
            if(base >= 0) base -= moved;
#if !BOARD_PSRAM
            if(base >= 0) noteRest(textBlock, textBlockIndex + 1);
#endif
            textBlockIndex++;
            // A full page ends here only with text left to carry to the next one, since
            // only that tells the HTML parser the page ended. Otherwise what follows
            // finds the page full.
            if(linesUsed()>=maxLines && textBlockIndex < textBlockSize)
            {
                this->finishPage();
                setOverflow(textBlock, textBlockIndex, base);
                return;
            }
            startLine(style, false);
            wordStart = true;
            continue;
        }
        if(index == ' ' && lineEmpty() && !pre) // a line begins with its first word
        {
            textBlockIndex++;
            wordStart = true;
            continue;
        }
        if(!lineStarted) startLine(style, false);

        // A word starts after a space, at a line's start, and where East Asian text may
        // break between two characters.
        int previous = textBlockIndex > from ? textBlock[textBlockIndex - 1] : (lineEmpty() ? ' ' : track.last);
        bool startsWord = index != ' ' && (wordStart || lineEmpty() || breakBetween(previous, index) ||
                                           textBlockIndex == clusterBreak);
        bool capitalize = wordStart;
        Character c;
        if(!startsWord && textBlockIndex >= wordFrom && textBlockIndex < wordEnd)
        {
            // Made as when the word's width was found. As character() does, a no-break space,
            // which a word may hold, starts a word after it.
            c = wordChar(textBlockIndex);
            capitalize = index == ' ' || index == 0x00A0;
        }
        else c = character(index, style, capitalize, family);
        int width = characterWidth(c);
        // A word that does not fit on this line starts the next one. A word too long for
        // any line is broken where it reaches the margin.
        int wordWidth = width;
        if(startsWord)
        {
            bool nextWordStart = capitalize;
            word.clear();
#ifdef DIPTYX_SIMULATOR
            measuredCount = 0;
#endif
            wordFrom = textBlockIndex + 1;
            wordKept = BOARD_PSRAM;
            wordContext = textContext(style);
            chainStart = nextWordStart;
            chainCarry = spacingCarry;
            cursor = -1;
            int lastCluster = -1, widthAtCluster = 0;
            int i = textBlockIndex + 1;
            wordEnd = -1;
            for(; i < textBlockSize && textBlock[i] != ' ' && textBlock[i] != '\n' &&
                    !breakBetween(textBlock[i - 1], textBlock[i]); i++)
            {
                if(TextSetter::clusterBoundary(textBlock[i - 1], textBlock[i])) { lastCluster = i; widthAtCluster = wordWidth; }
                Character next = character(textBlock[i], style, nextWordStart, family);
                // Thai, Lao, Khmer, and Burmese phrases (UAX #14's SA) are broken by a
                // dictionary, which this has not: one wider than a line ends at the last
                // cluster that fits it, and the rest begins another word.
                if(lastCluster > textBlockIndex && wordWidth + characterWidth(next) > lineWidth)
                {
                    if(wordKept) word.resize(lastCluster - wordFrom);
                    wordEnd = lastCluster;
                    wordWidth = widthAtCluster;
                    clusterBreak = lastCluster;
                    break;
                }
                // Any other word wider than a line ends where the line would, before a letter
                // (not a mark, nor beside a joiner), and the rest begins another: it is broken
                // at the margin anyway, and gathered whole, a word of 1,000 letters asked for
                // 44 KB of characters in one piece.
                if(lastCluster < 0 && wordWidth + characterWidth(next) > lineWidth && wordStartsCluster(textBlock[i - 1], textBlock[i]))
                {
                    clusterBreak = i;
                    break;
                }
                if(wordKept) word.push_back(next);
#ifdef DIPTYX_SIMULATOR
                if (measuredCount < 256) measuredWord[measuredCount++] = next;
#endif
                wordWidth += characterWidth(next);
            }
            if(wordEnd < 0) wordEnd = i;
            // A word in a script that needs shaping has its characters kept, as shaping
            // changes them.
            if(!wordKept && TextSetter::needsShaping(textBlock, textBlockIndex, wordEnd))
            {
                for(int k = wordFrom; k < wordEnd; k++) word.push_back(wordChar(k));
                wordKept = true;
            }
            if(wordKept && renderer->text.shapeWord(textBlock, textBlockIndex, wordFrom + (int)word.size(), textContext(style), c, word))
            {
                wordWidth = width = characterWidth(c);
                for(const Character &w : word) wordWidth += characterWidth(w);
            }
        }
        // Punctuation closing a word that ended a line hangs into the margin rather than
        // beginning the next line alone. The word may have come in an earlier text node.
        bool hangs = !startsWord && (closingPunctuation(index) || hangingEastAsian(index));
        // A gap beside a float narrower than four ems takes no text, so a picture made
        // narrower than the column to fit the page leaves no strip of single words beside it;
        // CSS sets text in any gap a word fits, but a reader's page is small.
        if(index != ' ' && !lineHasText && lineNarrowed &&
           (lineBufferWidth + (startsWord ? wordWidth : width) > lineWidth || lineWidth < 4 * style.pixels))
        {
            // Not even this word fits beside the floats, so the line moves down to where the
            // first of them beside it ends, or its shape turns, as CSS sets lines past floats.
            // A shaped float opens up where its outline next turns, below the line's top.
            int top = lineTop(), next = floatsOpen();
            if(next != INT_MAX && next > top)
            {
                pageSpacing += next - top;
                fitLine();
                lineWidth = EPD_HEIGHT - 2 * horizontalMargin() - lineLeft - lineRight;
                if(linesUsed() >= maxLines)
                {
                    // The line, begun with nothing set on it, goes on at the next page's top
                    // as it began, a paragraph's first line keeping its indent, as a line
                    // begun on a full page does.
                    line.clear();
                    clearLineTrack();
                    lineBufferWidth = lineIndent;
                    this->finishPage();
                    setOverflow(textBlock, textBlockIndex, base);
                    return;
                }
                continue;
            }
        }
        if(index != ' ' && lineHasText && !hangs && lineBufferWidth + (startsWord ? wordWidth : width) > lineWidth)
        {
            // A word that does not fit may be hyphenated: its first part and a hyphen end this
            // line, and the rest begins the next as a word of its own.
            int split = startsWord && !c.shaped
                            ? hyphenation(c, 1 + wordEnd - wordFrom, [&](int k) { return wordChar(wordFrom + k); },
                                          lineWidth - lineBufferWidth, style, family)
                            : 0;
            if(split > 0)
            {
                wordCount++;
                c.bidiIndex = base < 0 ? -1 : base + textBlockIndex;
                addCharacter(c);
                for(int k = 0; k < split - 1; k++)
                {
                    Character part = wordChar(wordFrom + k);
                    part.bidiIndex = base < 0 ? -1 : base + wordFrom + k;
                    addCharacter(part);
                }
                bool hyphenStart = false;
                Character hyphen = character('-', style, hyphenStart, family);
                // It goes with the letter before it.
                hyphen.bidiIndex = base < 0 ? -1 : base + wordFrom + split - 2;
                addCharacter(hyphen);
                followedByText(textBlock, wordFrom + split - 1, wordEnd);
                finishLine(draw, style.align, true);
                textBlockIndex += split;
                wordStart = false;
                if(linesUsed()>=maxLines)
                {
                    this->finishPage();
                    setOverflow(textBlock, textBlockIndex, base);
                    return;
                }
                startLine(style, false);
                lineWidth = EPD_HEIGHT - 2 * horizontalMargin() - lineLeft - lineRight;
                continue;
            }
            // A word begun in an earlier text node ("<a>Sheet</a>s") moves to the next line
            // whole, rather than breaking where this node begins.
            // It is the word the line ends with (tail), unless that is the whole line, or
            // longer than the tail holds, which stays where it is.
            // With PSRAM the line's characters are all kept, and the word is read from them,
            // however long.
            std::vector<Character> carriedWhole;
#if BOARD_PSRAM
            if(!startsWord)
            {
                size_t start = line.size();
                while(start > 0 && line[start - 1].index != ' ' &&
                      !(start < line.size() && breakBetween(line[start - 1].index, line[start].index))) start--;
                if(start > 0 && start < line.size())
                {
                    carriedWhole.assign(line.begin() + start, line.end());
                    for(const Character &c : carriedWhole) lineBufferWidth -= characterWidth(c);
                    line.resize(start);
                    track = tailAt;
                    tailCount = 0;
                }
            }
#endif
            Character carried[BOARD_PSRAM ? 1 : TAIL_MOST];
            int carriedCount = 0;
            if(!BOARD_PSRAM && !startsWord && !tailOverflowed && tailCount > 0 && tailAt.count > 0)
            {
#ifdef DIPTYX_SIMULATOR
                if((int)line.size() == track.count)
                {
                    checkLineTrack("carried");
                    size_t start = line.size();
                    while(start > 0 && line[start - 1].index != ' ' &&
                          !(start < line.size() && breakBetween(line[start - 1].index, line[start].index))) start--;
                    if(start != (size_t)tailAt.count || line.size() - start != (size_t)tailCount)
                    {
                        fprintf(stderr, "linetrack carried: start %zu/%d, word %zu/%d\n", start, tailAt.count, line.size() - start, tailCount);
                        abort();
                    }
                }
#endif
                for(int k = 0; k < tailCount; k++)
                {
                    carried[k] = tail[k];
                    lineBufferWidth -= characterWidth(carried[k]);
                }
                carriedCount = tailCount;
                // A line whose characters are kept loses them too.
                if((int)line.size() == track.count) line.resize(line.size() - tailCount);
                track = tailAt;
                tailCount = 0;
            }
            const Character *moved = BOARD_PSRAM ? carriedWhole.data() : carried;
            int movedCount = BOARD_PSRAM ? (int)carriedWhole.size() : carriedCount;
            followedBy(moved, movedCount);
            followedBy(&c, 1);
            if(startsWord) followedByText(textBlock, wordFrom, wordEnd);
            finishLine(draw, style.align, true);
            if(linesUsed()>=maxLines)
            {
                // The word carried begins the next page.
                this->finishPage();
                for(int k = 0; k < movedCount; k++) addCharacter(moved[k]);
                setOverflow(textBlock, textBlockIndex, base);
                return;
            }
            startLine(style, false);
            lineWidth = EPD_HEIGHT - 2 * horizontalMargin() - lineLeft - lineRight;
            // The word begins the new line, which floats may narrow, so it is laid out
            // again there, moving down past them if it does not fit beside them.
            if(!movedCount && lineNarrowed) continue;
            for(int k = 0; k < movedCount; k++) addCharacter(moved[k]);
        }
        if(startsWord) wordCount++;
        c.bidiIndex = base < 0 ? -1 : base + textBlockIndex;
        addCharacter(c);
        wordStart = capitalize;
        textBlockIndex++;
    }
}

void ContentParser::placePageFloats(bool draw)
{
    if (pageFloats.empty()) return;
    FloatQueue waiting;
    waiting.swap(pageFloats);
    updateMetrics();
    // Page floats take the page's top, above what has begun its first line: the start of a
    // word carried over from the page before (an opening quote before an italic word), which
    // is set again beside them.
    // It is the line's one word (tail); a line of more, or of a word longer than the tail
    // holds, stays where it is.
    // With PSRAM the line's characters are all kept, and are all set again.
    std::vector<Character> begunWhole;
    Character begunTail[BOARD_PSRAM ? 1 : TAIL_MOST];
    Character *begun = begunTail;
    int begunCount = 0;
#if BOARD_PSRAM
    if (currentLine == 0 && !lineEmpty()) {
        begunWhole.swap(line);
        for (const Character &c : begunWhole) lineBufferWidth -= characterWidth(c);
        begun = begunWhole.data();
        begunCount = (int)begunWhole.size();
        clearLineTrack();
        lineHeight = lineAscent = lineDescent = 0;
        lineTopTall = lineBottomTall = 0;
    } else
#endif
    if (currentLine == 0 && !lineEmpty()) {
        if (tailOverflowed || tailAt.count != 0 || tailCount != track.count) {
#ifdef DIPTYX_SIMULATOR
            fprintf(stderr, "linetrack begun: line %d, word from %d, %d characters%s: left in place\n", track.count, tailAt.count,
                    tailCount, tailOverflowed ? ", overflowed" : "");
#endif
        } else {
            begunCount = tailCount;
            for (int k = 0; k < begunCount; k++) {
                begun[k] = tail[k];
                lineBufferWidth -= characterWidth(begun[k]);
            }
            // The line begins again: what was added so far leaves it, and is added again.
            int adds = lineAdds;
            const LineRecord *streamed = drawingLine;
            clearLineTrack();
            lineAdds = lineFirst = adds;
            drawingLine = streamed;
            line.clear();
            lineHeight = lineAscent = lineDescent = 0;
            lineTopTall = lineBottomTall = 0;
        }
    }
    // As parseTextBlock sets a word, the line moves down past the floats until the word fits
    // beside them, in a gap of four ems or more.
    auto setBegun = [&] {
        if (!begunCount) return;
        int width = lineBufferWidth;
        for (int k = 0; k < begunCount; k++) width += characterWidth(begun[k]);
        for (fitLine(); lineNarrowed;) {
            int room = EPD_HEIGHT - 2 * horizontalMargin() - lineLeft - lineRight;
            if (width <= room && room >= 4 * begun[0].style.pixels) break;
            int top = lineTop(), next = floatsOpen();
            if (next == INT_MAX || next <= top) break;
            pageSpacing += next - top;
            fitLine();
        }
        for (int k = 0; k < begunCount; k++) addCharacter(begun[k]);
    };
    for (size_t waitingAt = 0; waitingAt < waiting.size(); waitingAt++) {
        PageFloat pending = waiting.get(waitingAt);
        // One deferred (float-defer) waits its pages out.
        if (pending.defer > 0) {
            pending.defer--;
            pageFloats.push_back(pending);
            continue;
        }
        // Once one waits on for want of room, those after it wait behind it, in order.
        if (earlierWaiting()) {
            pageFloats.push_back(pending);
            continue;
        }
        if (pending.box) {
            // A floated block drawn ahead: its box taken here, its pixels copied in.
            int x, y;
            if (!placeBox(pending.boxRight, pending.boxWidth, pending.boxHeight, pending.containerLeft, pending.containerRight, x, y)) {
                pending.byDefer = false;
                pageFloats.push_back(pending);
                continue;
            }
            if (draw && pending.pixels)
                renderer->copyRect(pending.pixels->data(), pending.pixelsX, pending.pixelsY, pending.boxWidth, pending.boxHeight, x, y);
            else if (draw && pending.boxSource && owedBoxes)
                owedBoxes->push_back({pending.boxSource, x, y, renderer->framebuffer});
            // A line begun before it, with nothing set on it yet, runs beside it.
            if (lineStarted && lineEmpty()) fitLine();
            continue;
        }
        Image image(pending.imagePath, pending.basePath);
        image.zip = pending.zip;
        image.prepare();
        Style style = pending.style;
        style.floatPage = false;
        parseFloatImage(image, style, draw);
        // One too tall to share a page with the floats before it waits again.
        if (imageOverflowBuffer == &image) {
            imageOverflowBuffer = nullptr;
            pending.byDefer = false;
            pageFloats.push_back(pending);
        }
    }
    setBegun();
}

// Where the floats beside the line now begun end, or their shapes turn, below its top: as CSS
// sets lines past floats, a line with no room beside them moves down to there.
int ContentParser::floatsOpen() const
{
    int top = lineTop(), next = INT_MAX;
    floats.each([&](const FloatBox &f) {
        if (f.top >= top + fontHeight || f.bottom <= top) return;
        next = std::min(next, f.bottom);
        for (const auto &point : f.shape)
            if (point.second > top) next = std::min(next, point.second + 1);
    });
    return next;
}

int ContentParser::blockTop() const
{
    int used = lineTop() + (lineEmpty() ? 0 : std::max(fontHeight, lineHeight));
    floats.each([&](const FloatBox &f) { used = std::max(used, f.bottom); });
    return used;
}

// CSS Page Floats' snap-block(): a float only when where it would be set in the text lies
// within the distance of the page's top or foot, the nearer where both are allowed. One that
// does not fit where it is reached would be set at the next page's top, so it floats there,
// and the text after it goes on filling this page.
int ContentParser::snapSide(Image &image, const Style &style)
{
    Style probe = style;
    imageSize(image, probe);
    int outerH = probe.height + style.marginTop + style.marginBottom;
    int distance = 0;
    if (!cssLength(style.snapLength.empty() ? "2em" : style.snapLength, style.pixels, EPD_WIDTH, distance)) distance = 2 * style.pixels;
    int top = topFloats ? topFloats : verticalMargin();
    int used = blockTop();
    bool empty = currentLine == 0 && lineEmpty() && floats.empty() && lineTop() <= top;
    bool fits = empty || used + outerH <= textBottom();
    int fromTop = fits ? used - top : 0;
    int fromFoot = fits ? textBottom() - (used + outerH) : INT_MAX;
    bool start = style.snapEdge != 2, end = style.snapEdge != 1;
    if (start && fromTop <= distance && (!end || fromTop <= fromFoot)) return FLOAT_TOP;
    if (end && fromFoot <= distance) return FLOAT_BOTTOM;
    return FLOAT_NONE;
}

// CSS Page Floats' snap-inline(): a float only when where it would be set (in its line, or as
// its block's alignment places it) lies within the distance of the column's left or right,
// the nearer where both are allowed.
int ContentParser::snapInlineSide(Image &image, const Style &style, bool inLine)
{
    Style probe = style;
    probe.floatSide = FLOAT_NONE;
    imageSize(image, probe);
    int w = probe.width;
    int columnLeft = horizontalMargin() + blockLeft, columnRight = EPD_HEIGHT - horizontalMargin() - blockRight;
    int x = inLine ? columnLeft + lineIndent + lineBufferWidth : imageLeft(probe, w);
    int distance = 0;
    if (!cssLength(style.snapLength.empty() ? "2em" : style.snapLength, style.pixels, columnRight - columnLeft, distance)) distance = 2 * style.pixels;
    int fromLeft = x - columnLeft, fromRight = columnRight - (x + w);
    bool left = style.snapEdge != 2, right = style.snapEdge != 1;
    if (left && fromLeft <= distance && (!right || fromLeft <= fromRight)) return FLOAT_LEFT;
    if (right && fromRight <= distance) return FLOAT_RIGHT;
    return FLOAT_NONE;
}

// Move what is set on the page from row from on down by rows, and with it the floats beside
// the lines, the lines held for their paragraph's end, and where the next line goes.
void ContentParser::moveDown(int from, int rows, bool draw)
{
    pageSpacing += rows;
    floats.change([&](FloatBox &f) {
        f.top += rows;
        f.bottom += rows;
        for (auto &point : f.shape) point.second += rows;
    });
    for (HeldLine &held : heldLines) held.baseline -= rows;
    if (draw) renderer->moveRowsDown(from, textBottom() - rows, rows);
}

// A page float at the page's top or foot (CSS Page Floats' float: top, bottom, block-start,
// block-end, and snap-block, the nearer of the two from where it is reached): on this page if
// what is set on it still fits with it, a top one below the top floats before it and what was
// set moving down below it, a foot one above the foot floats before it; else at the next
// page's, waiting with the other page floats. It spans its box's width (its CSS width, else
// its picture's), and no text runs beside it.
void ContentParser::parseBlockFloat(Image &image, Style &style, bool draw, const Style &given)
{
    updateMetrics();
    int defer = style.floatDefer;
    if (defer < 0) {
        // Counted from the chapter's last page, as its count last found it: set here when that
        // page is this one or past (or not yet known), else waiting for it.
        usedLast = true;
        defer = lastPage >= 0 ? std::max(0, lastPage + 1 + defer - pageIndex) : 0;
    }
    if (defer > 0) {
        // Waiting with the page floats takes it to the next page; it waits the rest out there.
        PageFloat later{image.path(), image.base(), image.zip, given, defer - 1};
        later.style.floatDefer = 0;
        later.byDefer = true;
        pageFloats.push_back(later);
        image.imageWidth = image.imageHeight = 0;
        return;
    }
    imageSize(image, style);
    int w = style.width, h = style.height;
    if (w <= 0 || h <= 0) return;
    int top = topFloats ? topFloats : verticalMargin();
    // float-offset pushes it from the page's top or foot toward the middle, the space between
    // kept empty.
    int offset = 0;
    if (!style.floatOffset.empty() && cssLength(style.floatOffset, style.pixels, textBottom() - verticalMargin(), offset))
        offset = std::max(0, offset);
    int outerH = h + style.marginTop + style.marginBottom + offset;
    int used = blockTop();
    bool empty = currentLine == 0 && lineEmpty() && floats.empty() && lineTop() <= top;
    int side = style.floatSide;
    if (!empty && used + outerH > textBottom()) {
        pageFloats.push_back({image.path(), image.base(), image.zip, given});
        image.imageWidth = image.imageHeight = 0; // nothing is placed here
        return;
    }
    int y;
    if (side == FLOAT_TOP) {
        y = top + offset;
        moveDown(top, outerH, draw && !empty);
        topFloats = top + outerH;
    } else {
        footReserved += outerH;
        y = textBottom();
    }
    style.width = w;
    style.height = h;
    if (draw) {
        // As any picture is drawn (Image::draw): without PSRAM, converted once to the card and
        // drawn in bands, rather than decoded whole (a floor plan floated to the page's top
        // asked the X3 for 330 KB).
        image.draw(*renderer, imageLeft(style, w), y + style.marginTop, w, h, false);
    } else {
        image.imageWidth = w;
        image.imageHeight = h;
    }
}

int ContentParser::textBottom() const
{
    return EPD_WIDTH - renderer->statusHeight() - footReserved;
}

void ContentParser::fitLine()
{
    lineLeft = blockLeft;
    lineRight = blockRight;
    lineNarrowed = false;
    int top = lineTop(), margin = horizontalMargin();
    floats.passed(top);
    floats.each([&](const FloatBox &f) {
        if (f.bottom <= top || f.top >= top + fontHeight) return;
        int left = f.x, right = f.x + f.width;
        if (!f.shape.empty()) {
            // The line runs up to the shape, beyond the margin around it.
            int reach;
            if (!shapeReach(f, top, top + fontHeight, reach)) return;
            if (f.right) left = reach - f.shapeMargin;
            else right = reach + f.shapeMargin;
        }
        if (f.right) lineRight = std::max(lineRight, EPD_HEIGHT - margin - left);
        else lineLeft = std::max(lineLeft, right - margin);
        lineNarrowed = true;
    });
}

int ContentParser::floatTop()
{
    if (lineEmpty()) {
        applySpace();
        return lineTop();
    }
    return lineTop() + std::max(fontHeight, lineHeight);
}

int ContentParser::pageMargin() const { return horizontalMargin(); }
int ContentParser::pageTop() const { return verticalMargin(); }

void ContentParser::beginBox(int top)
{
    // A box's lines, numbered from its own top, are not the page's: kept and drawn as each
    // ends, as without a measuring. The HTML parser puts the page's layout back after it
    // (HtmlParser::restore), its line table with it.
    recordLines = nullptr;
    placeLines = nullptr;
#if !BOARD_PSRAM
    // Its paragraphs neither logged nor drawn from a log: their lines are held as without a
    // measuring, and their text gathered after what is there, which the layout put back keeps.
    recordBidi = nullptr;
    placeBidi = nullptr;
    paragraphHeld = false;
#endif
    keepCharacters = true;
    updateMetrics();
    currentLine = 0;
    pageSpacing = top;
    pendingSpace = 0;
    floats.clear();
    topFloats = 0;
    line.clear();
    clearLineTrack();
    lineBufferWidth = 0;
    lineIndent = 0;
    lineHeight = lineAscent = lineDescent = 0;
    lineTopTall = lineBottomTall = 0;
    lineStarted = lineHasText = lineOnlyMarker = lineNarrowed = false;
    lineLeft = blockLeft = 0;
    lineRight = blockRight = 0;
    heldLines.clear();
    clearOverflow();
    forcedBreak = false;
    paragraphText.clear();
#if !BOARD_PSRAM
    paragraphFrom = gathered ? gathered->text.size() : 0;
    paragraphOffset = collectedBase = 0;
    paragraphGathered = false;
#endif
    paragraphLength = paragraphDropped = 0;
    paragraphNode = collectedNode = -1;
    paragraphBidi = paragraphLeft = paragraphExplicit = false;
    bidiBefore = bidiAfter = -1;
    widestLine = 0;
    lastBaselineRow = -1;
    // A box keeps its own margins at its top, which a page drops (CSS: a new formatting
    // context's margins do not collapse with its container's).
    forcedBreak = true;
}

int ContentParser::boxBottom() const
{
    int bottom = lineTop() + (lineEmpty() ? 0 : std::max(fontHeight, lineHeight)) + pendingSpace;
    floats.each([&](const FloatBox &f) { bottom = std::max(bottom, f.bottom); });
    return bottom;
}

bool ContentParser::placeBox(bool right, int width, int height, int containerLeft, int containerRight, int &x, int &y)
{
    updateMetrics();
    int top = floatTop();
    if (placeFloat(right, width, height, containerLeft, containerRight, top, x, y)) return true;
    if (currentLine > 0 || !lineEmpty() || !floats.empty()) return false;
    // At the top of a page with nothing set on it, it is set however tall it is.
    y = top;
    x = right ? EPD_HEIGHT - horizontalMargin() - containerRight - width : horizontalMargin() + containerLeft;
    floats.push_back({right, x, y, width, y + height});
    return true;
}

bool ContentParser::placeFloat(bool right, int width, int height, int containerLeft, int containerRight, int top, int &x, int &y)
{
    int columnLeft = horizontalMargin() + containerLeft;
    int columnRight = EPD_HEIGHT - horizontalMargin() - containerRight;
    y = top;
    // Beside the floats already at this height if there is room, else below the first of
    // them to end, and so on.
    for (size_t tries = 0; tries <= floats.size(); tries++) {
        int leftEdge = columnLeft, rightEdge = columnRight, next = INT_MAX;
        floats.each([&](const FloatBox &f) {
            if (f.bottom <= y || f.top >= y + height) return;
            if (f.right) rightEdge = std::min(rightEdge, f.x);
            else leftEdge = std::max(leftEdge, f.x + f.width);
            next = std::min(next, f.bottom);
        });
        if (rightEdge - leftEdge >= width || next == INT_MAX) {
            x = right ? std::max(leftEdge, rightEdge - width) : leftEdge;
            break;
        }
        y = next;
    }
    if (y + height > textBottom()) return false;
    floats.push_back({right, x, y, width, y + height});
    return true;
}

bool ContentParser::shapeReach(const FloatBox &box, int top, int bottom, int &x)
{
    // The polygon's points between the lines' top and bottom, and where its edges cross them.
    bool found = false;
    auto take = [&](int px) {
        if (!found) x = px;
        else x = box.right ? std::min(x, px) : std::max(x, px);
        found = true;
    };
    size_t n = box.shape.size();
    for (size_t i = 0; i < n; i++) {
        auto [x0, y0] = box.shape[i];
        auto [x1, y1] = box.shape[(i + 1) % n];
        if (y0 >= top && y0 <= bottom) take(x0);
        for (int y : {top, bottom})
            if ((y0 < y && y1 > y) || (y1 < y && y0 > y))
                take(x0 + (int)((int64_t)(x1 - x0) * (y - y0) / (y1 - y0)));
    }
    return found;
}

// The words of a CSS function's arguments, split at spaces and commas.
static std::vector<std::string> shapeWords(const std::string &args)
{
    std::vector<std::string> words;
    std::string word;
    for (char c : args) {
        if (c == ' ' || c == '\t' || c == ',') {
            if (!word.empty()) words.push_back(word);
            word.clear();
        } else word += c;
    }
    if (!word.empty()) words.push_back(word);
    return words;
}

// A shape's center, from the words after "at": keywords (left, center, right, top, bottom)
// or lengths and percentages of the box, the horizontal one first. Returns false when one
// cannot be read.
static bool shapeCenter(const std::vector<std::string> &words, size_t from, int em, int w, int h, int &cx, int &cy)
{
    cx = w / 2;
    cy = h / 2;
    bool xSet = false, ySet = false;
    for (size_t i = from; i < words.size(); i++) {
        const std::string &word = words[i];
        if (word == "left") { cx = 0; xSet = true; }
        else if (word == "right") { cx = w; xSet = true; }
        else if (word == "top") { cy = 0; ySet = true; }
        else if (word == "bottom") { cy = h; ySet = true; }
        else if (word == "center") continue;
        else if (!xSet) { if (!cssLength(word, em, w, cx)) return false; xSet = true; }
        else if (!ySet) { if (!cssLength(word, em, h, cy)) return false; ySet = true; }
        else return false;
    }
    return true;
}

// One radius of circle() or ellipse(): a length, a percentage of base, closest-side (the
// default), or farthest-side, from a center at c in a box of size size.
static bool shapeRadius(const std::string &word, int em, int base, int c, int size, int &r)
{
    if (word == "closest-side") r = std::min(c, size - c);
    else if (word == "farthest-side") r = std::max(c, size - c);
    else return cssLength(word, em, base, r);
    return true;
}

// The last pictures' shapes, by picture, size, threshold, and side: a page is laid out
// more than once (counted, drawn, previewed), and each would decode the picture again.
struct PictureShape {
    std::string path;
    int w, h, threshold;
    bool right;
    std::vector<std::pair<int, int>> profile; // band tops and the edge's x, from the box's corner
};
static std::vector<PictureShape> pictureShapes;

void ContentParser::forgetPictureShapes() { std::vector<PictureShape>().swap(pictureShapes); }

bool ContentParser::pictureShape(const std::string &path, int x0, int y0, int w, int h, int threshold, bool right,
                                 std::vector<std::pair<int, int>> &points)
{
    if (path.empty()) return false;
    const PictureShape *found = nullptr;
    for (const PictureShape &s : pictureShapes)
        if (s.path == path && s.w == w && s.h == h && s.threshold == threshold && s.right == right) found = &s;
    if (!found) {
        Image image(path, shapeBase);
        image.zip = shapeZip;
        image.alphaOnly = true;
        image.prepare();
        if (image.imageWidth <= 0 || image.imageHeight <= 0) return false;
        PictureShape shape{path, w, h, threshold, right, {}};
        // Each row's opaque pixel farthest from the box's outer side, or -1 for none, taken
        // as the resized rows are made rather than from the picture held whole. A picture with
        // no alpha (a JPEG, an opaque PNG) is opaque throughout: its box.
        struct RowEdges : RowOutput {
            int threshold;
            bool right;
            std::vector<int> edges;
            int made = 0;
            void row(int y, const uint8_t *pixels, int width) override
            {
                int edge = -1;
                if (right) {
                    for (int x = 0; x < width && edge < 0; x++)
                        if (pixels[x] > threshold) edge = x;
                } else {
                    for (int x = width - 1; x >= 0 && edge < 0; x--)
                        if (pixels[x] > threshold) edge = x + 1;
                }
                if (y >= 0 && y < (int)edges.size()) edges[y] = edge;
                made++;
            }
        } rows;
        rows.threshold = threshold;
        rows.right = right;
        rows.edges.assign(h, right ? 0 : w);
        if (image.format == ImageFormat::PNG) {
            image.rowOutput = &rows;
            image.decodeAndScale(w, h);
            image.rowOutput = nullptr;
            if (rows.made < h) return false;
        }
        const int band = 4;
        for (int top = 0; top < h; top += band) {
            int edge = right ? w : 0;
            bool any = false;
            for (int y = top; y < std::min(h, top + band); y++) {
                if (rows.edges[y] < 0) continue;
                any = true;
                edge = right ? std::min(edge, rows.edges[y]) : std::max(edge, rows.edges[y]);
            }
            // A band with nothing opaque reaches no farther than the box's outer side.
            if (!any) edge = right ? w : 0;
            shape.profile.push_back({top, edge});
        }
        // Kept for the book, so made in its mode's pool, not the layout's arena: a copy, as
        // the shape's own blocks are the arena's.
        Memory::Arena::Pause keeping;
        if (pictureShapes.size() >= 8) pictureShapes.erase(pictureShapes.begin());
        pictureShapes.push_back(PictureShape{shape.path, shape.w, shape.h, shape.threshold, shape.right, shape.profile});
        found = &pictureShapes.back();
    }
    // A staircase down the profile, closed along the box's outer side.
    points.clear();
    int outer = right ? x0 + w : x0;
    points.push_back({outer, y0});
    for (size_t i = 0; i < found->profile.size(); i++) {
        int top = found->profile[i].first;
        int bottom = i + 1 < found->profile.size() ? found->profile[i + 1].first : h;
        points.push_back({x0 + found->profile[i].second, y0 + top});
        points.push_back({x0 + found->profile[i].second, y0 + bottom});
    }
    points.push_back({outer, y0 + h});
    return true;
}

// A rounded corner's points, a quarter of an ellipse of radii rx and ry about (cx, cy), from
// angle start (in quarter turns, y down) on, after the corner before it.
static void shapeCorner(std::vector<std::pair<int, int>> &points, int cx, int cy, int rx, int ry, int start)
{
    for (int i = 0; i <= 8; i++) {
        double angle = M_PI / 2 * (start + i / 8.0);
        points.push_back({cx + (int)lround(rx * cos(angle)), cy + (int)lround(ry * sin(angle))});
    }
}

// CSS's basic shapes for shape-outside, in the float's reference box (margin-box, the
// default, or border-box, padding-box, or content-box; borders are not drawn, so the border
// box is the padding box): polygon(), with an optional fill rule first, of points as lengths
// or percentages; circle() and ellipse(), with radii and a center, which the float follows as
// polygons of 48 points; inset(), with one to four offsets as margins take them and its
// corners rounded as border-radius gives them; or the reference box alone. Text runs up to
// the shape rather than the box. url() (a picture's outline) leaves the float its box.
void ContentParser::shapeFloat(const Style &style, FloatBox &box)
{
    std::string value = trim(style.shapeOutside);
    if (value.compare(0, 4, "url(") == 0) {
        // A picture's shape: where it is opaque, sized to the float's content box.
        size_t close = value.find(')');
        if (close == std::string::npos) return;
        int inTop = style.marginTop, inBottom = style.marginBottom, inLeft = style.ownLeft, inRight = style.ownRight;
        int x0 = box.x + std::max(0, inLeft), y0 = box.top + std::max(0, inTop);
        int w = box.width - std::max(0, inLeft) - std::max(0, inRight);
        int h = box.bottom - box.top - std::max(0, inTop) - std::max(0, inBottom);
        std::vector<std::pair<int, int>> points;
        if (w <= 0 || h <= 0 || !pictureShape(value.substr(4, close - 4), x0, y0, w, h, style.shapeThreshold, box.right, points)) return;
        box.shape = std::move(points);
        int margin;
        if (!style.shapeMargin.empty() && cssLength(style.shapeMargin, style.pixels, box.width, margin)) box.shapeMargin = std::max(0, margin);
        return;
    }
    size_t open = value.find('(');
    size_t close = value.rfind(')');
    std::string name, rest, list;
    if (open == std::string::npos) {
        rest = value;
        name = "inset";
        list = "0";
    } else {
        if (close == std::string::npos || close < open) return;
        name = trim(value.substr(0, open));
        rest = trim(value.substr(close + 1));
        list = value.substr(open + 1, close - open - 1);
    }
    // The reference box, within the margin box the float takes.
    int inTop = 0, inRight = 0, inBottom = 0, inLeft = 0;
    int marginTop = style.marginTop - style.ownPadding[0], marginRight = style.ownRight - style.ownPadding[1];
    int marginBottom = style.marginBottom - style.ownPadding[2], marginLeft = style.ownLeft - style.ownPadding[3];
    if (rest == "border-box" || rest == "padding-box" || rest == "content-box") {
        inTop = marginTop; inRight = marginRight; inBottom = marginBottom; inLeft = marginLeft;
        if (rest == "content-box") {
            inTop += style.ownPadding[0]; inRight += style.ownPadding[1];
            inBottom += style.ownPadding[2]; inLeft += style.ownPadding[3];
        }
    } else if (!rest.empty() && rest != "margin-box") return;
    int x0 = box.x + std::max(0, inLeft), y0 = box.top + std::max(0, inTop);
    int w = box.width - std::max(0, inLeft) - std::max(0, inRight);
    int h = box.bottom - box.top - std::max(0, inTop) - std::max(0, inBottom);
    if (w <= 0 || h <= 0) return;
    int em = style.pixels;
    std::vector<std::pair<int, int>> points;
    if (name == "polygon") {
        size_t start = 0;
        while (start <= list.size()) {
            size_t comma = list.find(',', start);
            std::string point = trim(list.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
            start = comma == std::string::npos ? list.size() + 1 : comma + 1;
            if (point == "nonzero" || point == "evenodd" || point.empty()) continue;
            size_t space = point.find_first_of(" \t");
            if (space == std::string::npos) return;
            int px, py;
            if (!cssLength(trim(point.substr(0, space)), em, w, px) ||
                !cssLength(trim(point.substr(space)), em, h, py)) return;
            points.push_back({x0 + px, y0 + py});
        }
    } else if (name == "circle" || name == "ellipse") {
        std::vector<std::string> words = shapeWords(list);
        size_t at = std::find(words.begin(), words.end(), "at") - words.begin();
        int cx, cy;
        if (!shapeCenter(words, at + 1, em, w, h, cx, cy)) return;
        int rx, ry;
        if (name == "circle") {
            if (at > 1) return;
            std::string radius = at == 1 ? words[0] : "closest-side";
            // A circle's percentage is of the box's diagonal over the square root of two.
            int base = (int)lround(sqrt(((double)w * w + (double)h * h) / 2));
            if (radius == "closest-side") rx = std::min({cx, w - cx, cy, h - cy});
            else if (radius == "farthest-side") rx = std::max({cx, w - cx, cy, h - cy});
            else if (!cssLength(radius, em, base, rx)) return;
            ry = rx;
        } else {
            if (at != 0 && at != 2) return;
            if (!shapeRadius(at == 2 ? words[0] : "closest-side", em, w, cx, w, rx) ||
                !shapeRadius(at == 2 ? words[1] : "closest-side", em, h, cy, h, ry)) return;
        }
        if (rx <= 0 || ry <= 0) return;
        for (int i = 0; i < 48; i++) {
            double angle = 2 * M_PI * i / 48;
            points.push_back({x0 + cx + (int)lround(rx * cos(angle)), y0 + cy + (int)lround(ry * sin(angle))});
        }
    } else if (name == "inset") {
        std::vector<std::string> words = shapeWords(list);
        size_t round = std::find(words.begin(), words.end(), "round") - words.begin();
        if (round == 0 || round > 4) return;
        int offsets[4];
        for (size_t i = 0; i < round; i++)
            if (!cssLength(words[i], em, i % 2 ? w : h, offsets[i])) return;
        int top = offsets[0], right = round > 1 ? offsets[1] : top;
        int bottom = round > 2 ? offsets[2] : top, left = round > 3 ? offsets[3] : right;
        if (left + right >= w || top + bottom >= h) return;
        int l = x0 + left, r = x0 + w - right, t = y0 + top, b = y0 + h - bottom;
        // Its corners' radii as border-radius gives them: one to four horizontal radii, then
        // after "/" one to four vertical ones (the horizontal ones again without), top left,
        // top right, bottom right, bottom left; percentages of the inset rectangle's width and
        // height; scaled down together should two on a side overlap.
        double radius[2][4] = {{0, 0, 0, 0}, {0, 0, 0, 0}};
        if (round < words.size()) {
            std::vector<std::string> sets[2];
            int which = 0;
            for (size_t i = round + 1; i < words.size(); i++) {
                if (words[i] == "/") { which = 1; continue; }
                size_t slash = words[i].find('/');
                if (slash != std::string::npos) {
                    if (slash > 0) sets[which].push_back(words[i].substr(0, slash));
                    which = 1;
                    if (slash + 1 < words[i].size()) sets[1].push_back(words[i].substr(slash + 1));
                } else sets[which].push_back(words[i]);
            }
            if (sets[1].empty()) sets[1] = sets[0];
            for (int axis = 0; axis < 2; axis++) {
                std::vector<std::string> &set = sets[axis];
                if (set.empty() || set.size() > 4) return;
                int n = set.size(), values[4];
                for (int i = 0; i < n; i++)
                    if (!cssLength(set[i], em, axis ? b - t : r - l, values[i])) return;
                int corner[4] = {values[0], n > 1 ? values[1] : values[0], n > 2 ? values[2] : values[0],
                                 n > 3 ? values[3] : (n > 1 ? values[1] : values[0])};
                for (int i = 0; i < 4; i++) radius[axis][i] = std::max(0, corner[i]);
            }
            double scale = 1;
            auto fit = [&](double a, double c, double side) { if (a + c > side && a + c > 0) scale = std::min(scale, side / (a + c)); };
            fit(radius[0][0], radius[0][1], r - l);
            fit(radius[0][3], radius[0][2], r - l);
            fit(radius[1][0], radius[1][3], b - t);
            fit(radius[1][1], radius[1][2], b - t);
            for (auto &axis : radius) for (double &v : axis) v *= scale;
        }
        auto rx = [&](int i) { return (int)lround(radius[0][i]); };
        auto ry = [&](int i) { return (int)lround(radius[1][i]); };
        shapeCorner(points, l + rx(0), t + ry(0), rx(0), ry(0), 2);
        shapeCorner(points, r - rx(1), t + ry(1), rx(1), ry(1), 3);
        shapeCorner(points, r - rx(2), b - ry(2), rx(2), ry(2), 0);
        shapeCorner(points, l + rx(3), b - ry(3), rx(3), ry(3), 1);
    } else return;
    if (points.size() < 3) return;
    box.shape = std::move(points);
    int margin;
    if (!style.shapeMargin.empty() && cssLength(style.shapeMargin, em, box.width, margin)) box.shapeMargin = std::max(0, margin);
}

void ContentParser::clearFloats(int sides)
{
    if (floats.empty()) return;
    updateMetrics();
    applySpace();
    int top = lineTop(), bottom = top;
    floats.each([&](const FloatBox &f) {
        if ((f.right ? CLEAR_RIGHT : CLEAR_LEFT) & sides) bottom = std::max(bottom, f.bottom);
    });
    if (bottom > top) pageSpacing += bottom - top;
    if (lineStarted && lineEmpty()) fitLine();
}

ContentParser::FloatResult ContentParser::parseFloatText(const std::vector<int> &text, const Style &style, bool draw, const Style *around)
{
    // Text floats beside the lines; to the page's top or foot only a picture floats.
    if (!sideFloat(style.floatSide)) return FLOAT_UNSUITED;
    updateMetrics();
    size_t from = 0, to = text.size();
    while (from < to && (text[from] == ' ' || text[from] == '\n')) from++;
    while (to > from && (text[to - 1] == ' ' || text[to - 1] == '\n')) to--;
    if (from == to) return FLOAT_UNSUITED;
    int containerLeft = style.left - style.ownLeft, containerRight = style.right - style.ownRight;
    int column = EPD_HEIGHT - 2 * horizontalMargin() - containerLeft - containerRight;
    // Its box is as tall as its line, as CSS sets a line of text: the text's line height,
    // less its glyphs' height, is leading, half above them and half below.
    std::vector<Character> characters;
    bool wordStart = true;
    int width = 0, ascent = 0, descent = 0;
    for (size_t i = from; i < to; i++) {
        Character c = character(text[i], style, wordStart);
        width += characterWidth(c);
        int ascender, descender, height;
        renderer->fontHandler.textMetrics(c.style, ascender, descender, height);
        int used = spacingRounded(Device::getInstance().renderSettings.lineHeight, c.lineHeight >= 0 ? c.lineHeight : height);
        int leading = used - (ascender - descender);
        ascent = std::max(ascent, ascender + leading / 2);
        descent = std::max(descent, -descender + leading - leading / 2);
        characters.push_back(c);
    }
    // An initial letter (CSS Inline 3's initial-letter: size, sink) is sized by the lines
    // around it: its capitals reach from the top of the first line's capitals to the baseline
    // of line sink, size lines below, and the lines beside it run on until they clear the
    // foot of its glyphs, a Q's tail say. Otherwise its box is its own line's.
    int letterBaseline = -1; // from the box's top, for an initial letter
    if (style.initialLetter > 0 && around) {
        bool wordStartAround = true;
        Character body = character('H', *around, wordStartAround);
        int ascender, descender, height;
        renderer->fontHandler.textMetrics(body.style, ascender, descender, height);
        int line = spacingRounded(Device::getInstance().renderSettings.lineHeight, body.lineHeight >= 0 ? body.lineHeight : height);
        int leading = line - (ascender - descender);
        int firstBaseline = ascender + leading / 2;
        auto capHeight = [&](const FontHandler::TextStyle &textStyle) {
            bool realBold, realItalic;
            int scale;
            OutlineFont &face = renderer->fontHandler.textFace(textStyle, realBold, realItalic, scale);
            int units = face.capHeightUnits(), em = face.unitsPerEm();
            return units > 0 && em > 0 ? (int)((int64_t)units * textStyle.pixels / em) : textStyle.pixels * 7 / 10;
        };
        int bodyCap = capHeight(body.style);
        int sink = std::max(1, style.initialSink);
        // The letter's capitals span size lines: the first line's capitals and size - 1 lines.
        int wanted = bodyCap + (style.initialLetter - 100) * line / 100;
        int own = std::max(1, capHeight(characters.front().style));
        int pixels = std::max(1, (int)((int64_t)characters.front().style.pixels * wanted / own));
        width = 0;
        int below = 0;
        for (Character &c : characters) {
            c.style.pixels = pixels;
            c.width = renderer->text.measure(c);
            width += characterWidth(c);
            bool realBold, realItalic;
            int scale;
            OutlineFont &face = renderer->fontHandler.textFace(c.style, realBold, realItalic, scale);
            const OutlineFont::Glyph &glyph = face.glyph(c.index);
            below = std::max(below, (glyph.rows - glyph.top) * scale);
        }
        letterBaseline = firstBaseline + (sink - 1) * line;
        // Lines are set beside it through line sink, and on until one clears its foot.
        ascent = letterBaseline;
        descent = std::max(sink * line - letterBaseline, below + line / 8);
    }
    // A float of a few letters is a drop cap or a number; longer text, such as a pull quote,
    // is set in the lines as before, since a float's own lines are not laid out.
    if (width * 3 > column) return FLOAT_UNSUITED;
    int outerW = width + style.ownLeft + style.ownRight;
    int boxTop = letterBaseline >= 0 ? 0 : style.floatTop, boxBottom = letterBaseline >= 0 ? 0 : style.floatBottom;
    int outerH = std::max(1, std::max(1, ascent + descent) + boxTop + boxBottom);
    int x, y;
    int top = floatTop();
    if (!placeFloat(style.floatSide == FLOAT_RIGHT, outerW, outerH, containerLeft, containerRight, top, x, y)) {
        if (currentLine > 0 || !lineEmpty()) return FLOAT_NO_ROOM;
        y = top; // alone on its page, it is set however tall it is
        x = style.floatSide == FLOAT_RIGHT ? EPD_HEIGHT - horizontalMargin() - containerRight - outerW
                                           : horizontalMargin() + containerLeft;
        floats.push_back({style.floatSide == FLOAT_RIGHT, x, y, outerW, y + outerH});
    }
    if (draw) {
        int px = x + style.ownLeft;
        int baseline = EPD_WIDTH - (y + boxTop + ascent);
        for (const Character &c : characters)
            px += c.advance >= 0 ? c.advance : renderer->drawTextCharacter(px, baseline + c.rise, c.index, c.style);
    }
    if (lineStarted && lineEmpty()) fitLine();
    return FLOAT_PLACED;
}

void ContentParser::parseFloatImage(Image &image, Style &style, bool draw)
{
    Style given = style; // as it came, for a float that waits for the next page
    if (earlierWaiting()) {
        // A float before it waits for a later page: it waits behind it.
        pageFloats.push_back({image.path(), image.base(), image.zip, given});
        image.imageWidth = image.imageHeight = 0;
        return;
    }
    if (!sideFloat(style.floatSide)) {
        parseBlockFloat(image, style, draw, given);
        return;
    }
    if (style.floatPage) {
        // At the top of its page, if nothing is set on it yet; else of the next, whichever
        // side that is: break-before applies to blocks in the flow (CSS Fragmentation), so a
        // float's asks for no side.
        bool pageEmpty = currentLine == 0 && lineEmpty() && floats.empty() && pageSpacing <= verticalMargin();
        if (!pageEmpty) {
            pageFloats.push_back({image.path(), image.base(), image.zip, style});
            image.imageWidth = image.imageHeight = 0; // nothing is placed here
            return;
        }
        pendingSpace = 0;
    }
    imageSize(image, style);
    int w = style.width, h = style.height;
    int containerLeft = style.left - style.ownLeft, containerRight = style.right - style.ownRight;
    bool right = style.floatSide == FLOAT_RIGHT;
    int top = floatTop();
    int x, y;
    // The float is its figure's width, if wider than the picture, which sits in it by its
    // own margins.
    auto boxW = [&] { return std::max(w, style.floatBoxWidth); };
    auto inset = [&] {
        int spare = boxW() - w;
        return style.autoLeft && style.autoRight ? spare / 2 : style.autoLeft ? spare : 0;
    };
    auto outerW = [&] { return boxW() + style.ownLeft + style.ownRight; };
    auto outerH = [&] { return h + style.marginTop + style.marginBottom; };
    bool fits = w > 0 && h > 0 && placeFloat(right, outerW(), outerH(), containerLeft, containerRight, top, x, y);
    // Empty of text and floats, page floats at its top and foot included: on a page holding
    // only a page float, one that does not fit below it waits for the next page rather than
    // being set over the page's foot.
    bool empty = currentLine == 0 && lineEmpty() && floats.empty() && !topFloats && !footReserved;
    if (!fits && !empty && w > 0 && h > 0) {
        // It goes to the top of the next page, whole, and the text after it goes on filling
        // this one, as CSS pushes a float that does not fit to the next page, where it waits
        // with the page floats, in order.
        pageFloats.push_back({image.path(), image.base(), image.zip, given});
        image.imageWidth = image.imageHeight = 0; // nothing is placed here
        return;
    }
    if (!fits) {
        y = top;
        x = right ? EPD_HEIGHT - horizontalMargin() - containerRight - outerW() : horizontalMargin() + containerLeft;
        floats.push_back({right, x, y, outerW(), y + outerH()});
    }
    // float-offset pushes it from its side toward the other, within the column; the text
    // flows around it where it lands.
    int offset = 0, column = EPD_HEIGHT - 2 * horizontalMargin() - containerLeft - containerRight;
    if (!style.floatOffset.empty() && cssLength(style.floatOffset, style.pixels, column, offset)) {
        offset = std::clamp(offset, 0, std::max(0, column - outerW()));
        x += right ? -offset : offset;
    }
    FloatBox placed = floats.last();
    placed.x = x;
    shapeFloat(style, placed);
    floats.setLast(placed);
    style.width = w;
    style.height = h;
    if (draw && w > 0 && h > 0) {
        image.draw(*renderer, x + style.ownLeft + inset(), y + style.marginTop, w, h, false);   // as any picture is
    } else {
        image.imageWidth = w;
        image.imageHeight = h;
    }
    if (lineStarted && lineEmpty()) fitLine();
}

// Where a word that does not fit may break: after a soft hyphen, and, where hyphenation is on,
// within each run of its letters where its language's patterns allow, leaving at least the
// language's fewest letters each side. The setting decides: Off never breaks; Always uses the
// patterns unless the book's CSS says hyphens: none; Book's choice uses them only for
// hyphens: auto. Soft hyphens break wherever CSS allows (anything but none). Returns the
// characters, counting first, before the latest break whose part and hyphen fit room.
// Words broken across lines, worked out afresh at each layout.
static CacheStats::Counter hyphenStats("words hyphenated");

template <typename At>
int ContentParser::hyphenation(const Character &first, int n, At rest, int room, const Style &style, int family)
{
    ProfileSpan span(PROFILE_HYPHEN);
    hyphenStats.miss();
    int setting = Device::getInstance().renderSettings.hyphenation;
    if (setting == HYPHENATE_OFF || style.hyphens == HYPHENS_NONE) return 0;
    bool patterns = setting == HYPHENATE_ALWAYS || style.hyphens == HYPHENS_AUTO;
    // A word of more characters than the hyphenator takes letters is not hyphenated, as TeX
    // hyphenates none longer than 63: within fixed buffers, allocating nothing.
    const int most = Hyphenator::WORD_MOST;
    if (n < 2 || n > most) return 0;
    auto at = [&](int i) -> Character { return i == 0 ? first : rest(i - 1); };
    // Breaks before character b, for b from 1 to n - 1.
    bool can[most + 1] = {};
    for (int b = 1; b < n; b++) can[b] = at(b - 1).index == 0x00AD;
    const Hyphenator *hyphenator = patterns ? Hyphenator::forLanguage(style.language) : nullptr;
    if (hyphenator) {
        // Each run of letters, soft hyphens skipped, is hyphenated on its own.
        int letters[most], positions[most];   // a run's letters, lowercase, and the character each is
        bool letterBreaks[most + 1];
        int i = 0;
        while (i < n) {
            int count = 0;
            while (i < n && (hyphenLetter(at(i).index) || at(i).index == 0x00AD)) {
                if (at(i).index != 0x00AD) {
                    letters[count] = hyphenLower(at(i).index);
                    positions[count++] = i;
                }
                i++;
            }
            if (count >= hyphenator->left + hyphenator->right) {
                hyphenator->breaks(letters, count, letterBreaks);
                for (int p = 1; p < count; p++)
                    if (letterBreaks[p]) can[positions[p]] = true;
            }
            if (!count) i++;
        }
    }
    bool hyphenStart = false;
    int hyphen = characterWidth(character('-', style, hyphenStart, family));
    int best = 0, width = 0;
    for (int b = 1; b < n; b++) {
        width += characterWidth(at(b - 1));
        if (width + hyphen > room) break;
        if (can[b]) best = b;
    }
    return best;
}

void ContentParser::setOverflow(const std::vector<int> &text, int from, int base)
{
    from = std::max(from, 0);
    if (from >= (int)text.size()) return;
    overflowText = &text;
    overflowFrom = from;
    overflowBase = base;
}
