#include "cacheStats.h"
#include "allocation.h"
#include "profile.h"
#include "split.h"
#include <htmlParser.h>
#include <exception>
#include <strings.h>
#include <algorithm>
#include <esp_log.h>
#include <ctype.h>
#include <wctype.h>
#include <string.h>
#include "device.h"
#include "esp_heap_caps.h"
#include "frame.h"
#include "hyphenator.h"

//This code is a heavily modified version of Atomic 14's Epub reader

// Text nodes before a preview's page: skipped whole without decoding (hits), or decoded (misses).
static CacheStats::Counter skippedTextStats("text skipped undecoded");
static const char *TAG = "HTML Parser";

const std::vector<std::string_view> HEADER_TAGS = {"h1", "h2", "h3", "h4", "h5", "h6"};
// Elements laid out as blocks unless the book's CSS says otherwise.
const std::vector<std::string_view> BLOCK_TAGS  = {"p", "li", "div", "blockquote", "svg", "table", "tbody", "thead", "tfoot",
    "tr", "td", "th", "caption", "center", "pre", "ul", "ol", "dl", "dt", "dd", "section", "article", "aside", "header",
    "footer", "nav", "figure", "figcaption", "main", "address", "hgroup", "h1", "h2", "h3", "h4", "h5", "h6"};
const std::vector<std::string_view> LIST_TAGS = {"ul", "ol"};
const std::vector<std::string_view> EMPTY_LINE_TAGS = {"br", "br/"};
const std::vector<std::string_view> IMAGE_TAGS = {"img"};
const std::vector<std::string_view> COVER_TAGS = {"image"};
const std::vector<std::string_view> SKIP_TAGS = {"title", "hidden", "script"};
const std::vector<std::string_view> BODY_TAGS = {"body"};
const std::vector<std::string_view> LINK_TAGS = {"link"};

inline bool matches(std::string_view tag_name,
                    const std::vector<std::string_view>& possible_tags)
{
    return std::find(possible_tags.begin(), possible_tags.end(), tag_name)
           != possible_tags.end();
}

static std::string normalize_path(const std::string& path) {
    std::vector<std::string> parts;
    forEachField(path, '/', [&](std::string_view item) {
        if (item.empty() || item == ".") return;
        if (item == "..") {
            if (!parts.empty()) parts.pop_back();
        } else {
            parts.emplace_back(item);
        }
    });

    // Reconstruct normalized path
    std::string normalized;
    for (size_t i = 0; i < parts.size(); i++) {
        normalized += parts[i];
        if (i + 1 < parts.size()) normalized += "/";
    }
    return normalized;
}

// Chapters are parsed without replacing entities (text is decoded as it is drawn), so a
// path in an attribute, such as "J&amp;W.css", has its XML entities replaced here.
std::string attributePath(const char *value)
{
    std::string out;
    for (const char *p = value; *p; p++) {
        const char *semi = *p == '&' ? strchr(p, ';') : nullptr;
        if (!semi || semi - p > 10) { out += *p; continue; }
        std::string name(p + 1, semi - p - 1);
        long code = -1;
        if (name == "amp") code = '&';
        else if (name == "lt") code = '<';
        else if (name == "gt") code = '>';
        else if (name == "quot") code = '"';
        else if (name == "apos") code = '\'';
        else if (name.size() > 1 && name[0] == '#')
            code = name[1] == 'x' || name[1] == 'X' ? strtol(name.c_str() + 2, nullptr, 16) : strtol(name.c_str() + 1, nullptr, 10);
        if (code <= 0 || code > 0x10FFFF) { out += *p; continue; }
        // UTF-8
        if (code < 0x80) out += (char)code;
        else if (code < 0x800) { out += (char)(0xC0 | code >> 6); out += (char)(0x80 | (code & 0x3F)); }
        else if (code < 0x10000) { out += (char)(0xE0 | code >> 12); out += (char)(0x80 | (code >> 6 & 0x3F)); out += (char)(0x80 | (code & 0x3F)); }
        else { out += (char)(0xF0 | code >> 18); out += (char)(0x80 | (code >> 12 & 0x3F)); out += (char)(0x80 | (code >> 6 & 0x3F)); out += (char)(0x80 | (code & 0x3F)); }
        p = semi;
    }
    return out;
}

// Resolve relative or absolute EPUB path
std::string resolve_relative_path(const std::string& base_file,
                                  const std::string& relative,
                                  const std::string& epub_base) {
    std::string full_path;

    if (relative.empty()) {
        return "";
    }
    // A URL with a scheme ("http:", "https:"), unlike a path, is outside the book, on the
    // web, which the reader does not reach (RFC 3986: a letter, then letters, digits, "+",
    // "-", or ".", then a colon).
    if (isalpha((unsigned char)relative[0])) {
        size_t i = 1;
        while (i < relative.size() && (isalnum((unsigned char)relative[i]) || strchr("+-.", relative[i]))) i++;
        if (i < relative.size() && relative[i] == ':') return "";
    }

    if (relative[0] == '/') {
        // Absolute path inside EPUB → relative to epub_base
        full_path = epub_base + relative.substr(1); // strip leading '/'
    } else {
        // Relative path → relative to base_file’s directory
        std::string base_dir = base_file.substr(0, base_file.find_last_of("/\\") + 1);
        full_path = base_dir + relative;
    }

    return normalize_path(full_path);
}

// Without PSRAM, a text node's code points, for the parser laying a chapter out: a piece of
// text (1 KB, xmlTree.cpp's TEXT_PIECE) is up to as many code points, 4 KB in one block,
// which each layout's parser asked for afresh at its first long text, and The Last Unicorn's
// chapter 5 was refused on the X3 there. Made once in what lasts, lent to each parser in
// turn, and given way as the caches do while no parser has it.
namespace {
constexpr size_t CODE_POINTS_RESERVED = 1024 + 64;
struct {
  std::vector<int> codePoints;
  bool lent = false;
} spareText;
} // namespace

// The spare text is let go only as the book's mode ends: given way as memory ran short, the
// next layout pass needed its 4.3 KB whole again in a book pool already broken up, and was
// refused (The Burden, reopened on the X3, its chapters counted again: the startup's
// shortage).
void HtmlParser::endMode()
{
  if (!spareText.lent) std::vector<int>().swap(spareText.codePoints);
}

HtmlParser::HtmlParser(const char *html, int length, const std::string &base_path,int page, EpubParser *epub, unsigned char *leftScreenBuffer, unsigned char *rightScreenBuffer)
  : chapterSheet(epub, base_path)
{
  if (!BOARD_PSRAM && !spareText.lent) {
    // Lent before it is made; kept lent unless making it fails.
    spareText.lent = true;
    auto unlend = Memory::onUnwind([] { spareText.lent = false; });
    if (spareText.codePoints.capacity() < CODE_POINTS_RESERVED) {
      Memory::Region::Use region(Memory::modePool());
      spareText.codePoints.reserve(CODE_POINTS_RESERVED);
    }
    decoded.swap(spareText.codePoints);
    borrowedText = true;
  }
  this->base_path = base_path;
  this->targetPage = page;
  this->currentPage = 0;
  this->renderer = Device::getInstance().renderer;
  this->contentParser = new ContentParser(renderer);
  contentParser->owedBoxes = &owedBoxes;
  this->epub = epub;
  this->leftScreenBuffer = leftScreenBuffer;
  this->rightScreenBuffer = rightScreenBuffer;
  if(this->renderer) this->renderer->framebuffer = leftScreenBuffer;
  this->htmlLength = length;
  this->htmlRaw = html;
}

// A chapter read from source, length bytes long, rather than from memory.
HtmlParser::HtmlParser(xml::Source source, void *context, size_t length, const std::string &base_path, int page,
                       EpubParser *epub, unsigned char *leftScreenBuffer, unsigned char *rightScreenBuffer)
  : HtmlParser(nullptr, (int)length, base_path, page, epub, leftScreenBuffer, rightScreenBuffer)
{
  this->source = source;
  this->sourceContext = context;
}

HtmlParser::~HtmlParser()
{
  delete contentParser;
  if (borrowedText) {
    // Given back only if it did not grow, so it is still the block made in what lasts.
    if (decoded.capacity() == CODE_POINTS_RESERVED) {
      decoded.clear();
      spareText.codePoints.swap(decoded);
    }
    spareText.lent = false;
  }
}

// Whether the walk stops for a press waiting, which a spread laid out ahead gives way to.
bool HtmlParser::givingWay()
{
  Device &device = Device::getInstance();
  if (abandonOnInput && (device.inputPending() || device.consoleAsked)) {
    abandoned = doneParsing = true;
    return true;
  }
  return false;
}

// Compute an element's style: its parent's, with the style sheet's declarations for it
// applied. The block argument returns whether it is laid out as a block.
// Element styles worked out as a start tag is read (keptTogether) and taken again by the
// element's visit (hits), or worked out for the visit (misses).
static CacheStats::Counter startStyleStats("start tag styles");

// The direction HTML's dir attribute sets, or inherited when it is none of ltr, rtl, auto.
static int htmlDirection(const char *dir, int inherited)
{
  if (strcasecmp(dir, "rtl") == 0) return DIRECTION_RTL;
  if (strcasecmp(dir, "ltr") == 0) return DIRECTION_LTR;
  if (strcasecmp(dir, "auto") == 0) return DIRECTION_AUTO;
  return inherited;
}

Style HtmlParser::elementStyle(const xml::XMLElement &element, bool &block, bool floating)
{
  if (startStyle.element == &element && !floating && startStyle.depth == styleHierarchy.size())
  {
    startStyleStats.hit();
    startStyle.element = nullptr;
    block = startStyle.block;
    return *startStyle.style;
  }
  startStyleStats.miss();
  Style style(styleHierarchy.empty() ? nullptr : &styleHierarchy.back());
  const StyleMap &declarations = declarationsOf(element);
  // The declarations are the cascade's memo's or its work's, which no cache's giving way
  // frees: they last until the next lookup.
  std::string tag = element.Name();
  for (char &c : tag) c = tolower((unsigned char)c);
  block = matches(tag, BLOCK_TAGS);
  // A table's rows are lines, and their cells run along them.
  const xml::XMLNode *parent = element.Parent();
  if ((tag == "td" || tag == "th") && parent && parent->ToElement() && strcasecmp(parent->ToElement()->Name(), "tr") == 0)
    block = false;
  auto display = declarations.find("display");
  if (display != declarations.end())
  {
    std::string value = trim(display->second);
    if (value == "inline" || value == "inline-block") block = false;
    else if (value == "block" || value == "list-item" || value.compare(0, 5, "table") == 0) block = true;
  }
  if (block) style.paragraph = tag == "p";
  // HTML's dir, as the user agent's style sheet sets direction from it, so the book's CSS
  // may say otherwise.
  if (const char *dir = element.Attribute("dir")) style.direction = htmlDirection(dir, style.direction);
  // A float is a block, with its margins, whatever its element.
  style.apply(declarations, block || floating);
  // A block's direction is its paragraphs'; an inline element's (a <span dir="rtl"> opening
  // a paragraph, as Lane's Lexicon heads each entry) is only its own text's.
  if (block || floating) style.paragraphDirection = style.direction;
  // The element's language, for hyphenation, which its descendants inherit.
  const char *lang = element.Attribute("xml:lang");
  if (!lang) lang = element.Attribute("lang");
  if (lang && *lang) style.language = Hyphenator::languageId(lang);
  return style;
}

// Return the width a table cell's text would take on a line.
const std::vector<int> &HtmlParser::decodedText(const char *value)
{
  utf8ToCodePoints(value ? value : "", decoded);
  decodeHtmlEntities(decoded, decoded);
  return decoded;
}

int HtmlParser::cellWidth(const xml::XMLElement &cell, const Style &style)
{
  FontHandler::TextStyle text;
  text.pixels = style.pixels;
  text.bold = style.bold;
  text.italic = style.italic;
  text.family = renderer->fontHandler.runFamily(style.fontClass, style.namedFamily, style.bodyClass,
                                                Device::getInstance().renderSettings.fontUsage);
  int width = 0;
  for (const xml::XMLNode *node = cell.FirstChild(); node; node = node->NextSibling())
  {
    // Each element's text in its own style (a <small> page heading, say), computed beneath
    // this one's, as the cascade will set it.
    if (const xml::XMLElement *child = node->ToElement())
    {
      styleHierarchy.push_back(style);
      bool block;
      Style childStyle = elementStyle(*child, block);
      styleHierarchy.pop_back();
      width += cellWidth(*child, childStyle);
    }
    else if (node->ToText())
      for (int c : decodedText(node->Value())) width += renderer->fontHandler.textWidth(c == 0x00A0 ? ' ' : c, text);
  }
  return width;
}

// Return a table's columns, each as wide as its widest cell, an em apart, as CSS's automatic
// table layout sets them when they fit. A table with a set width (width: 100%, say) shares the
// room left over among its columns in proportion to their widths. When they do not fit a
// line, the first column's text wraps, and the others are set against the table's right edge,
// so a list's page numbers stay flush right. The columns are empty when the table has fewer
// than two, or the first would be left less than a third of the line.
TableColumns HtmlParser::measureColumns(const xml::XMLElement &table, const Style &style)
{
  std::vector<int> widths;
  if (!table.FirstChild() && measuresAgain(table)) {
    // Not held whole: its columns from reading it again.
    if (!streamedWidths(table, style, widths)) widths.clear();
    return columnsFrom(widths, style);
  }
  std::vector<const xml::XMLElement *> rows;
  for (const xml::XMLElement *child = table.FirstChildElement(); child; child = child->NextSiblingElement())
  {
    if (strcasecmp(child->Name(), "tr") == 0) rows.push_back(child);
    else for (const xml::XMLElement *row = child->FirstChildElement("tr"); row; row = row->NextSiblingElement("tr")) rows.push_back(row);
  }
  // Each cell in its own style beneath the table's and its row's, as they will be set (the
  // table not yet among the open elements' styles as it is measured).
  styleHierarchy.push_back(style);
  for (const xml::XMLElement *row : rows)
  {
    bool block;
    styleHierarchy.push_back(elementStyle(*row, block));
    size_t column = 0;
    for (const xml::XMLElement *cell = row->FirstChildElement(); cell; cell = cell->NextSiblingElement(), column++)
    {
      Style cellStyle = elementStyle(*cell, block);
      int width = cellWidth(*cell, cellStyle) + 1;
      if (column >= widths.size()) widths.push_back(0);
      widths[column] = std::max(widths[column], width);
    }
    styleHierarchy.pop_back();
  }
  styleHierarchy.pop_back();
  return columnsFrom(widths, style);
}

// A table's columns from the widest text of each.
TableColumns HtmlParser::columnsFrom(std::vector<int> widths, const Style &style)
{
  TableColumns columns;
  if (widths.size() < 2) return columns;
  int room = contentParser->lineRoom(style), gap = style.pixels;
  int natural = -gap;
  for (int width : widths) natural += width + gap;
  int tableWidth = style.widthSet && style.width > 0 ? std::min(style.width, room) : 0;
  if (natural <= room)
  {
    // Room to spare, shared out up to the table's set width.
    int extra = std::max(0, tableWidth - natural), sum = natural - gap * ((int)widths.size() - 1);
    int given = 0;
    for (size_t i = 0; i < widths.size(); i++)
    {
      int share = sum > 0 ? (int)((int64_t)extra * widths[i] / sum) : 0;
      if (i + 1 == widths.size()) share = extra - given;
      given += share;
      widths[i] += share;
    }
  }
  else
  {
    // The first column takes what the others leave, and wraps.
    int rest = 0;
    for (size_t i = 1; i < widths.size(); i++) rest += widths[i] + gap;
    widths[0] = room - rest;
    if (widths[0] < room / 3) return columns;
  }
  int x = 0;
  for (int width : widths)
  {
    columns.start.push_back(x);
    columns.width.push_back(width);
    x += width + gap;
  }
  return columns;
}

const StyleMap &HtmlParser::declarationsOf(const xml::XMLElement &element)
{
  return styleSheet.computed(element);
}

const StyleMap &HtmlParser::firstLetterOf(const xml::XMLElement &element)
{
  return styleSheet.firstLetter(element);
}

void HtmlParser::registerFontFaces()
{
  if (!epub) return; // the sample page in Book settings has no book
  // A board without books' fonts (board.h) could open none of these faces, and their families
  // resolve by kind; registered, their records ran short in a full book pool (What If? on the
  // X3: 180 chapters cut).
  if (!BOARD_CARD_FONTS) return;
  // Every face, whenever the sheet's faces have grown: a sheet on the card linked after the
  // sheet's own faces comes before them, so registering only those after the last count could
  // skip it; the handler ignores a face it has (FontHandler::addEmbeddedFace). Unchanged, as
  // at most links, nothing is done: every face, each time, was 421,000 blocks over the corpora.
  size_t faces = styleSheet.fontFaceCount();
  if (faces == fontFacesRegistered) return;
  fontFacesRegistered = faces;
  for (size_t i = 0; i < faces; i++)
  {
    const StyleSheet::FontFace &face = styleSheet.fontFace(i);
    std::string path = resolve_relative_path(face.base, face.url, epub->get_base_path());
    if (path.empty()) continue; // on the web, outside the book
    // Written out to the card only when first needed (FontHandler::addEmbeddedFace).
    renderer->fontHandler.addEmbeddedFace(epub->get_path(), face.family, face.weightLow, face.weightHigh, face.italic, path);
  }
}

void HtmlParser::breakPage()
{
  breakPending = false;
  if (previewElement >= 0 && !previewStarted) return; // before a preview's page, nothing is laid out
  bool drawPage = drawingPage();
  contentParser->finishBlock(drawPage);
  if (contentParser->pageHasContent())
  {
    contentParser->finishPage(drawPage);
    contentParser->forcedBreak = true;
    nextPage(-1);
  }
  contentParser->forcedBreak = true;
}

void HtmlParser::placeOnSide(int side)
{
  if (!side || measuring || (previewElement >= 0 && !previewStarted)) return;
  usedSide = true;
  bool left = leftSide();
  if (left == (side == 1)) return;
  bool drawPage = drawingPage();
  contentParser->finishBlock(drawPage);
  contentParser->finishPage(drawPage);
  contentParser->forcedBreak = true;
  nextPage(-1);
}

// Return the marker a list item begins with.
static std::vector<int> listMarker(int listStyle, int number)
{
  std::string text;
  switch (listStyle)
  {
    case LIST_NONE: return {};
    case LIST_DISC: return {0x2022, 0x00A0};
    case LIST_CIRCLE: return {0x25E6, 0x00A0};
    case LIST_SQUARE: return {0x25AA, 0x00A0};
    case LIST_LOWER_ALPHA: case LIST_UPPER_ALPHA:
      for (int n = number; n > 0; n = (n - 1) / 26) text.insert(text.begin(), char((listStyle == LIST_LOWER_ALPHA ? 'a' : 'A') + (n - 1) % 26));
      break;
    case LIST_LOWER_ROMAN: case LIST_UPPER_ROMAN:
    {
      static const struct { int value; const char *numeral; } numerals[] = {
        {1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"}, {100, "c"}, {90, "xc"},
        {50, "l"}, {40, "xl"}, {10, "x"}, {9, "ix"}, {5, "v"}, {4, "iv"}, {1, "i"}};
      int n = std::min(number, 3999);
      for (const auto &numeral : numerals)
        for (; n >= numeral.value; n -= numeral.value) text += numeral.numeral;
      if (listStyle == LIST_UPPER_ROMAN) for (char &c : text) c = toupper(c);
      break;
    }
    default:
      text = std::to_string(number);
  }
  std::vector<int> marker(text.begin(), text.end());
  marker.push_back('.');
  marker.push_back(0x00A0);
  return marker;
}

void HtmlParser::resolveShapeUrl(Style &style)
{
  contentParser->shapeZip = zip;
  contentParser->shapeBase = epub ? epub->get_path() : "";
  std::string &value = style.shapeOutside;
  size_t url = value.find("url(");
  size_t end = url == std::string::npos ? url : value.find(')', url);
  if (end == std::string::npos) return;
  std::string path = value.substr(url + 4, end - url - 4);
  // Marked by the style sheet as within the book already; else relative to the chapter.
  if (!path.empty() && path[0] == '\x1f') path = normalize_path(path.substr(1));
  else {
    path = trim(path);
    if (path.size() >= 2 && (path[0] == '"' || path[0] == '\'') && path.back() == path[0]) path = path.substr(1, path.size() - 2);
    path = epub ? resolve_relative_path(base_path, path, epub->get_base_path()) : "";
  }
  value = value.substr(0, url) + "url(" + path + ")" + value.substr(end + 1);
}

void HtmlParser::setInlineCharacter(const Style &style)
{
  bool drawPage = drawingPage();
  this->styleHierarchy.push_back(style);
  // A line breaks before and after it as beside an ideograph (breakBetween).
  std::vector<int> text{0xFFFC};
  if (contentParser->pictureNeedsNextPage())
  {
    // Its line, and what is begun on it, goes on at the next page's top.
    contentParser->finishPage();
    contentParser->setOverflow(text, 0, -1);
    nextPage(1);
    emptyTextOverflow();
  }
  else contentParser->parseTextBlock(text, false, styleHierarchy.back(), drawPage, -1);
  if(contentParser->overflowing())
  {
    nextPage(contentParser->overflowRemaining());
    emptyTextOverflow();
  }
  this->styleHierarchy.pop_back();
}

// An inline block (display: inline-block): measured as a block of its own, at its CSS width
// or as narrow as its longest line up to the column and its max-width (shrink to fit), its
// baseline its last line's; drawn ahead, when a page it may be on is drawn; and set in its
// line as a picture of itself. One too tall for a page is set as inline content, as before.
bool HtmlParser::layoutInlineBlock(const xml::XMLElement &element)
{
  bool asBlock;
  Style style = elementStyle(element, asBlock, true);
  int margin = contentParser->pageMargin();
  const Style parent = styleHierarchy.back();
  int containerLeft = parent.left, containerRight = parent.right;
  int column = EPD_HEIGHT - 2 * margin - containerLeft - containerRight;
  int own = style.ownLeft + style.ownRight;
  int room = column - own;
  if (style.maxWidth > 0) room = std::min(room, style.maxWidth);
  int contentWidth = style.widthSet ? std::min(style.width, room) : room;
  if (contentWidth < 1) return false;
  int height, widest, words, baseline;
  // Too tall for a page: a block at its width, placed as its line's alignment would place it,
  // its margins its own.
  auto setAsBlock = [&](int width) {
    int offset = parent.align == CENTERED ? (column - width - own) / 2 : parent.align == RIGHT_ALIGN ? column - width - own : 0;
    Style &asBlock = inlineBlockAsBlock.make();
    asBlock = style;
    asBlock.display = DISPLAY_BLOCK;
    asBlock.left = containerLeft + std::max(0, offset) + style.ownLeft;
    asBlock.right = EPD_HEIGHT - 2 * margin - (containerLeft + std::max(0, offset) + own + width) + style.ownRight;
    return false;
  };
  // Without PSRAM, one that cannot be read again where its line is drawn is set as a block:
  // drawn ahead, it took a page-sized buffer.
  if (!BOARD_PSRAM && !readableAgain(element)) return setAsBlock(contentWidth);
  bool fits = measureBox(element, style, containerLeft, contentWidth, height, widest, words, &baseline);
  if (!style.widthSet && widest > 0 && widest < contentWidth)
  {
    contentWidth = widest;
    if (fits) fits = measureBox(element, style, containerLeft, contentWidth, height, widest, words, &baseline);
  }
  // Measured before a preview's page too: one set as a block there has its text nodes
  // counted, as counting the pages did, so the preview's start names the same text.
  if (!fits) return setAsBlock(contentWidth);
  if (previewElement >= 0 && !previewStarted) return true; // before the preview's page
  if (doneParsing) return true;
  int width = contentWidth + own;
  contentParser->wordCount += words;
  std::shared_ptr<std::vector<unsigned char>> pixels;
  std::shared_ptr<const BoxSource> box;
  int x = margin + containerLeft, y = contentParser->pageTop();
  if (!measuring && (pageDrawn(currentPage) || pageDrawn(currentPage + 1)) && !(box = boxSource(element, width)) && BOARD_PSRAM)
  {
    pixels = std::make_shared<std::vector<unsigned char>>(FRAME_BYTES, 0);
    unsigned char *framebuffer = renderer->framebuffer;
    renderer->framebuffer = pixels->data();
    drawingAhead = true;
    drawBox(element, x, y, width);
    drawingAhead = false;
    renderer->framebuffer = framebuffer;
  }
  struct SettingBox {
    HtmlParser *parser;
    SettingBox(HtmlParser *p) : parser(p) { parser->settingInlinePicture = true; }
    ~SettingBox() { parser->settingInlinePicture = false; parser->contentParser->pendingPicture.reset(); }
  } settingBox{this};
  contentParser->setInlineBox(width, height, baseline, pixels, box, x, y, style);
  setInlineCharacter(style);
  return true;
}

void HtmlParser::layoutImage(const std::string &imagePath, Style style)
{
  if (style.shapeOutside.find("url(") != std::string::npos) resolveShapeUrl(style);
  if(!tocPending.empty() && !measuring) placeTocEntries();
  Image image = Image(imagePath,epub->get_path());
  image.zip = this->zip;
  image.cover = imagePath == epub->getCoverImagePath();
  bool drawPage = drawingPage();
  // Its own size, from the book's table (pictureSizes.h), read before layout changes it.
  image.prepare();
  image.cached = true;   // parseImage need not read its size again

  if (style.floatSide == FLOAT_SNAP_INLINE)
    style.floatSide = contentParser->snapInlineSide(image, style, style.display != DISPLAY_BLOCK && contentParser->lineHasWords());

  // An inline picture (CSS's <img>, unless its display is block) is set in its line, as a
  // character.
  if (style.display != DISPLAY_BLOCK && style.floatSide == FLOAT_NONE && !image.cover &&
      contentParser->setInlinePicture(image, style))
  {
    struct SettingPicture {
      HtmlParser *parser;
      SettingPicture(HtmlParser *p) : parser(p) { parser->settingInlinePicture = true; }
      ~SettingPicture() { parser->settingInlinePicture = false; parser->contentParser->pendingPicture.reset(); }
    } settingPicture{this};
    setInlineCharacter(style);
    if(drawingPage()) imagePresentOnPage = true;
    return;
  }

  this->styleHierarchy.push_back(style);
  // A floated image sits beside the lines, so the line it begins in goes on.
  if (style.floatSide == FLOAT_NONE || image.cover) contentParser->finishBlock(drawPage, styleHierarchy.back().align);
  contentParser->parseImage(image,styleHierarchy.back(),drawPage);

  if(drawPage && !contentParser->imageOverflowBuffer) imagePresentOnPage=true;

  // An image that overflows goes to the next page whole, and on again should the page floats
  // waiting for that page leave it too little room (each page takes at least one of them).
  while (contentParser->imageOverflowBuffer && !doneParsing)
  {
      contentParser->finishBlock(drawPage, styleHierarchy.back().align);
      contentParser->finishPage();
      nextPage(-1);
      bool drawPage = drawingPage();
      if(drawPage) imagePresentOnPage=true;
      contentParser->parseOverflowedImage(styleHierarchy.back(), drawPage);
  }

  this->styleHierarchy.pop_back();
}

// Set a floated inline element gathered whole: an image alone in it floats as an image, a few
// letters as a box of text, and anything else is set in the lines, as before floats were.
void HtmlParser::layoutFloat()
{
  // Moved out, so it is let go as the float is set.
  Held<FloatCapture> held = std::move(floatCapture);
  FloatCapture &captured = *held;
  if (previewElement >= 0 && !previewStarted) return; // before the preview's page
  bool onlySpace = std::all_of(captured.text.begin(), captured.text.end(), [](int c) { return c == ' ' || c == '\n'; });
  // A float begins after the lines before a block that floats.
  if (captured.block) contentParser->finishBlock(drawingPage(), styleHierarchy.size() > 1 ? styleHierarchy[styleHierarchy.size() - 2].align : LEFT_ALIGN);
  if (captured.images == 1 && onlySpace)
  {
    Style style = captured.imageStyle;
    // A figure's width limits the image in it, and is the float's.
    if (captured.style.widthSet && !style.widthSet)
      style.maxWidth = style.maxWidth ? std::min(style.maxWidth, captured.style.width) : captured.style.width;
    if (captured.style.widthSet) style.floatBoxWidth = captured.style.width;
    style.floatSide = captured.style.floatSide;
    style.ownLeft = captured.style.ownLeft;
    style.ownRight = captured.style.ownRight;
    style.left = captured.style.left;
    style.right = captured.style.right;
    style.marginTop = captured.style.marginTop;
    style.marginBottom = captured.style.marginBottom;
    style.floatPage = captured.style.floatPage;
    style.floatDefer = captured.style.floatDefer;
    style.floatOffset = captured.style.floatOffset;
    style.snapLength = captured.style.snapLength;
    style.snapEdge = captured.style.snapEdge;
    style.breakSide = captured.style.breakSide;
    if (style.shapeOutside.empty()) style.shapeOutside = captured.style.shapeOutside;
    if (style.shapeMargin.empty()) style.shapeMargin = captured.style.shapeMargin;
    style.shapeThreshold = captured.style.shapeThreshold;
    layoutImage(captured.image, style);
    return;
  }
  if (onlySpace && captured.images == 0) return;
  if (captured.images == 0 && !captured.block)
  {
    if (captured.style.shapeOutside.find("url(") != std::string::npos) resolveShapeUrl(captured.style);
    ContentParser::FloatResult result = contentParser->parseFloatText(captured.text, captured.style, drawingPage(), &captured.around);
    if (result == ContentParser::FLOAT_NO_ROOM)
    {
      // The page ends before it: its line, and the float, begin the next. That page begins
      // at the float's first text node, where a preview starts.
      contentParser->finishBlock(drawingPage(), captured.style.align);
      contentParser->finishPage();
      int node = textNodeIndex, length = textNodeLength;
      textNodeIndex = captured.firstTextNode;
      textNodeLength = 0;
      nextPage(0);
      textNodeIndex = node;
      textNodeLength = length;
      if (doneParsing) return;
      result = contentParser->parseFloatText(captured.text, captured.style, drawingPage(), &captured.around);
    }
    if (result == ContentParser::FLOAT_PLACED) return;
  }
  // Otherwise it is set as it would be without float: a block, its image first and its text
  // (a caption, say) after it, or text in the lines, in the element's own style. Its text is
  // its text nodes joined, so a page beginning in it has no start in one of them that a
  // preview could begin at: such a page is drawn by laying out its chapter.
  struct SettingFloat {
    bool &flag;
    SettingFloat(bool &f) : flag(f) { flag = true; }
    ~SettingFloat() { flag = false; }
  } settingFloat{settingCapturedFloat};
  if (captured.block)
  {
    contentParser->addSpace(captured.flow.marginTop);
    if (captured.images > 0)
    {
      Style style = captured.imageStyle;
      style.floatSide = FLOAT_NONE;
      layoutImage(captured.image, style);
      if (doneParsing) return;
    }
    isNewLine = true;
    afterBreak = false;
  }
  else if (captured.images > 0)
  {
    Style style = captured.imageStyle;
    style.floatSide = FLOAT_NONE;
    layoutImage(captured.image, style);
    if (doneParsing) return;
  }
  bool drawPage = drawingPage();
  bool newLine = isNewLine && !afterBreak;
  if (!onlySpace) contentParser->parseTextBlock(captured.text, newLine, captured.block ? captured.flow : styleHierarchy.back(), drawPage);
  isNewLine = captured.block;
  afterBreak = false;
  if(contentParser->overflowing())
  {
    nextPage(contentParser->overflowRemaining());
    emptyTextOverflow();
  }
  if (captured.block)
  {
    contentParser->finishBlock(drawingPage(), captured.flow.align);
    contentParser->addSpace(captured.flow.marginBottom);
  }
}

bool HtmlParser::VisitEnter(const xml::XMLElement &element, const xml::XMLAttribute *firstAttribute)
{
    ProfileSpan span(PROFILE_VISIT);
  if(finishingParagraph && !contentParser->holdingLines()) doneParsing = true;
  if(doneParsing || givingWay()) return false;
  const char *tag_name = element.Name();
  if (tocAnchors && !measuring)
    if (const char *id = element.Attribute("id"))
    {
      int entry = tocAnchors->find(id);
      if (entry >= 0) tocPending.push_back(entry);
    }

  if (floatCapture)
  {
    // Inside a float being gathered: its elements style its text, and an image is noted.
    bool block;
    Style style = elementStyle(element, block);
    if (style.display == DISPLAY_NONE) return false;
    if (matches(tag_name, IMAGE_TAGS))
    {
      const char *src = element.Attribute("src");
      // A page without a book (Book settings' example) has no pictures to find.
      std::string path = src && epub ? resolve_relative_path(base_path, attributePath(src), epub->get_base_path()) : "";
      if (!path.empty())
      {
        floatCapture->images++;
        floatCapture->image = path;
        floatCapture->imageStyle = style;
      }
      return true;
    }
    // A line break, or a block in it (a pull quote's paragraphs), begins a new line if it is
    // set in the lines after all.
    if ((matches(tag_name, EMPTY_LINE_TAGS) || block) && !floatCapture->text.empty() && floatCapture->text.back() != '\n')
      floatCapture->text.push_back('\n');
    styleHierarchy.push_back(style);
    openElements.push_back({&element, false, false, false, false, ResumeState()});
    return true;
  }

  //Walk through the list of tags and see what matches
  if (matches(tag_name, IMAGE_TAGS))
  {
    if (previewElement >= 0 && !previewStarted) return true; // before the preview's page
    if (styleHierarchy.empty()) return true;
    const char *src = element.Attribute("src");
    if (src)
    {
      std::string srcStr = attributePath(src);
      if ( (srcStr.size() >= 4 && srcStr.compare(srcStr.size() - 4, 4, ".png") == 0) || (srcStr.size() >= 4 && srcStr.compare(srcStr.size() - 4, 4, ".jpg") == 0) || (srcStr.size() >= 5 && srcStr.compare(srcStr.size() - 5, 5, ".jpeg") == 0)){
        //src is an image
       
        ESP_LOGD(TAG, "image found found: %s", src);

        std::string imagePath = resolve_relative_path(
        this->base_path,                 // full path of current HTML
        srcStr,             // src
        this->epub->get_base_path()      // EPUB root path
        );
        if (imagePath.empty()) return true; // on the web, outside the book

        bool block;
        Style style = elementStyle(element, block);
        if (style.floatSide != FLOAT_NONE) style = elementStyle(element, block, true);
        if (style.display == DISPLAY_NONE) return true;
        layoutImage(imagePath, style);
      }

    }
    else
    {
      ESP_LOGI(TAG, "Could not find src attribute");
    }
  }
  else if (matches(tag_name, COVER_TAGS))
  {
    if (previewElement >= 0 && !previewStarted) return true; // before the preview's page
    if (styleHierarchy.empty()) return true;
    const char *src = element.Attribute("xlink:href");
    if (src)
    {
      std::string srcStr = attributePath(src);

      if ( (srcStr.size() >= 4 && srcStr.compare(srcStr.size() - 4, 4, ".jpg") == 0) || (srcStr.size() >= 5 && srcStr.compare(srcStr.size() - 5, 5, ".jpeg") == 0)) {
      // src ends with ".jpg"
        ESP_LOGD(TAG, "image found found: %s", src);
        std::string imagePath = resolve_relative_path(
        this->base_path,                 // full path of current HTML
        srcStr,             // src
        this->epub->get_base_path()      // EPUB root path
        );
        if (imagePath.empty()) return true; // on the web, outside the book
        Image image = Image(imagePath,epub->get_path());
        image.zip = this->zip;
        image.cover = true;
        bool drawPage = drawingPage();
        if(drawPage) imagePresentOnPage=true;

        bool block;
        this->styleHierarchy.push_back(elementStyle(element, block));
        this->styleHierarchy.back().width = EPD_HEIGHT; //'image' tags are only used on covers, and should cover the full page
        this->styleHierarchy.back().height = EPD_WIDTH;
        this->styleHierarchy.back().widthSet = true;
        this->styleHierarchy.back().heightSet = true;

        contentParser->parseImage(image,styleHierarchy.back(),drawPage);
        this->styleHierarchy.pop_back();
      }

    }
    else
    {
      ESP_LOGI(TAG, "Could not find src attribute");
    }
  }
  else if (strcasecmp(tag_name, "style") == 0) // a style sheet in the chapter
  {
    if (!styleHierarchy.empty()) noResumes = true;
    // Not held (parsedWhole): its text read again from the card, in the pieces the reading
    // gives it, as often as the sheet asks for it.
    if (!(!element.FirstChild() && measuresAgain(element) &&
          chapterSheet.readStyleAt(element, [&] { return epub->openChapterAt(base_path, (size_t)(element.StartOffset() + offsetShift)); })))
      chapterSheet.readStyle(element);
    registerFontFaces();
    return false;
  }
  else if (matches(tag_name, SKIP_TAGS))
  {
    return false;
  }
  else if (matches(tag_name, BODY_TAGS))
  {
    // The reader sets the page's margins, so the body's are not used. Its direction is
    // its dir, else the html element's.
    this->styleHierarchy.emplace_back();
    for (const xml::XMLNode *node = &element; node && node->ToElement(); node = node->Parent())
      if (const char *dir = node->ToElement()->Attribute("dir"))
      {
        this->styleHierarchy.back().direction = htmlDirection(dir, DIRECTION_LTR);
        break;
      }
    {
      const StyleMap &declarations = declarationsOf(element);
      this->styleHierarchy.back().apply(declarations, false);
    }
    this->styleHierarchy.back().paragraphDirection = this->styleHierarchy.back().direction;
    this->styleHierarchy.back().bodyClass = this->styleHierarchy.back().fontClass;
    // The chapter's language, for hyphenation: the body's, else the html element's, else the
    // book's (Style::bookLanguage). Without, a chapter marked as another language than its
    // book's was hyphenated by the book's patterns, and Book settings' Example Page, which
    // has no book, by those of whatever book was open last.
    for (const xml::XMLNode *node = &element; node && node->ToElement(); node = node->Parent())
    {
      const xml::XMLElement *e = node->ToElement();
      const char *lang = e->Attribute("xml:lang");
      if (!lang) lang = e->Attribute("lang");
      if (lang && *lang)
      {
        this->styleHierarchy.back().language = Hyphenator::languageId(lang);
        break;
      }
    }
    // The status line is set in the face the body text is set in.
    if (renderer)
    {
      const Style &body = this->styleHierarchy.back();
      renderer->fontHandler.statusFamily = renderer->fontHandler.runFamily(body.fontClass, body.namedFamily, body.bodyClass,
                                                                         Device::getInstance().renderSettings.fontUsage);
    }
    this->styleHierarchy.back().height = EPD_WIDTH;
    this->styleHierarchy.back().width = EPD_HEIGHT;
  }
  else if (matches(tag_name, EMPTY_LINE_TAGS))
  {
    if (styleHierarchy.empty()) return true;
    bool block;
    if (elementStyle(element, block).display == DISPLAY_NONE) return true; // a break the book hides
    bool drawPage = drawingPage();
    int align = styleHierarchy.back().align;
    this->contentParser->finishLine(drawPage, align == JUSTIFIED ? LEFT_ALIGN : align);
    // A forced break ends a bidirectional paragraph, as one of class B does.
    this->contentParser->endBidiParagraph(false);
    isNewLine = true;
    afterBreak = true;
  }
  else if (strcasecmp(tag_name, "wbr") == 0)
  {
    // A line may break here, as at a zero width space.
    if (!styleHierarchy.empty()) contentParser->breakOpportunity = true;
  }
  else if (strcasecmp(tag_name, "hr") == 0)
  {
    if (styleHierarchy.empty() || (previewElement >= 0 && !previewStarted)) return true;
    bool block;
    Style style = elementStyle(element, block);
    if (style.display == DISPLAY_NONE) return true;
    contentParser->addSpace(style.marginTop);
    if (!contentParser->parseRule(style, drawingPage()))
    {
      contentParser->finishPage();
      nextPage(-1);
      contentParser->parseRule(style, drawingPage());
    }
    contentParser->addSpace(style.marginBottom);
    isNewLine = true;
  }
  else if (matches(tag_name, LINK_TAGS))
  {
    if (!styleHierarchy.empty()) noResumes = true;
    if (epub && chapterSheet.readLink(element)) registerFontFaces();
  }
  else if (!styleHierarchy.empty())
  {
    // Any other element in the body is styled by the style sheet, and laid out as a block
    // or as text in its parent's lines.
    ResumeState resumeState = resumeStateHere(element);
    bool block;
    Style style = elementStyle(element, block);
    const char* hiddenAttr = element.Attribute("hidden");
    bool hidden = style.display == DISPLAY_NONE || (hiddenAttr && (strcmp(hiddenAttr, "true") == 0 || strcmp(hiddenAttr, "hidden") == 0 || !*hiddenAttr));
    bool list = matches(tag_name, LIST_TAGS);
    bool table = block && strcasecmp(tag_name, "table") == 0;
    if (&element == boxFloatElement)
    {
      // Laid out in its float's box: a block there, its own margins within the box.
      style = elementStyle(element, block, true);
      block = true;
      style.display = DISPLAY_BLOCK;
      style.floatSide = FLOAT_NONE;
      style.left = boxLeft + style.ownLeft;
      style.right = boxRight + style.ownRight;
      style.contextLeft = style.left;
      style.contextRight = style.right;
      style.breakBefore = false;
      style.keepTogether = false;
    }
    else if (!hidden && block && sideFloat(style.floatSide) && !list && !table && !style.initialLetter &&
             !floatCapture && layoutBoxFloat(element, style))
      return false;
    else if (!hidden && style.display == DISPLAY_INLINE_BLOCK && style.floatSide == FLOAT_NONE && !floatCapture &&
             !matches(tag_name, IMAGE_TAGS))
    {
      if (layoutInlineBlock(element)) return false;
      // Too tall for a page: set as a block.
      if (inlineBlockAsBlock)
      {
        style = *inlineBlockAsBlock;
        inlineBlockAsBlock.clear();
        block = true;
        if (!blockifiedInlineBlock) blockifiedInlineBlock = &element;
      }
    }
    // Too tall to float, it is a block in the flow.
    if (floatTooTall)
    {
      floatTooTall = false;
      style.floatSide = FLOAT_NONE;
    }
    // A block kept together is measured first, and its picture shrunk or a page begun for it;
    // unless its parse let go of it as too large to hold (xml::XMLElement::Released), when it
    // is laid out as it streams, breaking where it must.
    if (!hidden && block && style.keepTogether && style.floatSide == FLOAT_NONE && !measuring && !element.Released() &&
        !style.breakBefore && !breakPending && !(previewElement >= 0 && !previewStarted))
    {
      fitFigure(element);
      if (doneParsing) return false;
    }
    if (!hidden && style.floatSide != FLOAT_NONE && !list && !table)
    {
      // A floated element, such as a drop cap or a figure, is gathered whole and set when it
      // ends: an image in it floats as the image, a few letters float as a box of text.
      firstLetterBlock = nullptr; // a float of its own begins it
      FloatCapture &capture = floatCapture.fresh();
      capture.element = &element;
      capture.block = block;
      capture.flow = style;
      capture.around = styleHierarchy.back();
      bool asBlock;
      capture.style = elementStyle(element, asBlock, true);
      block = false;
      if (!capture.block) precedingWhiteSpace = element.hasPrecedingWhitespace;
      styleHierarchy.push_back(style);
      openElements.push_back({&element, false, false, false, false, ResumeState()});
      return true;
    }
    if (!hidden)
    {
      if (block && style.clear != CLEAR_NONE && !(previewElement >= 0 && !previewStarted))
      {
        contentParser->finishBlock(drawingPage(), styleHierarchy.back().align);
        contentParser->addSpace(style.marginTop);
        contentParser->clearFloats(style.clear);
      }
      bool drawPage = drawingPage();
      if (block && (style.breakBefore || breakPending))
      {
        breakPage();
        if (style.breakBefore) placeOnSide(style.breakSide);
        // A block kept together that begins a page (a chapter's heading, picture and all) is
        // fitted there, on its fresh page, once the break is taken.
        if (!hidden && style.keepTogether && style.floatSide == FLOAT_NONE && !measuring && !element.Released() &&
            !(previewElement >= 0 && !previewStarted))
        {
          fitFigure(element);
          if (doneParsing) return false;
        }
        drawPage = drawingPage();
      }
      if (block)
      {
        // The block before is finished first: drawing its last line may make a box owed
        // (BoxSource), which records the first letter waiting where it is, and this block's
        // is not that one.
        contentParser->finishBlock(drawPage, styleHierarchy.back().align);
        const StyleMap &letter = firstLetterOf(element);
        if (!letter.empty())
        {
          firstLetterBlock = &element;
          Style &letterStyle = firstLetterStyle.make();
          letterStyle = Style(&style);
          bool floats = false;
          auto found = letter.find("float");
          if (found != letter.end()) floats = trim(found->second) == "left" || trim(found->second) == "right";
          letterStyle.apply(letter, floats);
        }
        if (!style.paragraph || !ContentParser::readerSpacesParagraphs()) contentParser->addSpace(style.marginTop);
        isNewLine = true;
        afterBreak = false;
        if (style.whiteSpace != WHITE_SPACE_NORMAL) preStart = true;
      }
      else precedingWhiteSpace = element.hasPrecedingWhitespace;
      // Set a row's cells at their columns, or an em space apart.
      if (!block && (strcasecmp(tag_name, "td") == 0 || strcasecmp(tag_name, "th") == 0) &&
          element.ElementIndex() > 0 && !(previewElement >= 0 && !previewStarted))
      {
        // Its column, counted by the reader among all its row's cells, kept or let go: walked
        // back through the kept ones, the tenth cell on had the ninth's column.
        int column = (int)element.ElementIndex();
        if (!tableColumns.empty() && column < (int)tableColumns.back().start.size())
        {
          // The cell's text set in its column by its own text-align.
          const TableColumns &columns = tableColumns.back();
          int x = columns.start[column];
          if (style.align == RIGHT_ALIGN || style.align == CENTERED)
          {
            int room = columns.width[column] - cellWidth(element, style);
            if (room > 0) x += style.align == RIGHT_ALIGN ? room : room / 2;
          }
          // A cell whose column the line has passed (a long title before its page number)
          // begins a new line of the row, there, as print sets a list's wrapped entries.
          if (!contentParser->lineEmpty() && contentParser->lineBufferWidth > x - style.pixels / 4)
          {
            int align = styleHierarchy.back().align;
            contentParser->finishLine(drawingPage(), align == JUSTIFIED ? LEFT_ALIGN : align);
            contentParser->tabTo(x, style, true);
          }
          else contentParser->tabTo(x, style);
        }
        else {
          contentParser->parseTextBlock(emSpace, false, style, drawPage);
        }
        precedingWhiteSpace = false;
      }
      if (table) tableColumns.push_back(measureColumns(element, style));
      if (list)
      {
        const char *start = element.Attribute("start");
        listCounters.push_back(start ? atoi(start) - 1 : 0);
      }
      // Items are counted even before a preview's page, so its numbers continue the list.
      if (strcasecmp(tag_name, "li") == 0)
      {
        int number = listCounters.empty() ? 1 : ++listCounters.back();
        if (const char *value = element.Attribute("value")) number = atoi(value);
        std::vector<int> marker = listMarker(style.listStyle, number);
        if (!marker.empty() && !(previewElement >= 0 && !previewStarted)) contentParser->parseMarker(marker, style, drawingPage());
      }
    }
    styleHierarchy.push_back(style);
    openElements.push_back({&element, block && !hidden, matches(tag_name, HEADER_TAGS), list && !hidden, table && !hidden,
                            block && !hidden && !table ? resumeState : ResumeState()});
    if (hidden) return false;
  }

  return true;
}
/// Visit a text node.
bool HtmlParser::Visit(const xml::XMLText &text)
{
    ProfileSpan span(PROFILE_VISIT);
  
  if(finishingParagraph && !contentParser->holdingLines()) doneParsing = true;
  if(doneParsing || givingWay()) return false;
  if(styleHierarchy.empty()) return true; // outside the body
  // The text is copied into a buffer kept between nodes, so it is rarely allocated.
  std::string &textValue = this->textValue;
  textValue.clear();
  // A space joins this text to what came before, unless it begins a line. A preview's first
  // text node takes it as its page's start recorded it, as skipping the text before keeps no
  // account of the white space.
  nodeLeadingSpace = this->precedingWhiteSpace && !this->isNewLine;
  if(previewElement >= 0 && !previewStarted && previewLeadingSpace >= 0 && textNodeIndex + 1 == previewElement)
    nodeLeadingSpace = previewLeadingSpace;
  this->precedingWhiteSpace = false;
  if(nodeLeadingSpace) textValue += ' ';
  textValue += text.Value();

  // How far the parser has read says how far through the chapter layout has got.
  if(!progressTitle.empty() && !measuring)
  {
    long at = text.GetDocument()->BytesRead();
    if(at >= 0 && at < htmlLength)
      Device::getInstance().notificationHandler->bookProgress(progressTitle, progressFrom + (int)((long long)progressSpan * at / htmlLength));
  }

  if(this->indexingMode && !measuring)
  {
    for(Book::BookMark &bookMark : this->bookMarks)
    {
      if(bookMark.chapterIndex==this->currentChapterIndex && bookMark.elementIndex==this->currentElementIndex) 
      {
        bookMark.pageIndex=currentPage + currentChapterStartPageIndex;
        if(bookMark.pageIndex%2) bookMark.pageIndex-=1;
      }

    }
    if(stopAtElement >= 0 && currentElementIndex == stopAtElement) reachedStop = doneParsing = true;

  }
  if(this->currentPage<this->targetPage || this->indexingMode) currentElementIndex++;

  // A long text node (a whole book in one <pre>, say) is laid out in pieces, each as a
  // text node of its own, so decoding it and carrying its rest from page to page stay
  // small. Pieces end after white space, where it gives way to text, so decoding each
  // alone collapses white space as decoding them together would.
  const size_t PIECE = 2048;
  size_t start = 0;
  while(start < textValue.size())
  {
    size_t end = textValue.size();
    if(end - start > 2 * PIECE)
    {
      end = start + PIECE;
      while(end < textValue.size() && !(isspace((unsigned char)textValue[end - 1]) && !isspace((unsigned char)textValue[end]))) end++;
    }
    if(!visitText(std::string_view(textValue).substr(start, end - start))) return false;
    start = end;
  }
  return !doneParsing;
}

bool HtmlParser::visitText(std::string_view textValue)
{
  const Style &style = styleHierarchy.back();
  bool keepSpaces = style.whiteSpace == WHITE_SPACE_PRE;
  bool keepNewlines = style.whiteSpace != WHITE_SPACE_NORMAL;
  // Skipping to a page, the pages' starts passed on the way are places reading may resume.
  if(resumes && knownStarts && previewElement >= 0 && !previewStarted)
  {
    int next = textNodeIndex + 1;
    // Each start read once, as reading on through the chapter passes it (kept on the card
    // without PSRAM, read through the stash).
    auto known = [&](size_t page) { return knownStarts->at(knownChapter, (int)page); };
    Book::PageStart passing;
    if(knownAt < (size_t)knownCount) passing = known(knownAt);
    while(knownAt < (size_t)knownCount && passing.element < next)
      if(++knownAt < (size_t)knownCount) passing = known(knownAt);
    auto covered = [&](int page) {
      if(!resumes->empty() && page - resumes->back().page < resumeGap) return true;
      if(resumesHave)
        for(const Book::Resume &r : *resumesHave)
          if(r.page <= page && page - r.page < resumeGap) return true;
      return false;
    };
    while(knownAt < (size_t)knownCount && passing.element == next)
    {
      if(passing.usable && knownAt > 0 && !covered((int)knownAt)) recordResume((int)knownAt);
      if(++knownAt < (size_t)knownCount) passing = known(knownAt);
    }
  }
  // A whole text node before a preview's page is skipped without decoding it, as all it
  // sets is whether it is white space alone; a spread late in a chapter decoded all the
  // chapter's text before it, a tenth of drawing it. Not preformatted text (its columns
  // count), nor text with references, which may stand for anything.
  if(previewElement >= 0 && !previewStarted && !floatCapture && !keepNewlines &&
     (encoding == UTF8 || encoding == ISO8859_1) && textNodeIndex + 1 < previewElement &&
     (previewParagraph < 0 || textNodeIndex + 1 < previewParagraph) &&
     textValue.find('&') == std::string_view::npos)
  {
    skippedTextStats.hit();
    preStart = false;
    textNodeIndex++;
    textNodeLength = 0;   // read only by a page's start, which none before the preview's records
    bool blank = std::all_of(textValue.begin(), textValue.end(), [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; });
    if(contentParser->lineEmpty() && blank) return true;
    if(breakPending) breakPage();
    if(!tocPending.empty() && !measuring) placeTocEntries();
    firstLetterBlock = nullptr;
    if(this->isNewLine) contentParser->afterHeading = false;
    this->isNewLine = false;
    this->afterBreak = false;
    return true;
  }
  if(previewElement >= 0 && !previewStarted) skippedTextStats.miss();
  std::vector<int> &intArray = decoded;
  intArray.clear();
  // The code points, then their references decoded in place: one array of them, not two.
  if(encoding==UTF8) utf8ToCodePoints(textValue, intArray);
  else if(encoding==ISO8859_1) ISO8859_1ToCodePoints(textValue, intArray);
  if(encoding==UTF8 || encoding==ISO8859_1) decodeHtmlEntities(intArray, intArray, keepSpaces, keepNewlines);
  if(keepNewlines)
  {
    // A line break just after <pre> is not part of its text.
    if(preStart && !intArray.empty() && intArray[0] == '\n') intArray.erase(intArray.begin());
    // Tabs reach the next multiple of eight columns.
    std::vector<int> &expanded = this->expanded;
    expanded.clear();
    expanded.reserve(intArray.size());
    for(int c : intArray)
    {
      if(c == '\t')
      {
        do expanded.push_back(' '); while(++preColumn % 8);
        continue;
      }
      preColumn = c == '\n' ? 0 : preColumn + 1;
      expanded.push_back(c);
    }
    intArray.swap(expanded);
  }
  preStart = false;
  textNodeIndex++;
  textNodeLength = intArray.size();
  if(floatCapture)
  {
    if(floatCapture->firstTextNode < 0) floatCapture->firstTextNode = textNodeIndex;
    if(previewElement >= 0 && !previewStarted && textNodeIndex >= previewElement)
    {
      // The preview's page begins with this float.
      previewStarted = true;
      if(!previewFirstLetter) firstLetterBlock = nullptr;
      currentPage = previewPage >= 0 ? previewPage : targetPage;
      contentParser->finishPage();
      contentParser->linePage = currentPage;
      contentParser->setBidiState(previewBidi);
    }
    floatCapture->text.insert(floatCapture->text.end(), intArray.begin(), intArray.end());
    return true;
  }
  // The text joins its bidirectional paragraph's, laid out or not. Past the pages wanted,
  // reading on to the end of a paragraph whose lines wait for it, the text is only
  // gathered: its layout would draw nothing, and in a long paragraph (a sura of the Quran,
  // a dictionary's article) laying it out took most of a page turn.
  bool skipped = previewElement >= 0 && !previewStarted && textNodeIndex < previewElement;
  int base = contentParser->collectText(textNodeIndex, intArray, skipped || finishingParagraph);
  if(finishingParagraph) return true;
  // White space between blocks sets nothing.
  if(!keepSpaces && contentParser->lineEmpty() && std::all_of(intArray.begin(), intArray.end(), [](int c) { return c == ' '; }))
    return true;

  if(breakPending) breakPage();
  if(!tocPending.empty() && !measuring) placeTocEntries();
  // A line after <br> is not a paragraph's first line, so it is not indented.
  bool newLine = this->isNewLine && !afterBreak;
  if(previewElement >= 0 && !previewStarted)
  {
    if(textNodeIndex < previewElement) // skipped, setting line state as layout would
    {
      firstLetterBlock = nullptr;
      if(this->isNewLine) contentParser->afterHeading = false;
      this->isNewLine = false;
      this->afterBreak = false;
      return true;
    }
    // The preview's page begins here, empty, partway into this text if it continues a line.
    previewStarted = true;
    if(!previewFirstLetter) firstLetterBlock = nullptr;
    currentPage = previewPage >= 0 ? previewPage : targetPage;
    contentParser->finishPage();
    contentParser->linePage = currentPage;
    contentParser->forcedBreak = previewForcedBreak;
    contentParser->setBidiState(previewBidi);
    int offset = std::min<int>(previewOffset, intArray.size());
    intArray.erase(intArray.begin(), intArray.begin() + offset);
    base += offset;
    if(offset > 0) { newLine = false; firstLetterBlock = nullptr; }
  }

  bool drawPage = drawingPage();
  int from = 0; // past a first letter, laid out on its own
  if(firstLetterBlock && std::any_of(intArray.begin(), intArray.end(), [](int c) { return c != ' ' && c != '\n'; }))
  {
    layoutFirstLetter(intArray, newLine, drawPage, base, from);
    newLine = false;
    if(contentParser->overflowing())
    {
      // The page ended at the letter; the rest of the text follows it on the next, as the
      // overflow runs on from the letter to the text's end.
      this->isNewLine = false;
      this->afterBreak = false;
      nextPage(contentParser->overflowRemaining());
      this->emptyTextOverflow();
      return !doneParsing;
    }
    drawPage = drawingPage();
  }
  this->contentParser->parseTextBlock(intArray,newLine,styleHierarchy.back(),drawPage,base,from);

  this->isNewLine = false;
  this->afterBreak = false;
  if(contentParser->overflowing())
  {
    nextPage(contentParser->overflowRemaining());
    this->emptyTextOverflow();
  }
  if(doneParsing) return false;
  return true;
}

// A letter, or a digit, as CSS takes them for ::first-letter; anything else before it but a
// space (an opening quotation mark, say) goes with it.
static bool firstLetterCharacter(int c)
{
  return c > ' ' && !(c >= 0x2000 && c <= 0x200F) && c != 0x00A0;
}

void HtmlParser::layoutFirstLetter(const std::vector<int> &text, bool newLine, bool draw, int base, int &from)
{
  firstLetterBlock = nullptr;
  size_t start = 0;
  while (start < text.size() && (text[start] == ' ' || text[start] == '\n')) start++;
  size_t end = start;
  while (end < text.size() && firstLetterCharacter(text[end]) && !iswalnum(text[end])) end++;
  if (end < text.size() && firstLetterCharacter(text[end])) end++;
  if (end == start) return;
  // The text goes on after the letter; what is before it, white space, is passed over.
  from = end;
  if (firstLetterStyle->floatSide != FLOAT_NONE)
  {
    // A drop cap. Should the page have no room left for it, it is set in the line.
    std::vector<int> letter(text.begin() + start, text.begin() + end);
    if (contentParser->parseFloatText(letter, *firstLetterStyle, draw, styleHierarchy.empty() ? nullptr : &styleHierarchy.back()) == ContentParser::FLOAT_PLACED) return;
  }
  // Laid out in the text's own array, so a page ending in the letter leaves an overflow that
  // runs on from there to the text's end.
  contentParser->parseTextBlock(text, newLine, *firstLetterStyle, draw, base, start, end);
}

void HtmlParser::emptyTextOverflow()
{
  // The text past a page's end is laid out from where it is in its own array, page after
  // page, rather than copied: a copy asked for up to 4 KB at every page's end, which the X3
  // often lacked (A Dangerous Place lost seven chapters' ends so).
  while(contentParser->overflowing())
  {
    bool drawPage = drawingPage();
    const std::vector<int> &text = *contentParser->overflowText;
    int from = contentParser->overflowFrom, base = contentParser->overflowBase;
    contentParser->clearOverflow();
    this->contentParser->parseTextBlock(text,false,styleHierarchy.back(),drawPage,base,from);
    if(contentParser->overflowing()) nextPage(contentParser->overflowRemaining());
  }
}


bool HtmlParser::VisitExit(const xml::XMLElement &element)
{
    ProfileSpan span(PROFILE_VISIT);
  if(blockifiedInlineBlock == &element) blockifiedInlineBlock = nullptr;
  if(figure == &element)
  {
    figure = nullptr;
    contentParser->imageHeightLimit = 0;
  }
  if(finishingParagraph && !contentParser->holdingLines()) doneParsing = true;
  if(doneParsing) return false;
  if(floatCapture && floatCapture->element == &element) layoutFloat();
  if(firstLetterBlock == &element) firstLetterBlock = nullptr;
  if(doneParsing) return false;
  if(!openElements.empty() && openElements.back().element == &element)
  {
    OpenElement open = openElements.back();
    openElements.pop_back();
    const Style &style = styleHierarchy.back();
    if(open.block)
    {
      bool drawPage = drawingPage();
      this->contentParser->finishBlock(drawPage, style.align);
      if(style.paragraph && ContentParser::readerSpacesParagraphs()) this->contentParser->finishParagraph();
      else this->contentParser->addSpace(style.marginBottom);
      if(open.heading) this->contentParser->afterHeading = true;
      if(style.breakAfter) breakPending = true;
      isNewLine = true;
    }
    if(open.list && !listCounters.empty()) listCounters.pop_back();
    if(open.table && !tableColumns.empty()) tableColumns.pop_back();
    styleHierarchy.pop_back();
  }
  else if(matches(element.Name(), BODY_TAGS)) // end of chapter
  {
    bool drawPage = drawingPage();
    this->contentParser->finishBlock(drawPage);
    // Page floats still waiting end the chapter, on a page of their own.
    for(int attempts = 0; attempts < 4 && !contentParser->pageFloats.empty() && !doneParsing; attempts++)
    {
      // Two pages give each float a page of its side.
      contentParser->finishPage(drawPage);
      nextPage(-1);
      drawPage = drawingPage();
    }
    this->contentParser->finishPage(drawPage);

    //in both these cases, no page is rendered:
    if(this->indexingMode) this->pageReturn = this->currentPage; //return the pagecount if we're indexing
    if(this->targetPage > this->currentPage)
    {
      this->pageReturn = -1; //return -1 if a page past this chapter is requested
    }

  }
  return true;
}

// Tables are measured from all their rows before they are laid out, style elements read
// from their text, and blocks kept together measured before they are laid out (fitFigure),
// so these are parsed whole before they are visited, where they cannot be read again.
static HtmlParser *parsing = nullptr;
static bool parsedWhole(const xml::XMLElement &element)
{
  // Without PSRAM a table is read twice from the card instead: once for its columns, once to
  // lay it out (HtmlParser::streamedWidths).
  if (strcasecmp(element.Name(), "table") == 0) return !(parsing && parsing->measuresAgain(element));
  // A style element's text, likewise read again where it can be (ChapterSheet::readStyleText).
  if (strcasecmp(element.Name(), "style") == 0) return !(parsing && parsing->measuresAgain(element));
  return parsing && parsing->keptTogether(element);
}

bool HtmlParser::measuresAgain(const xml::XMLElement &element) const
{
  // Not one the resuming text reopens (an earlier sibling kept as an empty element), which is
  // not where its start tag is in the chapter.
  if (resuming && !resumed) return false;
  return !BOARD_PSRAM && epub && source && element.GetDocument() && element.GetDocument()->CanReadAgain() &&
         element.StartOffset() >= 0;
}

// The widest text of each column of a table being read now, measured by reading it again from
// its start tag, as measureColumns measures one read whole: its rows the table's <tr>s and those
// of the groups in it, each cell's text in its own style beneath the table's and its row's.
// Visit an element being read now, not held whole, as Accept would visit it whole: entered,
// its descendants read again from the card (XMLDocument::ReadAgain), and exited.
bool HtmlParser::readAgain(const xml::XMLElement &element, xml::XMLVisitor &visitor)
{
  std::unique_ptr<ByteSource> text = epub->openChapterAt(base_path, (size_t)(element.StartOffset() + offsetShift));
  if (!text) return false;
  struct Read {
    static long more(void *context, char *buffer, size_t size)
    {
      return (long)static_cast<ByteSource *>(context)->read(reinterpret_cast<uint8_t *>(buffer), size);
    }
  };
  xml::XMLDocument *doc = const_cast<xml::XMLDocument *>(element.GetDocument());
  xml::XMLError result = doc->ReadAgain(const_cast<xml::XMLElement &>(element), Read::more, text.get(), &visitor);
  if (result != xml::XML_SUCCESS) ESP_LOGW(TAG, "<%s> at %lld could not be read again", element.Name(), element.StartOffset());
  return result == xml::XML_SUCCESS;
}

bool HtmlParser::streamedWidths(const xml::XMLElement &table, const Style &style, std::vector<int> &widths)
{
  class Measure : public xml::XMLVisitor {
  public:
    Measure(HtmlParser &parser, std::vector<int> &widths) : parser(parser), widths(widths) {}
    bool VisitEnter(const xml::XMLElement &element, const xml::XMLAttribute *) override
    {
      Kind parent = frames.empty() ? TABLE : frames.back().kind;
      Frame frame;
      bool block;
      if (parent == TABLE || parent == GROUP) {
        if (strcasecmp(element.Name(), "tr") == 0) frame.kind = ROW;
        else if (parent == TABLE) frame.kind = GROUP;   // a <tbody>, its style not among the rows'
        else frame.kind = SKIPPED;
        if (frame.kind == ROW) {
          frame.style = parser.elementStyle(element, block);
          parser.styleHierarchy.push_back(frame.style);
          column = 0;
        }
      } else if (parent == ROW) {
        frame.kind = CELL;
        frame.style = parser.elementStyle(element, block);
        parser.styleHierarchy.push_back(frame.style);
        cell = 0;
      } else if (parent == CELL || parent == INNER) {
        frame.kind = INNER;
        frame.style = parser.elementStyle(element, block);
        parser.styleHierarchy.push_back(frame.style);
      } else frame.kind = SKIPPED;
      frames.push_back(frame);
      return frame.kind != SKIPPED;
    }
    bool VisitExit(const xml::XMLElement &) override
    {
      Frame frame = frames.back();
      frames.pop_back();
      if (frame.kind == ROW || frame.kind == CELL || frame.kind == INNER) parser.styleHierarchy.pop_back();
      if (frame.kind == CELL) {
        if (column >= widths.size()) widths.push_back(0);
        widths[column] = std::max(widths[column], cell + 1);
        column++;
      }
      return true;
    }
    bool Visit(const xml::XMLText &node) override
    {
      if (frames.empty() || (frames.back().kind != CELL && frames.back().kind != INNER)) return true;
      const Style &style = frames.back().style;
      FontHandler::TextStyle text;
      text.pixels = style.pixels;
      text.bold = style.bold;
      text.italic = style.italic;
      text.family = parser.renderer->fontHandler.runFamily(style.fontClass, style.namedFamily, style.bodyClass,
                                                           Device::getInstance().renderSettings.fontUsage);
      for (int c : parser.decodedText(node.Value()))
        cell += parser.renderer->fontHandler.textWidth(c == 0x00A0 ? ' ' : c, text);
      return true;
    }
  private:
    enum Kind { TABLE, GROUP, ROW, CELL, INNER, SKIPPED };
    struct Frame {
      Kind kind = SKIPPED;
      Style style;
    };
    HtmlParser &parser;
    std::vector<int> &widths;
    std::vector<Frame> frames;
    size_t column = 0;
    int cell = 0;
  } measure(*this, widths);
  styleHierarchy.push_back(style);
  size_t depth = styleHierarchy.size();
  auto unwindStyles = Memory::onUnwind([&] { styleHierarchy.resize(depth - 1); });
  bool read = readAgain(table, measure);
  styleHierarchy.resize(depth - 1);
  return read;
}

bool HtmlParser::keptTogether(const xml::XMLElement &element)
{
  startStyle.element = nullptr;
  if (styleHierarchy.empty() || floatCapture) return false;
  bool block;
  Style style = elementStyle(element, block);
  startStyle.element = &element;
  startStyle.depth = styleHierarchy.size();
  startStyle.style.make() = style;
  startStyle.block = block;
  if (style.display == DISPLAY_NONE) return false;
  // An inline block is laid out as a block of its own, so its whole content is needed: held,
  // or where it can be, read again from the card as it is measured and drawn (visitWhole).
  if (style.display == DISPLAY_INLINE_BLOCK && !matches(element.Name(), IMAGE_TAGS) && style.floatSide == FLOAT_NONE)
    return !measuresAgain(element);
  if (!block) return false;
  // A floated block is laid out into a box of its own, so its whole content is needed, held
  // or read again likewise.
  if (sideFloat(style.floatSide) && !style.initialLetter && strcasecmp(element.Name(), "table") != 0 &&
      !matches(element.Name(), LIST_TAGS))
    return !measuresAgain(element);
  if (!style.keepTogether || style.floatSide != FLOAT_NONE) return false;
  // Measured by reading it again from the card instead (measureFigure), where that can be.
  if (measuresAgain(element)) return false;
  keptBlock = &element;
  return true;
}

bool HtmlParser::MayRelease(const xml::XMLElement &element)
{
  if (&element != keptBlock) return false;
  ESP_LOGI(TAG, "<%s> kept together is too large to hold: laid out as it streams", element.Name());
  return true;
}

// A floated element that is a picture and nothing else (with white space) floats as the
// picture; anything more is a box of text, set in its own lines.
static void countContent(const xml::XMLNode *node, int &pictures, bool &text)
{
  for (const xml::XMLNode *child = node->FirstChild(); child; child = child->NextSibling()) {
    if (const xml::XMLText *t = child->ToText()) {
      for (const char *c = t->Value(); c && *c; c++)
        if (!isspace((unsigned char)*c)) { text = true; break; }
    } else if (const xml::XMLElement *e = child->ToElement()) {
      if (strcasecmp(e->Name(), "img") == 0 || strcasecmp(e->Name(), "image") == 0) pictures++;
      else countContent(e, pictures, text);
    }
  }
}

void HtmlParser::countWhole(const xml::XMLElement &element, int &pictures, bool &text)
{
  if (element.FirstChild() || !measuresAgain(element)) {
    countContent(&element, pictures, text);
    return;
  }
  // Not held: its content read again from the card, counted as it passes.
  struct Count : xml::XMLVisitor {
    int &pictures;
    bool &text;
    Count(int &pictures, bool &text) : pictures(pictures), text(text) {}
    bool VisitEnter(const xml::XMLElement &e, const xml::XMLAttribute *) override
    {
      if (strcasecmp(e.Name(), "img") == 0 || strcasecmp(e.Name(), "image") == 0) {
        pictures++;
        return false;
      }
      return true;
    }
    bool Visit(const xml::XMLText &t) override
    {
      for (const char *c = t.Value(); c && *c && !text; c++)
        if (!isspace((unsigned char)*c)) text = true;
      return true;
    }
  } count(pictures, text);
  readAgain(element, count);
}

void HtmlParser::visitWhole(const xml::XMLElement &element)
{
  if (!element.FirstChild() && measuresAgain(element))
  {
    // Not held whole: its content read again from the card, between its entry and exit, as
    // Accept would visit it.
    if (VisitEnter(element, element.FirstAttribute()) && !doneParsing) readAgain(element, *this);
    VisitExit(element);
  }
  else element.Accept(this);
}

// The page's floats waiting are set aside while a box is measured or laid out, and put back
// however it ends: the layout's saves around the box copied them, those stored on the card
// made again, and the copies ran short, leaving the box out (floats-x10). Floats the box adds
// were dropped by the restores anyway, so the box sees no waiting floats and the page keeps
// its own; measured and drawn alike.
namespace {
struct FloatsAside {
  ContentParser *parser;
  ContentParser::FloatQueue waiting;
  explicit FloatsAside(ContentParser *parser) : parser(parser) { waiting.swap(parser->pageFloats); }
  ~FloatsAside() { parser->pageFloats.swap(waiting); }
};
}

bool HtmlParser::measureBox(const xml::XMLElement &element, const Style &style, int left, int contentWidth,
                            int &height, int &widest, int &words, int *baseline)
{
  // As drawBox lays the box out, so it is measured as it will be drawn.
  FloatsAside aside{contentParser};
  State before = save();
  bool wasMeasuring = measuring;
  measuring = true;
  // Measured as counting measures it, whether or not a preview has reached its start.
  int preview = previewElement;
  previewElement = -1;
  struct Preview {
    int &element, saved;
    ~Preview() { element = saved; }
  } keepPreview{previewElement, preview};
  int margin = contentParser->pageMargin();
  boxFloatElement = &element;
  boxLeft = left;
  boxRight = EPD_HEIGHT - 2 * margin - left - (contentWidth + style.ownLeft + style.ownRight);
  int top = contentParser->pageTop();
  contentParser->beginBox(top);
  int startPage = currentPage, startWords = contentParser->wordCount;
  visitWhole(element);
  contentParser->finishBlock(false, LEFT_ALIGN);
  bool fits = currentPage == startPage && !abandoned && !doneParsing;
  height = contentParser->boxBottom() - top;
  if (baseline) *baseline = contentParser->lastBaselineRow >= 0 ? contentParser->lastBaselineRow - top : height;
  widest = contentParser->widestLine - (left + style.ownLeft);
  words = contentParser->wordCount - startWords;
  boxFloatElement = nullptr;
  bool gaveWay = abandoned;
  measuring = wasMeasuring;
  restore(before);
  if (gaveWay) doneParsing = true;
  return fits && !gaveWay;
}

bool HtmlParser::layoutBoxFloat(const xml::XMLElement &element, const Style &style)
{
  int pictures = 0;
  bool text = false;
  countWhole(element, pictures, text);
  if (!text) return false; // a picture, or nothing: gathered as before
  // Without PSRAM, one that cannot be read again where it is drawn is set in the flow, as one
  // too tall is: one waiting for the next page was drawn ahead into a page-sized buffer.
  if (!BOARD_PSRAM && !readableAgain(element))
  {
    floatTooTall = true;
    return false;
  }
  int margin = contentParser->pageMargin();
  // A copy: measuring restores styleHierarchy, which would leave a reference into it dangling.
  const Style parent = styleHierarchy.back();
  int containerLeft = parent.left, containerRight = parent.right;
  int column = EPD_HEIGHT - 2 * margin - containerLeft - containerRight;
  int own = style.ownLeft + style.ownRight;
  // Its CSS width, else as narrow as its longest line, up to the column (shrink to fit).
  int contentWidth = style.widthSet ? std::min(style.width, column - own) : column - own;
  if (contentWidth < 4 * style.pixels) return false;
  int height, widest, words;
  // Not fitting a page (rather than the walk giving way), it is too tall to float.
  if (!measureBox(element, style, containerLeft, contentWidth, height, widest, words))
  {
    floatTooTall = !doneParsing;
    return false;
  }
  if (!style.widthSet && widest > 0 && widest < contentWidth)
  {
    contentWidth = widest;
    if (!measureBox(element, style, containerLeft, contentWidth, height, widest, words))
    {
      floatTooTall = !doneParsing;
      return false;
    }
  }
  // Measured before a preview's page too, so one set in the flow there is set so in both.
  if (previewElement >= 0 && !previewStarted) return true; // before the preview's page
  if (doneParsing) return true;
  int width = contentWidth + own;
  bool draw = drawingPage();
  contentParser->finishBlock(draw, parent.align);
  int x, y;
  bool right = style.floatSide == FLOAT_RIGHT;
  contentParser->wordCount += words;
  if (contentParser->earlierWaiting() ||
      !contentParser->placeBox(right, width, height, containerLeft, containerRight, x, y))
  {
    // No room left on this page, or a float before it waits for a later one: it waits for
    // the next page's top with the page floats, while the text goes on filling this one. Its elements may be gone by then, so for a
    // page that is drawn it is drawn now, ahead, where it will be.
    ContentParser::PageFloat later{"", "", nullptr, style};
    later.box = true;
    later.boxRight = right;
    later.boxWidth = width;
    later.boxHeight = height;
    later.containerLeft = containerLeft;
    later.containerRight = containerRight;
    if (pageDrawn(currentPage + 1) && !measuring && !(later.boxSource = boxSource(element, width)) && BOARD_PSRAM)
    {
      later.pixels = std::make_shared<std::vector<unsigned char>>(FRAME_BYTES, 0);
      later.pixelsX = right ? EPD_HEIGHT - margin - containerRight - width : margin + containerLeft;
      later.pixelsY = contentParser->pageTop();
      unsigned char *framebuffer = renderer->framebuffer;
      renderer->framebuffer = later.pixels->data();
      drawingAhead = true;
      drawBox(element, later.pixelsX, later.pixelsY, width);
      drawingAhead = false;
      renderer->framebuffer = framebuffer;
    }
    contentParser->pageFloats.push_back(later);
    return true;
  }
  if (draw && !measuring)
  {
    // Not held whole, it would be drawn by reading it again, a second parser under the
    // chapter's: it is owed instead, drawn where it is placed once the chapter's layout ends
    // (parse), as a box waiting for a later page is.
    std::shared_ptr<const BoxSource> again;
    if (!BOARD_PSRAM && !element.FirstChild() && measuresAgain(element) && (again = boxSource(element, width)))
      owedBoxes.push_back({again, x, y, renderer->framebuffer});
    else
      drawBox(element, x, y, width);
    imagePresentOnPage = imagePresentOnPage || pictures > 0;
  }
  contentParser->refitLine();
  return true;
}

// Lay out the floated block into its box at (x, y), drawing it, then go back to where the
// text was.
bool HtmlParser::drawBox(const xml::XMLElement &element, int x, int y, int width)
{
  int margin = contentParser->pageMargin();
  FloatsAside aside{contentParser};
  State before = save();
  imagePresentOnPage = false;
  boxFloatElement = &element;
  boxLeft = x - margin;
  boxRight = EPD_HEIGHT - margin - (x + width);
#if !BOARD_PSRAM
  // Its paragraphs' levels logged by a measuring of the box first, drawing nothing, as a
  // spread's are (EpubParser::renderChapterPages), so the drawing draws each line as it ends
  // rather than holding a paragraph's lines to its end. The box is held whole, so it is
  // walked twice.
  ContentParser::BidiLog log;
  {
    State measured = save();
    bool lines = measuringLines;
    measuringLines = true;
    contentParser->beginBox(y);
    contentParser->keepCharacters = false;
    contentParser->recordBidi = &log;
    visitWhole(element);
    contentParser->finishBlock(false, LEFT_ALIGN);
    contentParser->releaseHeldLines(true);
    contentParser->recordBidi = nullptr;
    measuringLines = lines;
    bool gaveWay = abandoned;
    restore(measured);
    if (gaveWay) {
      boxFloatElement = nullptr;
      restore(before);
      doneParsing = true;
      return false;
    }
  }
  contentParser->beginBox(y);
  contentParser->placeBidi = &log;
#else
  contentParser->beginBox(y);
#endif
  visitWhole(element);
  contentParser->finishBlock(true, LEFT_ALIGN);
  contentParser->releaseHeldLines(true);
#if !BOARD_PSRAM
  contentParser->placeBidi = nullptr;
#endif
  boxFloatElement = nullptr;
  bool gaveWay = abandoned, pictured = imagePresentOnPage;
  restore(before);
  if (gaveWay) doneParsing = true;
  return pictured;
}

// Whether a box can be read again from its chapter (boxSource), its body found: decided by the
// element alone, so every pass of a chapter decides it alike.
bool HtmlParser::readableAgain(const xml::XMLElement &element, const xml::XMLElement **bodyFound, std::string *reopen)
{
  if (BOARD_PSRAM || !epub || !source) return false;
  const xml::XMLDocument *doc = element.GetDocument();
  if (!doc || doc->Utf16() || element.StartOffset() < 0) return false;
  const xml::XMLElement *body = nullptr;
  for (const xml::XMLNode *n = element.Parent(); n && n->ToElement() && !body; n = n->Parent())
    if (matches(n->ToElement()->Name(), BODY_TAGS)) body = n->ToElement();
  // The body's start tag begins the reopening text, so in a reading resumed (or a box read
  // again) its offset is where the chapter's own body begins.
  if (!body || body->StartOffset() < 0) return false;
  std::string text = reopeningText(element, "box");
  if (text.empty()) return false;
  if (bodyFound) *bodyFound = body;
  if (reopen) *reopen = std::move(text);
  return true;
}

std::shared_ptr<const BoxSource> HtmlParser::boxSource(const xml::XMLElement &element, int width)
{
  const xml::XMLElement *body = nullptr;
  std::string reopen;
  if (!readableAgain(element, &body, &reopen)) return nullptr;
  auto box = std::make_shared<BoxSource>();
  box->reopen = std::move(reopen);
  box->offset = element.StartOffset() + offsetShift;
  box->bodyOffset = body->StartOffset();
  box->width = width;
  box->parent = styleHierarchy.back();
  box->elementIndex = currentElementIndex;
  box->textNodeIndex = textNodeIndex;
  if (firstLetterBlock) box->firstLetter = std::make_shared<const Style>(*firstLetterStyle);
  return box;
}

// The reading of a box again: the chapter up to its body, the text reopening the elements
// around the box, then the chapter from the box's start tag, sought to rather than read
// through (an xml::Source).
namespace {
struct BoxReader {
  ByteSource *text;
  const BoxSource *box;
  long long given = 0;
  size_t reopened = 0;
  bool sought = false;
  static long read(void *reader, char *buffer, size_t size)
  {
    BoxReader &r = *static_cast<BoxReader *>(reader);
    if (r.given < r.box->bodyOffset) {
      size_t n = r.text->read(reinterpret_cast<uint8_t *>(buffer), (size_t)std::min<long long>(size, r.box->bodyOffset - r.given));
      r.given += n;
      return (long)n;
    }
    if (r.reopened < r.box->reopen.size()) {
      size_t n = std::min(size, r.box->reopen.size() - r.reopened);
      memcpy(buffer, r.box->reopen.data() + r.reopened, n);
      r.reopened += n;
      return (long)n;
    }
    if (!r.sought) {
      if (!r.text->seek((size_t)r.box->offset)) return 0;
      r.sought = true;
    }
    return (long)r.text->read(reinterpret_cast<uint8_t *>(buffer), size);
  }
};
}

// Visits a box's reading again: passes over the chapter's head and the elements reopened, and
// lays out the first element after them, the box, read whole; then stops.
class BoxRedraw : public xml::XMLVisitor {
public:
  BoxRedraw(HtmlParser &parser, const BoxSource &box, int x, int y) : parser(parser), box(box), x(x), y(y) {}
  static BoxRedraw *current;   // for whole, which takes no context
  static bool whole(const xml::XMLElement &) { return current && current->resumed; }
  bool VisitEnter(const xml::XMLElement &element, const xml::XMLAttribute *) override
  {
    if (!resumed) return true;
    parser.drawBoxAgain(element, box, x, y);
    drawn = true;
    return false;
  }
  bool VisitExit(const xml::XMLElement &) override { return !drawn; }
  bool Visit(const xml::XMLText &) override { return !drawn; }
  void Resumed(const char *) override { resumed = true; }
  bool drawn = false;
private:
  HtmlParser &parser;
  const BoxSource &box;
  int x, y;
  bool resumed = false;
};
BoxRedraw *BoxRedraw::current = nullptr;

void HtmlParser::redrawBox(const BoxSource &box, int x, int y, unsigned char *framebuffer)
{
  std::unique_ptr<ByteSource> text = epub->openChapterAt(base_path, 0);
  if (!text) return;
  BoxReader reader{text.get(), &box};
  BoxRedraw visitor(*this, box, x, y);
  BoxRedraw *outer = BoxRedraw::current;
  BoxRedraw::current = &visitor;
  struct Current {
    BoxRedraw *outer;
    ~Current() { BoxRedraw::current = outer; }
  } restoreCurrent{outer};
  unsigned char *target = renderer->framebuffer;
  renderer->framebuffer = framebuffer;
  struct Target {
    Renderer *renderer;
    unsigned char *target;
    ~Target() { renderer->framebuffer = target; }
  } restoreTarget{renderer, target};
  xml::XMLDocument doc;
  doc.resuming = true;
  doc.ParseVisiting(BoxReader::read, &reader, &visitor, BoxRedraw::whole);
  if (!visitor.drawn) ESP_LOGW(TAG, "A box at %lld in %s could not be read again: %s", box.offset, base_path.c_str(), doc.ErrorStr());
}

void HtmlParser::drawBoxAgain(const xml::XMLElement &element, const BoxSource &box, int x, int y)
{
  // As the layout stood at the box's start tag, within this reading's offsets, and drawn
  // whatever page the layout has reached, or whether it has finished its pages.
  // A picture it draws is the page's (pageImagePresent), so the page is drawn again once the
  // picture is converted: kept past the restore.
  // Set aside before the layout is saved, and put back after it is restored (FloatsAside).
  FloatsAside aside{contentParser};
  struct Kept {
    HtmlParser &p;
    State before;
    long long shift;
    bool measuring, ahead, finishing;
    bool pictured = false;
    ~Kept()
    {
      p.offsetShift = shift;
      p.measuring = measuring;
      p.drawingAhead = ahead;
      p.finishingParagraph = finishing;
      p.restore(before);
      p.imagePresentOnPage = p.imagePresentOnPage || pictured;
    }
  } kept{*this, save(), offsetShift, measuring, drawingAhead, finishingParagraph};
  offsetShift = box.offset - box.bodyOffset - (long long)box.reopen.size();
  measuring = false;
  drawingAhead = true;
  finishingParagraph = false;
  doneParsing = false;
  styleHierarchy.assign(1, box.parent);
  currentElementIndex = box.elementIndex;
  textNodeIndex = box.textNodeIndex;
  // The first letter as it waited at the box's start tag, not as it waits now. Pending, it
  // stands as the box's own, so it ends with the box if the box has no letter for it.
  firstLetterBlock = box.firstLetter ? &element : nullptr;
  if (box.firstLetter) firstLetterStyle.make() = *box.firstLetter;
  kept.pictured = drawBox(element, x, y, box.width);
}

// The chapter read as it is laid out. The boxes owed (read again where they are drawn) wait
// for its end (parse), so only one reading of the chapter, and one parser, runs at a time:
// drawn here, between its pieces, each box's reading ran within the chapter's, the two
// parsers' memory held at once.
long HtmlParser::readDrawing(void *context, char *buffer, size_t size)
{
  HtmlParser &parser = *static_cast<HtmlParser *>(context);
  return parser.source(parser.sourceContext, buffer, size);
}

void HtmlParser::drawOwedBoxes()
{
  // Those owed while one is laid out (a box within a box) are drawn after it.
  while (!owedBoxes.empty()) {
    std::vector<ContentParser::OwedBox> now;
    now.swap(owedBoxes);
    for (const ContentParser::OwedBox &owed : now) {
      try {
        redrawBox(*owed.box, owed.x, owed.y, owed.framebuffer);
      } catch (const std::bad_alloc &) {
        Memory::report("an inline box", "out of memory reading it again; it is left out");
      }
    }
  }
}

HtmlParser::State HtmlParser::save() const
{
  return State{currentPage, pageReturn, currentElementIndex, textNodeIndex, textNodeLength,
               nodeLeadingSpace, isNewLine, afterBreak, preStart, precedingWhiteSpace, imagePresentOnPage,
               doneParsing, reachedStop, breakPending, rightPageForced, previewStarted, previewFirstLetter,
               preColumn, rightPageElement, rightPageOffset, rightPageBidi, rightPageParagraph, firstLetterBlock, firstLetterStyle, floatCapture,
               styleHierarchy, openElements, listCounters, tableColumns, bookMarks, renderer->framebuffer,
               *contentParser};
}

// The containers are moved back, not copied, so putting the layout back allocates nothing: it is
// done as an exception unwinds too (drawBoxAgain's Kept), where an allocation that failed, in
// memory just run out, ended the program (The Eye of the Bedlam Bride on the X3's simulator).
void HtmlParser::restore(State &s)
{
  currentPage = s.currentPage; pageReturn = s.pageReturn; currentElementIndex = s.currentElementIndex;
  textNodeIndex = s.textNodeIndex; textNodeLength = s.textNodeLength; nodeLeadingSpace = s.nodeLeadingSpace;
  isNewLine = s.isNewLine; afterBreak = s.afterBreak; preStart = s.preStart; precedingWhiteSpace = s.precedingWhiteSpace;
  imagePresentOnPage = s.imagePresentOnPage; doneParsing = s.doneParsing; reachedStop = s.reachedStop;
  breakPending = s.breakPending; rightPageForced = s.rightPageForced; previewStarted = s.previewStarted;
  previewFirstLetter = s.previewFirstLetter; preColumn = s.preColumn; rightPageElement = s.rightPageElement;
  rightPageOffset = s.rightPageOffset; rightPageBidi = s.rightPageBidi; rightPageParagraph = s.rightPageParagraph; firstLetterBlock = s.firstLetterBlock; firstLetterStyle = std::move(s.firstLetterStyle);
  floatCapture = std::move(s.floatCapture); styleHierarchy = std::move(s.styleHierarchy); openElements = std::move(s.openElements);
  listCounters = std::move(s.listCounters); tableColumns = std::move(s.tableColumns); bookMarks = std::move(s.bookMarks);
  renderer->framebuffer = s.framebuffer;
  contentParser->restoreFrom(s.content);
}

int HtmlParser::measureFigure(const xml::XMLElement &element, int imageLimit, int &images, int &imageHeight)
{
  State before = save();
  measuring = true;
  // Its lines are tried, not set: neither recorded nor placed by the spread's line table, which
  // the restore below puts back.
  contentParser->recordLines = nullptr;
  contentParser->placeLines = nullptr;
#if !BOARD_PSRAM
  contentParser->recordBidi = nullptr;
  contentParser->placeBidi = nullptr;
#endif
  contentParser->imageHeightLimit = imageLimit;
  contentParser->images = 0;
  visitWhole(element);
  int pages = currentPage - before.currentPage;
  images = contentParser->images;
  imageHeight = contentParser->imageHeight;
  measuring = false;
  bool gaveWay = abandoned;
  restore(before);
  if (gaveWay) doneParsing = true;
  return pages;
}

// The largest height, low or more, its one picture can have for the figure to fit where it
// begins: low, then halving the gap to the whole. 0 when even low does not fit.
int HtmlParser::shrinkFigure(const xml::XMLElement &element, int natural, int low)
{
  int images, height, high = natural, fitting = 0;
  if (measureFigure(element, low, images, height) == 0) fitting = low;
  for (int step = 0; fitting && step < 4 && high - fitting > 2 && !doneParsing; step++)
  {
    int trial = (fitting + high) / 2;
    if (measureFigure(element, trial, images, height) == 0) fitting = trial;
    else high = trial;
  }
  return doneParsing ? 0 : fitting;
}

void HtmlParser::fitFigure(const xml::XMLElement &element)
{
  // Measured from where it begins, below what comes before it.
  int images, height;
  if (measureFigure(element, 0, images, height) == 0 || doneParsing) return;
  int natural = height;
  bool onePicture = images == 1 && height > 0;
  auto shrink = [&](int fitting) {
    ESP_LOGD(TAG, "figure on page %d: its picture shrunk from %d to %d px to keep its caption", currentPage + currentChapterStartPageIndex + 1, natural, fitting);
    figure = &element;
    contentParser->imageHeightLimit = fitting;
  };
  if (contentParser->pageHasContent())
  {
    // Below other text: the figure begins the next page, whole, as CSS places it.
    ESP_LOGD(TAG, "figure on page %d: moved to the next page, whole", currentPage + currentChapterStartPageIndex + 1);
    breakPage();
    if (measureFigure(element, 0, images, height) == 0 || doneParsing) return;
  }
  // On a page of its own and still too tall: its picture shrinks as far as a third of its
  // size, so its caption stays with it rather than going on alone to the next page.
  // A figure of more than one picture, or one that a third will not fit, breaks as it must.
  if (onePicture)
  {
    int fitting = shrinkFigure(element, natural, (natural + 2) / 3);
    if (fitting && !doneParsing) shrink(fitting);
  }
}

void HtmlParser::parse()
{
  Memory::NoAllocation noAllocation("parse");
  // Counting pages draws nothing, so without PSRAM no line keeps its characters, and no
  // paragraph's text is gathered to be resolved.
#if !BOARD_PSRAM
  if (indexingMode) {
    contentParser->keepCharacters = false;
    contentParser->gatherText = false;
  }
#endif
  xml::XMLDocument doc(false, xml::PEDANTIC_WHITESPACE);
  doc.resuming = resuming;
  // The XML reader gives every chapter's text as UTF-8, converted from the encoding it declares.
  encoding = UTF8;
  // A chapter is laid out as it is parsed, holding only the open elements and their
  // earlier siblings, so even a chapter of tens of thousands of elements fits in memory.
  parsing = this;
  // A spine item asking to begin on a right page (page-spread-right) begins after a blank
  // left one; chapters otherwise begin on a spread's left page. Not before a preview's page,
  // whose pages before it are not counted.
  int spread = epub ? epub->pageSpread(base_path) : 0;
  if (spread) usedSide = true;
  if (spread && (spread == 1) != (startSide == 0) && previewElement < 0)
  {
    contentParser->forcedBreak = true;
    nextPage(-1);
  }
  if (parseInPlace)
  {
    ProfileSpan span(PROFILE_PARSE);
    // Memory that runs out, once the caches have given way, ends the walk where it ran out.
    // Drawing, it goes on to the shortage's recovery (Device::recoverFromShortage), which
    // lays the page out again once more is free, or closes the book: a page drawn with the
    // rest of its chapter left out would depend on memory. Counting, it ends the count,
    // which is not kept (EpubParser's countChapter, ranOutOfMemory). Failing in the visit
    // leaves only this parser half done, and it is not used again.
    // Without PSRAM, a block kept together that holds more than this while it is read whole
    // is let go and laid out as it streams, as any block too tall for a page is broken: an
    // O'Reilly book's code listings, each a block kept together of hundreds of spans, ran
    // the X3 out of memory.
    doc.wholeBudget = BOARD_PSRAM ? SIZE_MAX : 6 * 1024;
    try {
      if (source) doc.ParseVisiting(readDrawing, this, this, parsedWhole);
      else doc.ParseVisiting(htmlRaw, htmlLength, this, parsedWhole);
    } catch (const std::bad_alloc &) {
      if (!indexingMode) {
        parsing = nullptr;
        throw;
      }
      ESP_LOGE(TAG, "Memory ran out counting the chapter, so its count is not kept");
      doneParsing = true;
      ranOutOfMemory = true;
    }
  }
  else
  {
    if (source) doc.Parse(source, sourceContext);
    else doc.Parse(htmlRaw, htmlLength);
    doc.Accept(this);
  }
  parsing = nullptr;
  // Lines still held, of a chapter's last paragraph or one cut short, are drawn.
  contentParser->releaseHeldLines(contentParser->paragraphFits());
  drawOwedBoxes();
  if (doc.Error()) ESP_LOGE(TAG, "The chapter is malformed: %s", doc.ErrorStr());
}
void HtmlParser::nextPage(int remaining)
{
  this->currentPage++;
  contentParser->pageIndex = currentPage;
  contentParser->linePage = currentPage;
  // Measuring only counts pages: what a figure would do is undone after.
  if (measuring)
  {
    return;
  }
  // Where the new page begins, as the right page's start is recorded below: counting, or
  // drawing once the layout is under way (a preview's skipped pages are not laid out). Never
  // in a box's own layout, measured or drawn (measureBox, drawBox), whose pages are not the
  // chapter's: such a start, recorded first and usable, without the floats then waiting,
  // drew floats-x1's second page without the two boxes waiting for it.
  bool passing = (passedStarts || passedInto) && !indexingMode && (previewElement < 0 || previewStarted);
  if((((pageStarts || startsInto) && indexingMode) || passing) && !measuring && !boxFloatElement)
  {
    Book::PageStart start;
    start.forced = contentParser->forcedBreak;
    start.element = remaining < 0 ? textNodeIndex + 1 : textNodeIndex;
    start.offset = remaining < 0 ? 0 : textNodeLength - remaining;
    // The text carried over is the end of a line, which may begin in an earlier text node
    // (an opening quote before an italic word); such a start is not usable.
    start.firstLetter = firstLetterBlock != nullptr;
    start.leadingSpace = nodeLeadingSpace;
    start.bidi = contentParser->bidiState();
    start.paragraph = contentParser->paragraphStart();
    start.usable = remaining >= 0 && remaining <= textNodeLength && contentParser->lineEmpty() &&
                   contentParser->pageFloats.empty() && !contentParser->hasFloats() && !settingCapturedFloat &&
                   !settingInlinePicture && !blockifiedInlineBlock;
    if(passing && passedInto)
    {
      if(currentPage == (int)passedInto->count(passedChapter)) passedInto->append(passedChapter, start);
    }
    else if(passing) passedStarts->emplace_back(currentPage, start);
    else if(pageStarts) pageStarts->push_back(start);
    else startsInto->append(startsChapter, start);
    if(start.usable && resumes) recordResume(currentPage);
  }
  // The page's floats placed on every way out. Placing them can run short, which then goes
  // to the shortage's recovery as any other (a destructor's throw, without noexcept(false),
  // ended the program: floats-x10); while another exception unwinds, the page is abandoned
  // and nothing is placed.
  struct PlaceFloats {
    HtmlParser *parser;
    int unwinding = std::uncaught_exceptions();
    ~PlaceFloats() noexcept(false) {
      if (std::uncaught_exceptions() > unwinding) return;
      if (!parser->doneParsing) parser->contentParser->placePageFloats(parser->drawingPage());
    }
  } placeFloats{this};
  if(previewElement >= 0)
  {
    // A preview is one page, or a spread. Before it starts, the pages skipped are not
    // counted.
    if(!previewStarted) { currentPage = previewPage >= 0 ? previewPage : targetPage; contentParser->linePage = currentPage; return; }
    if(!previewSpread)
    {
      if(!indexingMode) endLayout();
      return;
    }
  }
  if(this->currentPage==this->targetPage+1 && !singlePage)
  {
    renderer->framebuffer=rightScreenBuffer;
    rightPageForced = contentParser->forcedBreak;
    rightPageBidi = contentParser->bidiState();
    rightPageParagraph = contentParser->paragraphStart();
    if(remaining < 0) // an image begins the right page; its text follows it
    {
      rightPageElement = textNodeIndex + 1;
      rightPageOffset = 0;
    }
    else
    {
      rightPageElement = textNodeIndex;
      rightPageOffset = textNodeLength - remaining;
    }
  }
  if(this->currentPage>this->targetPage + (singlePage ? 0 : 1) && !this->indexingMode) endLayout();
}

// Reading may resume at a block's start tag only where nothing then in hand would be lost: no
// float, first letter, figure, or table being set, no break waiting, no line begun, the
// element read as it streams (not inside one read whole), and no style sheet in the body
// before it. The state is the walk's counters and line state, and the open elements' count.
HtmlParser::ResumeState HtmlParser::resumeStateHere(const xml::XMLElement &element) const
{
  // While counting, or skipping to a page from its start (the state a resumed reading skips on
  // from, as it was).
  if (!resumes || !(indexingMode || (previewElement >= 0 && !previewStarted)) || measuring || noResumes || drawingAhead)
    return ResumeState();
  // Resuming, the elements reopened come before the walk's state is put back.
  if (resuming && !resumed) return ResumeState();
  const xml::XMLDocument *doc = element.GetDocument();
  if (floatCapture || firstLetterBlock || boxFloatElement || blockifiedInlineBlock || settingCapturedFloat ||
      settingInlinePicture || figure || breakPending || !tableColumns.empty() || !contentParser->lineEmpty() ||
      !doc || doc->SiblingsComplete() || doc->Utf16() || element.StartOffset() < 0)
    return ResumeState();
  // Nor while floats wait for a page or are set beside the lines: the state does not carry
  // them, and reading resumed there lost them (floats-x1's boxes waiting for its second page).
  if (!contentParser->pageFloats.empty() || contentParser->hasFloats()) return ResumeState();
  if (listCounters.size() > ResumeState::LISTS_MOST) return ResumeState();
  ResumeState state;
  state.set = true;
  state.t = textNodeIndex;
  state.e = currentElementIndex;
  state.i = isNewLine;
  state.a = afterBreak;
  state.p = preStart;
  state.n = precedingWhiteSpace;
  state.c = preColumn;
  state.h = contentParser->afterHeading;
  state.d = (unsigned)openElements.size();
  state.lists = (unsigned)listCounters.size();
  for (size_t i = 0; i < listCounters.size(); i++) state.counters[i] = listCounters[i];
  return state;
}

std::string HtmlParser::ResumeState::text() const
{
  char state[160 + LISTS_MOST * 12];
  int at = snprintf(state, sizeof state, "t=%d e=%d i=%d a=%d p=%d n=%d c=%d h=%d d=%u l=", t, e, i, a, p, n, c, h, d);
  for (unsigned k = 0; k < lists; k++) at += snprintf(state + at, sizeof state - at, k ? ",%d" : "%d", counters[k]);
  return std::string(state, at);
}

// An element's start tag, its attributes escaped as XML asks; false for a character other
// than ASCII, which the chapter's declared encoding might read otherwise.
static bool startTag(std::string &out, const xml::XMLElement &element, bool empty)
{
  auto ascii = [](const char *s) {
    for (; *s; s++)
      if ((unsigned char)*s >= 0x80) return false;
    return true;
  };
  if (!ascii(element.Name())) return false;
  out += '<';
  out += element.Name();
  for (const xml::XMLAttribute *a = element.FirstAttribute(); a; a = a->Next()) {
    if (!ascii(a->Name()) || !ascii(a->Value())) return false;
    out += ' ';
    out += a->Name();
    out += "=\"";
    for (const char *v = a->Value(); *v; v++) {
      if (*v == '&') out += "&amp;";
      else if (*v == '<') out += "&lt;";
      else if (*v == '"') out += "&quot;";
      else out += *v;
    }
    out += '"';
  }
  out += empty ? "/>" : ">";
  return true;
}

// An element's earlier siblings still kept, as empty elements, after the instruction that
// makes them its parent's last ones before it, so it comes out at its own place.
static bool siblingsBefore(std::string &out, const xml::XMLElement &element)
{
  std::vector<const xml::XMLElement *> before;
  for (const xml::XMLElement *e = element.PreviousSiblingElement(); e; e = e->PreviousSiblingElement()) before.push_back(e);
  if (before.size() > element.ElementIndex()) return false;
  out += "<?diptyx-index " + std::to_string(element.ElementIndex() - before.size()) + "?>";
  for (auto e = before.rbegin(); e != before.rend(); ++e)
    if (!startTag(out, **e, true)) return false;
  return true;
}

std::string HtmlParser::reopeningText(const xml::XMLElement &element, const std::string &state)
{
  std::vector<const xml::XMLElement *> open;
  const xml::XMLElement *body = nullptr;
  for (const xml::XMLNode *n = element.Parent(); n && n->ToElement(); n = n->Parent()) {
    open.push_back(n->ToElement());
    if (matches(n->ToElement()->Name(), BODY_TAGS)) { body = n->ToElement(); break; }
  }
  if (!body) return std::string();
  std::string out;
  for (auto e = open.rbegin(); e != open.rend(); ++e) {
    if (*e != body && !siblingsBefore(out, **e)) return std::string();
    if (!startTag(out, **e, false)) return std::string();
  }
  if (!siblingsBefore(out, element)) return std::string();
  out += "<?diptyx-resume " + state + "?>";
  if (element.hasPrecedingWhitespace) out += ' ';
  return out;
}

void HtmlParser::recordResume(int page)
{
  if (!resumes) return;
  const OpenElement *at = nullptr;
  for (auto open = openElements.rbegin(); open != openElements.rend() && !at; ++open)
    if (open->resumeState.set) at = &*open;
  if (!at) return;
  long long offset = at->element->StartOffset() + offsetShift;
  if (!resumes->empty() && resumes->back().offset == offset) return;
  const xml::XMLElement *body = nullptr;
  for (const xml::XMLNode *n = at->element->Parent(); n && n->ToElement() && !body; n = n->Parent())
    if (matches(n->ToElement()->Name(), BODY_TAGS)) body = n->ToElement();
  if (!body || body->StartOffset() < 0) return;
  std::string reopen = reopeningText(*at->element, at->resumeState.text());
  if (reopen.empty()) return;
  resumes->push_back({page, offset, body->StartOffset(), std::move(reopen)});
  // Within the book's budget as they are found, as Book::keepResumes keeps them after: past
  // it, every other is let go, and those found from here are twice as far apart. A long
  // chapter's held 20 KB while it was counted, in the X3's simulator.
  size_t bytes = 0;
  for (const Book::Resume &r : *resumes) bytes += sizeof r + r.reopen.capacity();
  if (bytes > Book::RESUME_BUDGET && resumes->size() > 1) {
    std::vector<Book::Resume> half;
    for (size_t i = 0; i < resumes->size(); i += 2) half.push_back(std::move((*resumes)[i]));
    resumes->swap(half);
    // No further apart than a chapter's pages could be: a chapter whose few places each held
    // more than the budget doubled it past what an int holds.
    if (resumeGap < 1 << 16) resumeGap *= 2;
  }
  // Kept evenly through the chapter, a few: past four times as many as are kept, every other
  // one goes.
  if (resumes->size() > 4 * Book::RESUMES_PER_CHAPTER) {
    std::vector<Book::Resume> half;
    for (size_t i = 0; i < resumes->size(); i += 2) half.push_back(std::move((*resumes)[i]));
    resumes->swap(half);
  }
}

// The walk's state at the start tag where reading resumed, as resumeStateHere wrote it.
void HtmlParser::Resumed(const char *state)
{
  int t, e, i, a, p, n, c, h;
  unsigned d;
  int used = 0;
  if (sscanf(state, "t=%d e=%d i=%d a=%d p=%d n=%d c=%d h=%d d=%u l=%n", &t, &e, &i, &a, &p, &n, &c, &h, &d, &used) < 9 ||
      d != openElements.size())
  {
    doneParsing = true;   // not as recorded: laid out again from the chapter's start
    return;
  }
  std::vector<int> counters;
  for (const char *s = state + used; *s; ) {
    char *end;
    counters.push_back((int)strtol(s, &end, 10));
    if (end == s) break;
    s = *end == ',' ? end + 1 : end;
  }
  if (counters.size() != listCounters.size())
  {
    doneParsing = true;
    return;
  }
  listCounters = counters;
  textNodeIndex = t;
  currentElementIndex = e;
  isNewLine = i;
  afterBreak = a;
  preStart = p;
  precedingWhiteSpace = n;
  preColumn = c;
  contentParser->afterHeading = h;
  breakPending = false;
  firstLetterBlock = nullptr;
  resumed = true;
}

void HtmlParser::endLayout()
{
  if(contentParser->holdingLines()) finishingParagraph = true;
  else doneParsing = true;
}

bool HtmlParser::pageDrawn(int page) const
{
  if(singlePage) return page == targetPage && (previewElement < 0 || previewStarted);
  if(previewElement >= 0) return previewStarted && (page == targetPage || (previewSpread && page == targetPage + 1));
  return page == targetPage || page == targetPage + 1;
}

bool HtmlParser::drawingPage() const
{
  if(measuringLines) return false;
  if(drawingAhead) return true;
  if(measuring) return false;
  if(singlePage) return currentPage == targetPage && (previewElement < 0 || previewStarted);
  if(previewElement >= 0) return previewStarted && (currentPage == targetPage || (previewSpread && currentPage == targetPage + 1));
  return currentPage == targetPage || currentPage == targetPage + 1;
}
