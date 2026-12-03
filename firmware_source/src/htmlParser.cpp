#include <htmlParser.h>
#include <esp_log.h>
#include <ctype.h>
#include <string.h>
#include "device.h"
#include "esp_heap_caps.h"

//This code is a heavily modified version of Atomic 14's Epub reader
static const char *TAG = "HTML Parser";

const std::vector<std::string_view> HEADER_TAGS = {"h1", "h2", "h3", "h4", "h5", "h6"};
const std::vector<std::string_view> BLOCK_TAGS  = {"p", "li", "div", "blockquote", "svg","table","tbody","tr","td"};
const std::vector<std::string_view> EMPTY_LINE_TAGS = {"br", "br/"};
const std::vector<std::string_view> INLINE_TAGS = {"span", "a"};
const std::vector<std::string_view> BOLD_TAGS = {"b","strong"};
const std::vector<std::string_view> ITALIC_TAGS = {"i", "em"};
const std::vector<std::string_view> IMAGE_TAGS = {"img"};
const std::vector<std::string_view> COVER_TAGS = {"image"};
const std::vector<std::string_view> SKIP_TAGS = {"title", "style","hidden","script"};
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
    std::stringstream ss(path);
    std::string item;
    while (std::getline(ss, item, '/')) {
        if (item.empty() || item == ".") continue;
        if (item == "..") {
            if (!parts.empty()) parts.pop_back();
        } else {
            parts.push_back(item);
        }
    }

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
static std::string attributePath(const char *value)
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

HtmlParser::HtmlParser(const char *html, int length, const std::string &base_path,int page, EpubParser *epub, unsigned char *leftScreenBuffer, unsigned char *rightScreenBuffer)
{
  this->base_path = base_path;
  this->targetPage = page;
  this->currentPage = 0;
  this->renderer = Device::getInstance().renderer;
  this->contentParser = new ContentParser(renderer);
  this->epub = epub;
  this->leftScreenBuffer = leftScreenBuffer;
  this->rightScreenBuffer = rightScreenBuffer;
  if(this->renderer) this->renderer->framebuffer = leftScreenBuffer;
  this->htmlLength = length;
  this->htmlRaw = html;
}

HtmlParser::~HtmlParser()
{
  delete contentParser;
}

// A chapter laid out as it is parsed allocates in small pieces: tinyxml2's nodes, in 4 KB
// blocks, and the layout's lines and styles. The walk stops once free PSRAM falls below
// this, which leaves room for any one of them, so no allocation fails during a chapter.
static const size_t PARSE_RESERVE = 256 * 1024;

bool HtmlParser::outOfMemory()
{
  if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= PARSE_RESERVE) return false;
  ESP_LOGE(TAG, "Memory is low, so the rest of the chapter is left out");
  doneParsing = true;
  return true;
}

bool HtmlParser::VisitEnter(const tinyxml2::XMLElement &element, const tinyxml2::XMLAttribute *firstAttribute)
{
  if(doneParsing || outOfMemory()) return false;
  const char *tag_name = element.Name();

  //Walk through the list of tags and see what matches
  if (matches(tag_name, IMAGE_TAGS))
  {
    if (previewElement >= 0 && !previewStarted) return true; // before the preview's page
    const char *src = element.Attribute("src");
    if (src)
    {
      std::string srcStr = attributePath(src);
      if ( (srcStr.size() >= 4 && srcStr.compare(srcStr.size() - 4, 4, ".png") == 0) || (srcStr.size() >= 4 && srcStr.compare(srcStr.size() - 4, 4, ".jpg") == 0) || (srcStr.size() >= 5 && srcStr.compare(srcStr.size() - 5, 5, ".jpeg") == 0)){
        //src is an image
       
        ESP_LOGI(TAG, "image found found: %s", src);

        std::string imagePath = resolve_relative_path(
        this->base_path,                 // full path of current HTML
        srcStr,             // src
        this->epub->get_base_path()      // EPUB root path
        );
        if (imagePath.empty()) return true; // on the web, outside the book

        ESP_LOGI(TAG, "loading image: %s", src);
        Image image = Image(imagePath,epub->get_path());
        image.zip = this->zip;
        bool drawPage = drawingPage();
        if(!drawPage && indexingMode == false)
        {
          for(int i=0;i<cachedImages.size();i++)
          {
            if(cachedImages[i].filePath==imagePath)
            {
              ESP_LOGI(TAG, "loaded image dimensions from cache");
              image.cached=true;
              image.imageHeight = cachedImages[i].height;
              image.imageWidth = cachedImages[i].width;
              i=cachedImages.size();
            }
          }
        }

        this->styleHierarchy.emplace_back(this->styleHierarchy.back());
        const char *styleClass = element.Attribute("class");
        if(styleClass)
        {
          std::string firstClass(styleClass);
          size_t spacePos = firstClass.find_first_of(" \t\r\n");
          if(spacePos != std::string::npos)
              firstClass.resize(spacePos);

          this->styleHierarchy.back().applyClass(cssCache, firstClass.c_str());
        }

        contentParser->parseImage(image,styleHierarchy.back(),drawPage);
        ESP_LOGI(TAG, "done drawing image: %s", src);

        if(drawPage && !contentParser->imageOverflowBuffer) imagePresentOnPage=true;

        if(contentParser->imageOverflowBuffer) //If the image overflows to the next page, we don't draw it yet, but push it to the next page
        {
            contentParser->finishPage();
            nextPage(-1);
            bool drawPage = drawingPage();
            if(drawPage) imagePresentOnPage=true;
            contentParser->parseOverflowedImage(styleHierarchy.back(), drawPage);
        }

        if(image.cached==false) cachedImages.emplace_back(imagePath,image.imageWidth,image.imageHeight);
        this->styleHierarchy.pop_back();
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
    const char *src = element.Attribute("xlink:href");
    if (src)
    {
      std::string srcStr = attributePath(src);

      if ( (srcStr.size() >= 4 && srcStr.compare(srcStr.size() - 4, 4, ".jpg") == 0) || (srcStr.size() >= 5 && srcStr.compare(srcStr.size() - 5, 5, ".jpeg") == 0)) {
      // src ends with ".jpg"
        ESP_LOGI(TAG, "image found found: %s", src);
        std::string imagePath = resolve_relative_path(
        this->base_path,                 // full path of current HTML
        srcStr,             // src
        this->epub->get_base_path()      // EPUB root path
        );
        if (imagePath.empty()) return true; // on the web, outside the book
        Image image = Image(imagePath,epub->get_path());
        image.zip = this->zip;
        bool drawPage = drawingPage();
        if(drawPage) imagePresentOnPage=true;

        this->styleHierarchy.emplace_back(this->styleHierarchy.back());
        const char *styleClass = element.Attribute("class");
        if(styleClass)
        {
          std::string firstClass(styleClass);
          size_t spacePos = firstClass.find_first_of(" \t\r\n");
          if(spacePos != std::string::npos)
              firstClass.resize(spacePos);

          this->styleHierarchy.back().applyClass(cssCache, firstClass.c_str());
        }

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
  else if (matches(tag_name, SKIP_TAGS))
  {
    return false;
  }
  else if (matches(tag_name, BODY_TAGS))
  {
    this->styleHierarchy.emplace_back();
    this->styleHierarchy.back().height = EPD_WIDTH;
    this->styleHierarchy.back().width = EPD_HEIGHT;
  }
  else if (matches(tag_name, HEADER_TAGS))
  {
    this->styleHierarchy.emplace_back(this->styleHierarchy.back());
    this->styleHierarchy.back().fontSize = 2;
    this->isNewLine = true;
    const char *styleClass = element.Attribute("class");
    if(styleClass)
    {
        std::string firstClass(styleClass);
        size_t spacePos = firstClass.find_first_of(" \t\r\n");
        if(spacePos != std::string::npos)
            firstClass.resize(spacePos);

        this->styleHierarchy.back().applyClass(cssCache, firstClass.c_str());
    }
  }
  else if (matches(tag_name, EMPTY_LINE_TAGS))
  {
    bool drawPage = drawingPage();
    this->contentParser->finishLine(drawPage,styleHierarchy.back().align);
    isNewLine = true;
  }
  else if (matches(tag_name, BLOCK_TAGS))
  {
    this->isNewLine = true;

    this->styleHierarchy.emplace_back(this->styleHierarchy.back());
    this->styleHierarchy.back().paragraph = strcmp(tag_name, "p") == 0;

    const char *styleClass = element.Attribute("class");
    if(styleClass)
    {
        std::string firstClass(styleClass);
        size_t spacePos = firstClass.find_first_of(" \t\r\n");
        if(spacePos != std::string::npos)
            firstClass.resize(spacePos);

        this->styleHierarchy.back().applyClass(cssCache, firstClass.c_str());
    }
  }
  else if (matches(tag_name, INLINE_TAGS))
  {
    precedingWhiteSpace = element.hasPrecedingWhitespace;
    this->styleHierarchy.emplace_back(this->styleHierarchy.back());

    const char *styleClass = element.Attribute("class");
    if(styleClass)
    {
      std::string firstClass(styleClass);
      size_t spacePos = firstClass.find_first_of(" \t\r\n");
      if(spacePos != std::string::npos)
          firstClass.resize(spacePos);

      this->styleHierarchy.back().applyClass(cssCache, firstClass.c_str());
    }
  }
  else if (matches(tag_name, BOLD_TAGS))
  {
    this->styleHierarchy.emplace_back(this->styleHierarchy.back());
    this->styleHierarchy.back().bold = true;
        const char *styleClass = element.Attribute("class");
    if(styleClass)
    {
        std::string firstClass(styleClass);
        size_t spacePos = firstClass.find_first_of(" \t\r\n");
        if(spacePos != std::string::npos)
            firstClass.resize(spacePos);

        this->styleHierarchy.back().applyClass(cssCache, firstClass.c_str());
    }
  }
  else if (matches(tag_name, ITALIC_TAGS))
  {
    this->styleHierarchy.emplace_back(this->styleHierarchy.back());
    this->styleHierarchy.back().italic = true;
        const char *styleClass = element.Attribute("class");
    if(styleClass)
    {
        std::string firstClass(styleClass);
        size_t spacePos = firstClass.find_first_of(" \t\r\n");
        if(spacePos != std::string::npos)
            firstClass.resize(spacePos);

        this->styleHierarchy.back().applyClass(cssCache, firstClass.c_str());
    }
  }
    else if (matches(tag_name, LINK_TAGS))
  {
    const char *rel = element.Attribute("rel");
    if (rel)
    {
      ESP_LOGI(TAG, "link found in chapter: %s",rel);
        if(strcmp(rel,"stylesheet")==0)
        {
          const char *href = element.Attribute("href");
          if(href)
          {
            std::string hrefStr = attributePath(href);
            if (hrefStr.size() >= 4 && hrefStr.compare(hrefStr.size() - 4, 4, ".css") == 0) {
                // rel ends with ".css"
              ESP_LOGI(TAG, "css stylesheet found in chapter: %s", href);
              this->styleSheetRef = hrefStr;

              std::string css_path = resolve_relative_path(
                  this->base_path,                 // full path of current HTML
                  this->styleSheetRef,             // href
                  this->epub->get_base_path()      // EPUB root path
              );
              ESP_LOGI(TAG, "css path: %s", css_path.c_str());
              size_t css_size;
              uint8_t* raw_css = css_path.empty() ? nullptr : this->epub->get_item_contents(css_path, &css_size); // empty on the web
              if (raw_css) {
                  std::string css(reinterpret_cast<char *>(raw_css), css_size); // construct with length
                  free(raw_css);
                  merge_css(this->cssCache, parse_css_string(css));
              }
              
              //ESP_LOGI(TAG, "css style for h1: %s",cssCache["h1"]["font-size"].c_str());
            }

          }
          
        }
    }
  }
  const char* hiddenAttr = element.Attribute("hidden");
  if (hiddenAttr && (strcmp(hiddenAttr, "true") == 0 || strcmp(hiddenAttr, "hidden") == 0))
  {
    return false;
  }


  return true;
}
/// Visit a text node.
bool HtmlParser::Visit(const tinyxml2::XMLText &text)
{
  
  if(doneParsing || outOfMemory()) return false;
  std::string textValue = text.Value();
  if(this->precedingWhiteSpace)
  {
    this->precedingWhiteSpace = false;
    if(!this->isNewLine) textValue.insert(textValue.begin(), ' ');
  }

  if(this->indexingMode)
  {
    for(Book::BookMark &bookMark : this->bookMarks)
    {
      if(bookMark.chapterIndex==this->currentChapterIndex && bookMark.elementIndex==this->currentElementIndex) 
      {
        bookMark.pageIndex=currentPage + currentChapterStartPageIndex;
        if(bookMark.pageIndex%2) bookMark.pageIndex-=1;
      }

    }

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
    if(!visitText(textValue.substr(start, end - start))) return false;
    start = end;
  }
  return !doneParsing;
}

bool HtmlParser::visitText(const std::string &textValue)
{
  std::vector<int> intArray;
  if(encoding==UTF8) intArray = decodeHtmlEntities(utf8ToCodePoints(textValue));
  else if(encoding==ISO8859_1) intArray = decodeHtmlEntities(ISO8859_1ToCodePoints(textValue));
  textNodeIndex++;
  textNodeLength = intArray.size();

  bool newLine = this->isNewLine;
  if(previewElement >= 0 && !previewStarted)
  {
    if(textNodeIndex < previewElement) // skipped, setting line state as layout would
    {
      if(this->isNewLine) contentParser->afterHeading = false;
      this->isNewLine = false;
      return true;
    }
    // The preview's page begins here, empty, partway into this text if it continues a line.
    previewStarted = true;
    currentPage = targetPage;
    contentParser->finishPage();
    int offset = std::min<int>(previewOffset, intArray.size());
    intArray.erase(intArray.begin(), intArray.begin() + offset);
    if(offset > 0) newLine = false;
  }

  bool drawPage = drawingPage();
  this->contentParser->parseTextBlock(intArray,newLine,styleHierarchy.back(),drawPage);
  
  this->isNewLine = false;
  if(contentParser->textOverflowBuffer.size()) 
  {
    nextPage(contentParser->textOverflowBuffer.size());
    this->emptyTextOverflow();
  }
  if(doneParsing) return false;
  return true;
}

void HtmlParser::emptyTextOverflow()
{
  
  bool textOverFlowRemaining = true;
  while(textOverFlowRemaining)
  {
    bool drawPage = drawingPage();
    std::vector <int> textOverflowBufferCopy = contentParser->textOverflowBuffer;
    contentParser->textOverflowBuffer.clear();
    this->contentParser->parseTextBlock(textOverflowBufferCopy,false,styleHierarchy.back(),drawPage);
    if(contentParser->textOverflowBuffer.size())
    {
      nextPage(contentParser->textOverflowBuffer.size());
    }
    else
    {
      textOverFlowRemaining = false;
    }
  }
}


bool HtmlParser::VisitExit(const tinyxml2::XMLElement &element)
{
  if(doneParsing) return false;
  const char *tag_name = element.Name();
  // ESP_LOGI(TAG, "element exited: %s", element.Name());
  // ESP_LOGI(TAG, "style array length: %d", styleHierarchy.size());
  if (matches(tag_name, HEADER_TAGS))
  {
    bool drawPage = drawingPage();
    this->contentParser->finishLine(drawPage,styleHierarchy.back().align);
    this->contentParser->afterHeading = true;
    styleHierarchy.pop_back();
  }
  else if (matches(tag_name, BLOCK_TAGS))
  {
    bool drawPage = drawingPage();
    this->contentParser->finishLine(drawPage,styleHierarchy.back().align);
    if(styleHierarchy.back().paragraph) this->contentParser->finishParagraph();
    styleHierarchy.pop_back();
  }
    else if (matches(tag_name, INLINE_TAGS))
  {
    styleHierarchy.pop_back();
  }
  else if (matches(tag_name, BOLD_TAGS))
  {
    styleHierarchy.pop_back();
  }
  else if (matches(tag_name, ITALIC_TAGS))
  {
    styleHierarchy.pop_back();
  }
  else if(matches(tag_name, BODY_TAGS)) //end of chapter
  {
    bool drawPage = drawingPage();
    this->contentParser->finishLine(drawPage);
    this->contentParser->finishPage(drawPage);

    //in both these cases, no page is rendered:
    if(this->indexingMode) this->pageReturn = this->currentPage; //return the pagecount if we're indexing
    if(this->targetPage > this->currentPage)
    {
      this->pageReturn = -1; //return -1 if a page past this chapter is requested
    }

  }
  //ESP_LOGI(TAG, "style array length: %d", styleHierarchy.size());
  return true;
}

Encoding HtmlParser::detectEncoding(const char* html, size_t length)
{
    // The XML declaration can only begin the document, after a byte order mark and white
    // space at most, so a chapter is not copied whole to find it.
    std::string raw(html, std::min<size_t>(length, 1024));

    size_t start = raw.find("<?xml");
    if (start == std::string::npos) {
        return UTF8; // XML default
    }

    size_t end = raw.find("?>", start);
    if (end == std::string::npos) {
        return UTF8;
    }

    std::string declaration = raw.substr(start, end - start);

    // Encoding names are ASCII; normalize to lowercase.
    std::transform(declaration.begin(), declaration.end(),
                   declaration.begin(),
                   [](unsigned char c) { return std::tolower(c); });

    if (declaration.find("windows-1252") != std::string::npos ||
        declaration.find("cp1252") != std::string::npos) {
          ESP_LOGI(TAG, "Detected iso8859-1 encoding");
        return ISO8859_1;
        
    }

    if (declaration.find("iso-8859-1") != std::string::npos ||
        declaration.find("iso8859-1") != std::string::npos) {
          ESP_LOGI(TAG, "Detected iso8859-1 encoding");
        return ISO8859_1;
    }
ESP_LOGI(TAG, "Detected UTF8");
    return UTF8;
}

// Tables are measured from all their rows before they are laid out, and style elements
// read from their text, so these are parsed whole before they are visited.
static bool parsedWhole(const tinyxml2::XMLElement &element)
{
  return strcasecmp(element.Name(), "table") == 0 || strcasecmp(element.Name(), "style") == 0;
}

void HtmlParser::parse()
{
  tinyxml2::XMLDocument doc(false, tinyxml2::PEDANTIC_WHITESPACE);
  encoding = detectEncoding(htmlRaw,htmlLength);
  // A chapter is laid out as it is parsed, holding only the open elements and their
  // earlier siblings, so even a chapter of tens of thousands of elements fits in memory.
  if (parseInPlace) doc.ParseVisiting(const_cast<char *>(htmlRaw), htmlLength, this, parsedWhole);
  else
  {
    doc.Parse(htmlRaw, htmlLength);
    doc.Accept(this);
  }
  if (doc.Error()) ESP_LOGE(TAG, "The chapter is malformed: %s", doc.ErrorStr());
}
void HtmlParser::nextPage(int remaining)
{
  this->currentPage++;
  if(previewElement >= 0)
  {
    // A preview is one page. Before it starts, the pages skipped are not counted.
    if(!previewStarted) currentPage = targetPage;
    else if(!indexingMode) doneParsing = true;
    return;
  }
  if(this->currentPage==this->targetPage+1)
  {
    renderer->framebuffer=rightScreenBuffer;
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
  if(this->currentPage>this->targetPage+1 && !this->indexingMode) doneParsing = true;
}

bool HtmlParser::drawingPage() const
{
  if(previewElement >= 0) return previewStarted && currentPage == targetPage;
  return currentPage == targetPage || currentPage == targetPage + 1;
}
