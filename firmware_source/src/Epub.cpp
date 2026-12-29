#include "allocation.h"
#include "translation.h"
#include "cacheStats.h"
#include "profile.h"
#include "hash.h"
#include <ctype.h>
#include <strings.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <esp_log.h>
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include <map>
#include <optional>
#include <strings.h>
#include "xmlTree.h"
#include "ZipFile.h"
#include <algorithm>
#include "Epub.h"
#include "bookFontCache.h"
#include "device.h"
#include "frame.h"
#include "hyphenator.h"
#include "imageHandler.h"
#include "pictureSizes.h"
#include "startsFile.h"
#include "styleHandler.h"

static const char *TAG = "EPUB";

static std::string decodePercent20(const char* s) {
    if (!s) return std::string();
    std::string out = s;
    size_t pos = 0;
    while ((pos = out.find("%20", pos)) != std::string::npos) {
        out.replace(pos, 3, " ");
        pos += 1; // continue after the inserted space
    }
    return out;
}

// Find the Dublin Core elements with the given local name, ignoring the namespace prefix
// and case. OEB 1.0 packages nest them in <dc-metadata> and capitalize them, as in
// <dc:Title>, and some converted books carry a second <metadata> element beside the original.
static std::vector<xml::XMLElement *> dublinCore(xml::XMLElement *package, const char *name)
{
  std::vector<xml::XMLElement *> found;
  for (auto metadata = package->FirstChildElementIgnoreNamespace("metadata"); metadata;
       metadata = metadata->NextSiblingElementIgnoreNamespace("metadata"))
  {
    for (auto parent : {metadata, metadata->FirstChildElementIgnoreNamespace("dc-metadata")})
    {
      if (!parent) continue;
      for (auto element = parent->FirstChildElement(); element; element = element->NextSiblingElement())
      {
        const char *localName = strchr(element->Name(), ':');
        localName = localName ? localName + 1 : element->Name();
        if (strcasecmp(localName, name) == 0) found.push_back(element);
      }
    }
  }
  return found;
}

// An attribute in the OPF namespace, such as file-as, by its local name. Its prefix is
// whichever the element or an ancestor binds to the namespace; most books use opf:, but
// some name it otherwise, such as ns0:. An undeclared opf: prefix is accepted too.
static const char *opfAttribute(const xml::XMLElement *element, const char *name)
{
  static const char *OPF_NAMESPACE = "http://www.idpf.org/2007/opf";
  for (auto attribute = element->FirstAttribute(); attribute; attribute = attribute->Next())
  {
    const char *colon = strchr(attribute->Name(), ':');
    if (!colon || strcmp(colon + 1, name) != 0) continue;
    std::string prefix(attribute->Name(), colon - attribute->Name());
    if (prefix == "xmlns") continue;
    std::string declaration = "xmlns:" + prefix;
    const char *bound = nullptr;
    for (auto scope = element; scope && !bound; scope = scope->Parent() ? scope->Parent()->ToElement() : nullptr)
      bound = scope->Attribute(declaration.c_str());
    if (bound ? strcmp(bound, OPF_NAMESPACE) == 0 : prefix == "opf") return attribute->Value();
  }
  return nullptr;
}

// When a book was published, from its dc:date elements, as YYYY, YYYY-MM, or YYYY-MM-DD:
// in EPUB 2, the one whose opf:event is original-publication, else publication, else one
// naming no event (others, such as modification, date the file); in EPUB 3, whose dates
// name no event, the first. Calibre writes 0101-01-01 for a date it does not know, so years
// before 102 are none.
static std::string publicationDate(const std::vector<xml::XMLElement *> &dates)
{
  std::string found;
  int rank = 0;
  for (auto date : dates)
  {
    const char *event = opfAttribute(date, "event");
    int r = !event ? 1 : strcmp(event, "original-publication") == 0 ? 3 : strcmp(event, "publication") == 0 ? 2 : 0;
    const char *text = date->GetText();
    if (r <= rank || !text) continue;
    while (*text == ' ' || *text == '\t' || *text == '\n' || *text == '\r') text++;
    auto digits = [&](size_t at, size_t n) {
      for (size_t i = at; i < at + n; i++)
        if (!isdigit((unsigned char)text[i])) return false;
      return true;
    };
    if (!digits(0, 4) || atoi(std::string(text, 4).c_str()) < 102) continue;
    size_t length = 4;
    if (text[4] == '-' && digits(5, 2)) {
      length = 7;
      if (text[7] == '-' && digits(8, 2)) length = 10;
    }
    found.assign(text, length);
    rank = r;
  }
  return found;
}

// Where the package is, from container.xml read as it streams (ContainerStream, below).
static bool findRootfile(ZipFile &zip, std::string &content_opf_file);

bool EpubParser::find_content_opf_file(std::string &content_opf_file)
{
  return findRootfile(zip, content_opf_file);
}

std::string normalise_path(const std::string &path)
{
  std::vector<std::string> components;
  std::string component;
  for (auto c : path)
  {
    if (c == '/')
    {
      if (!component.empty())
      {
        if (component == "..")
        {
          if (!components.empty())
          {
            components.pop_back();
          }
        }
        else
        {
          components.push_back(component);
        }
        component.clear();
      }
    }
    else
    {
      component += c;
    }
  }
  if (!component.empty())
  {
    components.push_back(component);
  }
  std::string result;
  for (auto &component : components)
  {
    if (result.size() > 0)
    {
      result += "/";
    }
    result += component;
  }
  return result;
}

static long readByteSource(void *source, char *buffer, size_t size)
{
  return (long)static_cast<ByteSource *>(source)->read(reinterpret_cast<uint8_t *>(buffer), size);
}

// A book's package or table of contents that Expat could not read for want of memory is not
// a broken book: the shortage is thrown, as an allocation's is, so the book is closed and
// opened again later. Reported as a parse error, the X3 called Programming Rust unreadable,
// and a table of contents dropped so was saved with the book's record.
static void throwIfShort(const xml::XMLDocument &doc, xml::XMLError result, const char *what)
{
  if (result != xml::XML_ERROR_NO_MEMORY) return;
  ESP_LOGE(TAG, "%s: out of memory reading it (%s)", what, doc.ErrorStr());
  throw std::bad_alloc();
}

static const char *localName(const char *name)
{
  const char *colon = strchr(name, ':');
  return colon ? colon + 1 : name;
}

namespace {
// The book's small XML files about itself (container.xml, rights.xml, encryption.xml), read as
// they stream past, as the tree's walk read them, holding only what is read: they are as long
// as the book makes them (encryption.xml lists every file a scheme covers). Each element's
// children are visited only where they are read, so only a few elements are open at once.

// container.xml: the first rootfile, of its container's first rootfiles, that is a package
// (its media-type application/oebps-package+xml) and names its full-path.
struct ContainerStream : xml::XMLVisitor {
  int depth = 0;
  bool container = false, rootfiles = false, found = false;
  std::string fullPath;
  bool VisitEnter(const xml::XMLElement &element, const xml::XMLAttribute *) override
  {
    const char *name = localName(element.Name());
    depth++;
    bool enter = false;
    if (depth == 1) enter = container = strcmp(name, "container") == 0;
    else if (depth == 2 && !rootfiles && strcmp(name, "rootfiles") == 0) enter = rootfiles = true;
    else if (depth == 3 && !found && strcmp(name, "rootfile") == 0) {
      const char *type = element.Attribute("media-type"), *path = element.Attribute("full-path");
      if (type && strcmp(type, "application/oebps-package+xml") == 0 && path) {
        fullPath = path;
        found = true;
      }
    }
    return enter;
  }
  bool VisitExit(const xml::XMLElement &) override
  {
    depth--;
    return true;
  }
};

// The package's first title, within its first metadata element (or OEB 1.0's dc-metadata
// within that), given to piece as its text streams past, in pieces of about a kilobyte
// (xmlTree.cpp's TEXT_PIECE); the walk ends with it.
struct TitleStream : xml::XMLVisitor {
  const std::function<void(std::string_view)> &piece;
  int depth = 0, titleDepth = 0;
  bool found = false;
  explicit TitleStream(const std::function<void(std::string_view)> &piece) : piece(piece) {}
  bool VisitEnter(const xml::XMLElement &element, const xml::XMLAttribute *) override
  {
    const char *name = localName(element.Name());
    depth++;
    if (depth == 1) return strcmp(name, "package") == 0;
    if (depth == 2) return strcmp(name, "metadata") == 0;
    if (depth == 3 && strcasecmp(name, "dc-metadata") == 0) return true;
    if ((depth == 3 || depth == 4) && strcasecmp(name, "title") == 0) {
      found = true;
      titleDepth = depth;
      return true;
    }
    return false;
  }
  bool VisitExit(const xml::XMLElement &) override
  {
    // The title ends the walk, and so does the first metadata element without one.
    bool end = (found && depth == titleDepth) || depth == 2;
    depth--;
    return !end;
  }
  bool Visit(const xml::XMLText &text) override
  {
    if (found && depth == titleDepth) piece(text.Value());
    return true;
  }
};

// rights.xml: its root element's name.
struct RootNameStream : xml::XMLVisitor {
  bool seen = false;
  std::string name;
  bool VisitEnter(const xml::XMLElement &element, const xml::XMLAttribute *) override
  {
    if (!seen) name = element.Name(), seen = true;
    return false;
  }
};

// encryption.xml: each child of its root element, with its first EncryptionMethod's Algorithm
// and its first CipherData's first CipherReference's URI (either null when it has none), given
// to entry as the child closes.
struct EncryptionStream : xml::XMLVisitor {
  std::function<void(const char *algorithm, const char *uri)> entry;
  int depth = 0;
  bool method = false, cipher = false, inCipher = false, reference = false;
  bool hasAlgorithm = false, hasUri = false;
  std::string algorithm, uri;
  bool VisitEnter(const xml::XMLElement &element, const xml::XMLAttribute *) override
  {
    const char *name = localName(element.Name());
    depth++;
    if (depth == 1) return true;
    if (depth == 2) {
      method = cipher = inCipher = reference = hasAlgorithm = hasUri = false;
      return true;
    }
    if (depth == 3) {
      if (!method && strcmp(name, "EncryptionMethod") == 0) {
        method = true;
        if (const char *a = element.Attribute("Algorithm")) algorithm = a, hasAlgorithm = true;
      } else if (!cipher && strcmp(name, "CipherData") == 0) {
        cipher = inCipher = true;
        return true;
      }
      return false;
    }
    if (depth == 4 && inCipher && !reference && strcmp(name, "CipherReference") == 0) {
      reference = true;
      if (const char *u = element.Attribute("URI")) uri = u, hasUri = true;
    }
    return false;
  }
  bool VisitExit(const xml::XMLElement &) override
  {
    if (depth == 3) inCipher = false;
    if (depth == 2 && entry) entry(hasAlgorithm ? algorithm.c_str() : nullptr, hasUri ? uri.c_str() : nullptr);
    depth--;
    return true;
  }
};
}

// One of the book's files read through visitor as it streams; whether it was there and read
// whole, well formed.
static bool readStreamed(ZipFile &zip, const char *path, xml::XMLVisitor &visitor)
{
  std::unique_ptr<ByteSource> stream = zip.open_stream(path);
  if (!stream) return false;
  xml::XMLDocument doc;
  xml::XMLError result = doc.ParseVisiting(readByteSource, stream.get(), &visitor);
  throwIfShort(doc, result, path);
  return result == xml::XML_SUCCESS;
}

static bool findRootfile(ZipFile &zip, std::string &content_opf_file)
{
  ContainerStream container;
  if (!readStreamed(zip, "META-INF/container.xml", container))
  {
    ESP_LOGE(TAG, "Could not read META-INF/container.xml");
    return false;
  }
  if (!container.container)
  {
    ESP_LOGE(TAG, "Could not find container element in META-INF/container.xml");
    return false;
  }
  if (!container.rootfiles)
  {
    ESP_LOGE(TAG, "Could not find rootfiles element in META-INF/container.xml");
    return false;
  }
  if (!container.found)
  {
    ESP_LOGE(TAG, "Could not get path to content.opf file");
    return false;
  }
  content_opf_file = container.fullPath;
  return true;
}

// The package's children other than its metadata: the manifest and spine, read as a stream
// (OpfStream), and the guide and the like, unused. Of the metadata (and OEB 1.0's dc-metadata
// within it), only what is read is kept (a meta by its name or property), and at most
// METADATA_OF_A_NAME of each: kept whole, a publisher's description (often escaped HTML) was
// 15 KB in one book, which the X3 could not give in one piece, and a made-up book's 1,500
// creators and subjects kept it from opening. Over 960 books the most of any of these is 68
// metas (our Alice's, most of them for accessibility, unread), and 10 creators.
static constexpr int METADATA_OF_A_NAME = 64;
static bool metaRead(const xml::XMLElement &meta)
{
  static const char *const NAMES[] = {"cover", "calibre:title_sort", "calibre:series", "calibre:series_index"};
  static const char *const PROPERTIES[] = {"file-as", "role", "belongs-to-collection", "collection-type", "group-position"};
  const char *name = meta.Attribute("name"), *property = meta.Attribute("property");
  for (const char *n : NAMES)
    if (name && strcmp(name, n) == 0) return true;
  for (const char *p : PROPERTIES)
    if (property && strcmp(property, p) == 0) return true;
  return false;
}
static bool pruneOutsideMetadata(const xml::XMLElement &element)
{
  const xml::XMLNode *parent = element.Parent();
  const xml::XMLElement *parentElement = parent ? parent->ToElement() : nullptr;
  if (!parentElement) return false;
  const char *parentName = localName(parentElement->Name()), *name = localName(element.Name());
  if (strcmp(parentName, "package") == 0) return strcmp(name, "metadata") != 0;
  if (strcasecmp(parentName, "metadata") != 0 && strcasecmp(parentName, "dc-metadata") != 0) return false;
  static const char *const READ[] = {"title", "creator", "identifier", "language", "date", "dc-metadata"};
  bool read = strcasecmp(name, "meta") == 0 && metaRead(element);
  for (const char *r : READ) read = read || strcasecmp(name, r) == 0;
  if (!read) return true;
  // The element is in the tree already, its earlier siblings kept before it.
  int same = 0;
  for (const xml::XMLNode *n = parentElement->FirstChild(); n && n != &element; n = n->NextSibling())
    if (const xml::XMLElement *e = n->ToElement(); e && strcasecmp(localName(e->Name()), name) == 0) same++;
  return same >= METADATA_OF_A_NAME;
}

namespace {
// A package's manifest items, each an id and a path, kept while the package is read so the
// spine's ids can be given their paths: packed one after another in memory with PSRAM, else in
// a file on the card (MacKay's Information Theory lists over a thousand pictures, 60 KB, which
// the X3 could not give in one piece). An id is looked for from where the last was found, as
// the spine names the items mostly in the manifest's order.
struct Manifest {
  static constexpr const char *FILE_PATH = "/sdcard/book_data/index/manifest.tmp";
  std::string items;        // in memory: each id and path, each ended by a null
  FILE *file = nullptr;     // on the card, the same
  long length = 0, last = 0;
  bool any = false;
  std::string found;        // the path find gave last

  Manifest()
  {
    if (BOARD_PSRAM) return;
    mkdir("/sdcard/book_data", 0777);
    mkdir("/sdcard/book_data/index", 0777);
    file = fopen(FILE_PATH, "w+b");
  }
  ~Manifest()
  {
    if (!file) return;
    Memory::released(file, fclose);
    remove(FILE_PATH);
  }
  void add(const char *id, const std::string &href)
  {
    any = true;
    if (!file) {
      items.append(id).push_back(0);
      items.append(href).push_back(0);
      return;
    }
    fseek(file, length, SEEK_SET);
    size_t n = strlen(id) + 1;
    if (fwrite(id, 1, n, file) == n && fwrite(href.c_str(), 1, href.size() + 1, file) == href.size() + 1)
      length += (long)(n + href.size() + 1);
  }
  // The path of the item id, or null.
  const char *find(const char *id)
  {
    if (!file) {
      for (size_t at = 0; at < items.size();) {
        const char *itemId = items.c_str() + at;
        const char *href = itemId + strlen(itemId) + 1;
        if (strcmp(itemId, id) == 0) return href;
        at = href + strlen(href) + 1 - items.c_str();
      }
      return nullptr;
    }
    // From the item after the last found to the end, then from the start up to it.
    std::string itemId;
    for (int lap = 0; lap < 2; lap++) {
      long from = lap ? 0 : last, to = lap ? last : length;
      if (fseek(file, from, SEEK_SET) != 0) return nullptr;
      for (long at = from; at < to;) {
        itemId.clear();
        found.clear();
        int c;
        while ((c = getc(file)) > 0 && itemId.size() < 1024) itemId += (char)c;
        while ((c = getc(file)) > 0 && found.size() < 4096) found += (char)c;
        if (c < 0) return nullptr;
        at += (long)(itemId.size() + found.size() + 2);
        if (itemId == id) {
          last = at < length ? at : 0;
          return found.c_str();
        }
      }
    }
    return nullptr;
  }
};

// The spine's itemrefs in order, each its page-spread side and idref, until the manifest
// has found their paths: in memory with PSRAM, else in a file on the card beside the
// manifest's, so a long spine holds no block (How Not to Be Wrong's 212 idrefs were 5.5 KB,
// grown by doubling toward a page).
struct Spine {
  static constexpr const char *FILE_PATH = "/sdcard/book_data/index/spine.tmp";
  std::string items;        // in memory: each side, as a byte, then its idref, ended by a null
  FILE *file = nullptr;     // on the card, the same
  int count = 0;
  long at = 0;              // where next reads

  Spine()
  {
    if (BOARD_PSRAM) return;
    file = fopen(FILE_PATH, "w+b");   // Manifest made the folder
  }
  ~Spine()
  {
    if (!file) return;
    Memory::released(file, fclose);
    remove(FILE_PATH);
  }
  void add(const char *idref, uint8_t side)
  {
    count++;
    // The side is stored plus one, so no byte of an entry but its end is a null.
    char s = (char)(side + 1);
    if (!file) {
      items.push_back(s);
      items.append(idref).push_back(0);
      return;
    }
    size_t n = strlen(idref) + 1;
    if (fwrite(&s, 1, 1, file) != 1 || fwrite(idref, 1, n, file) != n) count--;
  }
  // Each in turn from the first: whether there was another.
  bool next(std::string &idref, uint8_t &side)
  {
    idref.clear();
    if (!file) {
      if (at >= (long)items.size()) return false;
      side = (uint8_t)(items[at] - 1);
      idref = items.c_str() + at + 1;
      at += 2 + (long)idref.size();
      return true;
    }
    if (at == 0 && fseek(file, 0, SEEK_SET) != 0) return false;
    int c = getc(file);
    if (c <= 0) return false;
    side = (uint8_t)(c - 1);
    while ((c = getc(file)) > 0 && idref.size() < 1024) idref += (char)c;
    at = 1;   // reading on from here
    return c == 0;
  }
};

// The manifest and spine of a package, read as they stream past rather than held as a tree:
// a manifest can list hundreds of files, at about 300 bytes each as elements with their
// attributes. Each item keeps its id and path (Manifest).
// Whether a manifest item is a font: by its media type (the EPUB core types, font/* and
// application/font-*, and the older application/x-font-* and vnd.ms-opentype), or, as books
// often mislabel them, by its extension.
static bool isFontItem(const char *mediaType, const std::string &href)
{
  if (mediaType && (strncmp(mediaType, "font/", 5) == 0 || strncmp(mediaType, "application/font-", 17) == 0 ||
                    strncmp(mediaType, "application/x-font", 18) == 0 || strcmp(mediaType, "application/vnd.ms-opentype") == 0))
    return true;
  size_t dot = href.find_last_of('.');
  if (dot == std::string::npos) return false;
  std::string extension = href.substr(dot + 1);
  for (char &c : extension) c = tolower((unsigned char)c);
  return extension == "ttf" || extension == "otf" || extension == "woff" || extension == "woff2";
}

// attributes. Each item keeps its id and path (Manifest).
struct OpfStream : xml::XMLVisitor {
  std::string base;          // the package's folder, which its paths are relative to
  const char *coverId;       // the cover's item, from the metadata
  std::vector<const char *> path;  // the open elements' local names, alive while they are open
  Manifest items;            // each item's id and path
  Spine spine;               // each itemref's idref and page-spread side
  std::string toc;           // the spine's toc attribute
  std::string cover, nav, ncxByMediaType;
  std::vector<std::string> styleSheets;   // its CSS files, for a board without PSRAM to cache
  std::vector<std::string> fonts;         // its fonts, for a board without PSRAM that uses them
  bool pictures = false;     // whether its pictures go to the book's table to be measured

  bool VisitEnter(const xml::XMLElement &element, const xml::XMLAttribute *) override
  {
    const char *name = localName(element.Name());
    const char *parent = path.empty() ? "" : path.back();
    path.push_back(name);
    if (path.size() == 1) return true;   // the package
    if (strcmp(parent, "package") == 0) {
      if (strcmp(name, "spine") == 0 && element.Attribute("toc")) toc = element.Attribute("toc");
      return strcmp(name, "manifest") == 0 || strcmp(name, "spine") == 0;
    }
    if (strcmp(parent, "manifest") == 0 && strcmp(name, "item") == 0) {
      const char *id = element.Attribute("id");
      std::string href = base + decodePercent20(element.Attribute("href"));
      if (id) {
        items.add(id, href);
        if (coverId && strcmp(id, coverId) == 0) cover = href;
      }
      // EPUB 2 names the NCX in the spine's toc attribute, which many books omit. Without
      // it, the NCX is found by its media type.
      const char *mediaType = element.Attribute("media-type");
      if (mediaType && strcmp(mediaType, "application/x-dtbncx+xml") == 0 && ncxByMediaType.empty()) ncxByMediaType = href;
      if (!BOARD_PSRAM && mediaType && strcmp(mediaType, "text/css") == 0) styleSheets.push_back(href);
      if (!BOARD_PSRAM && BOARD_CARD_FONTS && isFontItem(mediaType, href)) fonts.push_back(href);
      if (pictures) PictureSizes::shared().add(href);
      // The properties attribute is a space-separated list, such as "nav scripted".
      if (const char *value = element.Attribute("properties")) {
        std::string properties = std::string(" ") + value + " ";
        if (properties.find(" nav ") != std::string::npos) nav = href;
      }
    } else if (strcmp(parent, "spine") == 0 && strcmp(name, "itemref") == 0) {
      if (const char *idref = element.Attribute("idref")) {
        const char *value = element.Attribute("properties");
        std::string properties = std::string(" ") + (value ? value : "") + " ";
        spine.add(idref, properties.find("page-spread-left ") != std::string::npos    ? 1
                         : properties.find("page-spread-right ") != std::string::npos ? 2
                                                                                       : 0);
      }
    }
    return false;
  }
  bool VisitExit(const xml::XMLElement &) override
  {
    path.pop_back();
    return true;
  }
  // The path of the item id, or null; good until the next.
  const char *find(const char *id) { return items.find(id); }
};
}

namespace {
// An NCX's navMap read as it streams past, each navPoint an entry of the table of contents in
// the order a walk of the tree takes them, numbered when its start tag is read and given to the
// sink once its label and content are read, at its first navPoint within or at its end: its
// title, the first text of its first navLabel's first text element; its target, its first
// content's src. Only the open navPoints' text is held.
struct NcxStream : xml::XMLVisitor {
  enum Kind { OTHER, NCX, NAVMAP, NAVPOINT, NAVLABEL, TEXT };
  struct Open {
    Kind kind;
    int entry;              // a navPoint's entry
    int depth;              // a navPoint's, from 0 at the navMap's
    bool label, content;    // a navPoint's first navLabel and content seen; a navLabel's text
    bool first;             // a text element's first child seen
    bool given;             // a navPoint given to the sink
    std::string title, href, anchor;
  };
  TocSink &sink;
  std::string base;
  std::vector<Open> open;
  int entries = 0;
  bool ncxSeen = false, navMapSeen = false;

  NcxStream(TocSink &sink, const std::string &base) : sink(sink), base(base) {}

  Open *top() { return open.empty() ? nullptr : &open.back(); }

  void give(Open &point)
  {
    if (point.given) return;
    point.given = true;
    sink.entry(point.entry, point.depth, point.title, point.href.empty() ? base : point.href, point.anchor);
  }

  // The text element's first child, whatever it is, names the entry, as Value() would.
  void titled(const char *value)
  {
    Open *t = top();
    if (!t || t->kind != TEXT || t->first) return;
    t->first = true;
    for (size_t i = open.size(); i-- > 0;)
      if (open[i].kind == NAVPOINT) {
        open[i].title = value ? value : "";
        break;
      }
  }

  bool VisitEnter(const xml::XMLElement &element, const xml::XMLAttribute *) override
  {
    const char *name = localName(element.Name());
    titled(element.Name());
    Open *parent = top();
    Kind kind = OTHER;
    Open made = { OTHER, -1, 0, false, false, false, false, {}, {}, {} };
    if (!parent) {
      if (strcmp(name, "ncx") == 0 && !ncxSeen) kind = NCX, ncxSeen = true;
    } else if (parent->kind == NCX) {
      if (strcmp(name, "navMap") == 0 && !navMapSeen) kind = NAVMAP, navMapSeen = true;
    } else if (parent->kind == NAVMAP || parent->kind == NAVPOINT) {
      if (strcmp(name, "navPoint") == 0) {
        kind = NAVPOINT;
        // The entry it is within is given first, as the walk numbers them.
        if (parent->kind == NAVPOINT) give(*parent);
        made.depth = parent->kind == NAVPOINT ? parent->depth + 1 : 0;
        made.entry = entries++;
      } else if (parent->kind == NAVPOINT && strcmp(name, "navLabel") == 0 && !parent->label) {
        parent->label = true;
        kind = NAVLABEL;
      } else if (parent->kind == NAVPOINT && strcmp(name, "content") == 0 && !parent->content) {
        parent->content = true;
        // Split the target on # into its file and anchor.
        std::string href = base + decodePercent20(element.Attribute("src"));
        size_t pos = href.find('#');
        if (pos != std::string::npos) {
          parent->anchor = href.substr(pos + 1);
          href.resize(pos);
        }
        parent->href = href;
      }
    } else if (parent->kind == NAVLABEL) {
      if (strcmp(name, "text") == 0 && !parent->label) {
        parent->label = true;
        kind = TEXT;
      }
    }
    made.kind = kind;
    open.push_back(made);
    return kind != OTHER;
  }
  bool VisitExit(const xml::XMLElement &) override
  {
    if (open.back().kind == NAVPOINT) give(open.back());
    open.pop_back();
    return true;
  }
  bool Visit(const xml::XMLText &text) override
  {
    titled(text.Value());
    return true;
  }
  bool Visit(const xml::XMLComment &comment) override
  {
    titled(comment.Value());
    return true;
  }
};

// An EPUB 3 navigation document read as it streams past, as the tree's walk read it: in the
// html element's first body, each nav that is its child and whose epub:type is "toc", its
// first ol's li children, each with its first a (its title, the a's first child if that is
// text; its target, its href) and the li children of its first ol, a level deeper. An entry
// is numbered and given once its a is read, at the li's first ol or at its end. A toc nav
// with no ol ends the walk, as it did, a failure. Only the open elements are held.
struct NavStream : xml::XMLVisitor {
  enum Kind { OTHER, HTML, BODY, NAV, OL, LI, A };
  struct Open {
    Kind kind;
    int depth;                // an ol's or li's, from 0 at a nav's ol
    bool body, ol, a, first;  // its first body, ol, or a seen; an a's first child seen
    bool given;               // an li's entry given (or it has none)
    bool hasHref;
    std::string title, href;
  };
  TocSink &sink;
  std::string base;           // the nav document's folder
  std::vector<Open> open;
  int entries = 0;
  bool htmlSeen = false, bodyFound = false, failed = false;

  NavStream(TocSink &sink, const std::string &base) : sink(sink), base(base) {}

  Open *top() { return open.empty() ? nullptr : &open.back(); }

  void give(Open &li)
  {
    if (li.given) return;
    li.given = true;
    if (!li.a) {
      ESP_LOGE(TAG, "Missing a element in nav li");
      return;
    }
    if (!li.hasHref) {
      ESP_LOGE(TAG, "Missing href in nav a element");
      return;
    }
    // Split the target on # into its file and anchor.
    std::string src = decodePercent20(li.href.c_str()), anchor;
    size_t pos = src.find('#');
    if (pos != std::string::npos) {
      anchor = src.substr(pos + 1);
      src.resize(pos);
    }
    sink.entry(entries++, li.depth, li.title, normalise_path(base + src), anchor);
  }

  // An a's first child names its entry, if it is text (GetText).
  void first(const char *text)
  {
    Open *t = top();
    if (!t || t->kind != A || t->first) return;
    t->first = true;
    if (text) open[open.size() - 2].title = text;
  }

  bool VisitEnter(const xml::XMLElement &element, const xml::XMLAttribute *) override
  {
    const char *name = localName(element.Name());
    first(nullptr);
    Open *parent = top();
    Open made = { OTHER, 0, false, false, false, false, false, false, {}, {} };
    if (failed) {
    } else if (!parent) {
      if (strcmp(name, "html") == 0 && !htmlSeen) made.kind = HTML, htmlSeen = true;
    } else if (parent->kind == HTML) {
      if (strcmp(name, "body") == 0 && !parent->body) made.kind = BODY, parent->body = bodyFound = true;
    } else if (parent->kind == BODY) {
      const char *type = element.Attribute("epub:type");
      if (strcmp(name, "nav") == 0 && type && strcmp(type, "toc") == 0) made.kind = NAV;
    } else if (parent->kind == NAV || parent->kind == LI) {
      if (strcmp(name, "ol") == 0 && !parent->ol) {
        parent->ol = true;
        made.kind = OL;
        // The entry it is within is given first, as the walk numbers them.
        if (parent->kind == LI) give(*parent);
        made.depth = parent->kind == LI ? parent->depth + 1 : 0;
      } else if (parent->kind == LI && strcmp(name, "a") == 0 && !parent->a) {
        parent->a = true;
        made.kind = A;
        if (const char *href = element.Attribute("href")) parent->href = href, parent->hasHref = true;
      }
    } else if (parent->kind == OL) {
      if (strcmp(name, "li") == 0) made.kind = LI, made.depth = parent->depth;
    }
    open.push_back(made);
    return made.kind != OTHER;
  }
  bool VisitExit(const xml::XMLElement &) override
  {
    Open &closed = open.back();
    if (closed.kind == LI) give(closed);
    if (closed.kind == NAV && !closed.ol) {
      ESP_LOGE(TAG, "Could not find ol child in nav");
      failed = true;
    }
    open.pop_back();
    return true;
  }
  bool Visit(const xml::XMLText &text) override
  {
    first(text.Value());
    return true;
  }
  bool Visit(const xml::XMLComment &) override
  {
    first(nullptr);
    return true;
  }
};
}

bool EpubParser::streamTitle(const std::function<void(std::string_view)> &piece)
{
  // Its inflating takes its windows from the frame, as load's does.
  FrameLoan loan;
  std::string content_opf_file;
  if (!find_content_opf_file(content_opf_file)) return false;
  TitleStream title(piece);
  readStreamed(zip, content_opf_file.c_str(), title);
  return title.found;
}

bool EpubParser::parse_content_opf(std::string &content_opf_file)
{
  // Read twice from one stream: its metadata as a tree, then its manifest and spine as they
  // stream past (OpfStream). A small package is inflated once, and read again from memory.
  std::unique_ptr<ByteSource> stream = zip.open_stream(content_opf_file.c_str());
  if (!stream)
  {
    ESP_LOGE(TAG, "Could not find %s", content_opf_file.c_str());
    return false;
  }
  xml::XMLDocument doc;
  xml::XMLError result = doc.Parse(readByteSource, stream.get(), pruneOutsideMetadata);
  if (result != xml::XML_SUCCESS)
  {
    throwIfShort(doc, result, "content.opf");
    ESP_LOGE(TAG, "Error parsing content.opf - %s", doc.ErrorIDToName(result));
    return false;
  }
  auto package = doc.FirstChildElementIgnoreNamespace("package");
  if (!package)
  {
    ESP_LOGE(TAG, "Could not find package element in content.opf");
    return false;
  }
  // get the metadata - title and cover image
  auto metadata = package->FirstChildElementIgnoreNamespace("metadata");
  if (!metadata)
  {
    ESP_LOGE(TAG, "Missing metadata");
    return false;
  }
  auto titles = dublinCore(package, "title");
  const char *titleText = titles.empty() ? nullptr : titles[0]->GetText();
  if (!titleText)
  {
    ESP_LOGE(TAG, "Missing title");
    m_title = std::string(m_path);
  }
  else m_title = Book::heldTitle(titleText);

  // Find the identifiers that key obfuscated fonts: the one the package names unique (or
  // else the first), and the first urn:uuid one.
  m_uniqueIdentifier.clear();
  m_uuid.clear();
  const char *uniqueId = package->Attribute("unique-identifier");
  for (auto identifier : dublinCore(package, "identifier"))
  {
    const char *text = identifier->GetText(), *id = identifier->Attribute("id");
    if (!text) continue;
    if (m_uniqueIdentifier.empty() || (uniqueId && id && strcmp(id, uniqueId) == 0)) m_uniqueIdentifier = text;
    if (strncasecmp(text, "urn:uuid:", 9) == 0 && m_uuid.empty()) m_uuid = text + 9;
  }

  // Find the title as the book says it sorts. That is the EPUB 2 file-as attribute, an
  // EPUB 3 file-as meta refining the title, or Calibre's title_sort.
  m_sortTitle.clear();
  m_sortAuthor.clear();
  if (!titles.empty())
  {
    const char *fileAs = opfAttribute(titles[0], "file-as");
    if (fileAs) m_sortTitle = Book::heldTitle(fileAs);
    const char *id = titles[0]->Attribute("id");
    for (auto meta = metadata->FirstChildElementIgnoreNamespace("meta"); meta && m_sortTitle.empty(); meta = meta->NextSiblingElementIgnoreNamespace("meta"))
    {
      const char *name = meta->Attribute("name"), *content = meta->Attribute("content");
      const char *refines = meta->Attribute("refines"), *property = meta->Attribute("property");
      if (name && content && strcmp(name, "calibre:title_sort") == 0) m_sortTitle = Book::heldTitle(content);
      else if (id && refines && property && refines[0] == '#' && strcmp(refines + 1, id) == 0 &&
               strcmp(property, "file-as") == 0 && meta->GetText()) m_sortTitle = Book::heldTitle(meta->GetText());
    }
  }
  
  // The book's series and its place in it: Calibre's series metas, else EPUB 3's
  // belongs-to-collection, when refined as a series (or not refined at all) and given a
  // group-position.
  m_series.clear();
  m_seriesIndex = 0;
  for (auto meta = metadata->FirstChildElementIgnoreNamespace("meta"); meta; meta = meta->NextSiblingElementIgnoreNamespace("meta"))
  {
    const char *name = meta->Attribute("name"), *content = meta->Attribute("content");
    if (name && content && strcmp(name, "calibre:series") == 0) m_series = content;
    else if (name && content && strcmp(name, "calibre:series_index") == 0) m_seriesIndex = strtof(content, nullptr);
  }
  for (auto meta = metadata->FirstChildElementIgnoreNamespace("meta"); meta && m_series.empty(); meta = meta->NextSiblingElementIgnoreNamespace("meta"))
  {
    const char *property = meta->Attribute("property"), *id = meta->Attribute("id");
    if (!property || strcmp(property, "belongs-to-collection") != 0 || !meta->GetText()) continue;
    std::string kind;
    float position = 0;
    for (auto refine = metadata->FirstChildElementIgnoreNamespace("meta"); refine && id; refine = refine->NextSiblingElementIgnoreNamespace("meta"))
    {
      const char *refines = refine->Attribute("refines"), *what = refine->Attribute("property");
      if (!refines || refines[0] != '#' || strcmp(refines + 1, id) != 0 || !what || !refine->GetText()) continue;
      if (strcmp(what, "collection-type") == 0) kind = refine->GetText();
      else if (strcmp(what, "group-position") == 0) position = strtof(refine->GetText(), nullptr);
    }
    if (!kind.empty() && kind != "series") continue;
    m_series = meta->GetText();
    m_seriesIndex = position;
  }

  // The book's language, for hyphenation; its first dc:language.
  auto languages = dublinCore(package, "language");
  m_language = !languages.empty() && languages[0]->GetText() ? Hyphenator::languageId(languages[0]->GetText()) : -1;

  m_published = publicationDate(dublinCore(package, "date"));

  auto creators = dublinCore(package, "creator");

  if (creators.empty())
  {
      ESP_LOGE(TAG, "Missing author");
      // TRANSLATORS: the author of a book that names none, which names its group in the
      // library sorted by author.
      m_author = std::string(N_("unknown author"));
  }
  else
  {
      auto creator = creators[0];
      bool authorFound = false;

      for (auto current : creators)
      {
          if (authorFound) break;
          const char* id = current->Attribute("id");
          if (!id) continue;

          for (auto meta = metadata->FirstChildElementIgnoreNamespace("meta"); meta; meta = meta->NextSiblingElementIgnoreNamespace("meta"))
          {
              const char* refines = meta->Attribute("refines");
              const char* property = meta->Attribute("property");
              const char* role = meta->GetText();

              if (refines && property && role &&
                  std::string(refines) == std::string("#") + id &&
                  std::string(property) == "role" &&
                  std::string(role) == "aut")
              {
                  creator = current;
                  authorFound = true;
                  break;
              }
          }
      }

      m_author = creator->GetText() ? creator->GetText() : N_("unknown author");

      // Find the author as the book says it sorts, surname first. That is the EPUB 2
      // file-as attribute, or an EPUB 3 file-as meta refining the creator.
      m_sortAuthor.clear();
      const char *fileAs = opfAttribute(creator, "file-as");
      if (fileAs) m_sortAuthor = fileAs;
      const char *id = creator->Attribute("id");
      for (auto meta = metadata->FirstChildElementIgnoreNamespace("meta"); meta && id && m_sortAuthor.empty(); meta = meta->NextSiblingElementIgnoreNamespace("meta"))
      {
          const char *refines = meta->Attribute("refines"), *property = meta->Attribute("property");
          if (refines && property && refines[0] == '#' && strcmp(refines + 1, id) == 0 &&
              strcmp(property, "file-as") == 0 && meta->GetText()) m_sortAuthor = meta->GetText();
      }
  }


  auto cover = metadata->FirstChildElementIgnoreNamespace("meta");
while (cover)
{
    const char* nameAttr = cover->Attribute("name");
    
    // If this tag has a 'name' attribute AND it is 'cover', we found it!
    if (nameAttr && strcmp(nameAttr, "cover") == 0) {
        break; 
    }
    
    // Otherwise, keep looking at the next sibling
    cover = cover->NextSiblingElementIgnoreNamespace("meta");
}
  if (!cover)
  {
    ESP_LOGI(TAG, "Missing cover");
  }
  auto cover_item = cover ? cover->Attribute("content") : nullptr;
  // The library's listing needs the metadata alone: a technical book's manifest, hundreds of
  // pictures, gathered its items' names into a string larger than the X3 could give.
  if (metadataOnly) return true;
  // The manifest gives the names of the files, and the spine their order. Both are read as
  // a stream, a second reading of the package, as the tree above was read without them.
  OpfStream opf;
  opf.base = m_base_path;
  opf.coverId = cover_item;
  // Its pictures' sizes, from the card when this file of the book was opened before.
  opf.pictures = !PictureSizes::shared().open(m_path);
  if (!stream->seek(0))
  {
    ESP_LOGE(TAG, "Could not read %s again", content_opf_file.c_str());
    return false;
  }
  xml::XMLDocument streamed;
  result = streamed.ParseVisiting(readByteSource, stream.get(), &opf);
  stream.reset();
  if (result != xml::XML_SUCCESS)
  {
    throwIfShort(streamed, result, "content.opf's manifest");
    ESP_LOGE(TAG, "Error reading content.opf's manifest - %s", streamed.ErrorIDToName(result));
    return false;
  }
  if (!opf.items.any)
  {
    ESP_LOGE(TAG, "Missing manifest");
    return false;
  }
  m_cover_image_item = opf.cover;
  m_styleSheetItems = std::move(opf.styleSheets);
  m_fontItems = std::move(opf.fonts);
  if (!opf.nav.empty()) m_nav_item = opf.nav;
  if (!opf.toc.empty())
  {
    if (const char *href = opf.find(opf.toc.c_str())) m_toc_ncx_item = href;
  }
  if (m_toc_ncx_item.empty())
  {
    m_toc_ncx_item = opf.ncxByMediaType;
  }
  // The spine, its files found in the manifest: written to the book's index (on the card
  // without PSRAM, unless the book is only being listed), the table of contents after it.
  m_index.begin(m_path, opf.spine.count, metadataOnly);
  std::string id;
  uint8_t side;
  while (opf.spine.next(id, side))
    if (const char *href = opf.find(id.c_str())) m_index.addSpine(href, side);
  if (!opf.spine.count)
  {
    ESP_LOGE(TAG, "Missing spine");
    return false;
  }
  return true;
}

bool EpubParser::parse_toc_ncx_file(TocSink &sink)
{
    // The ncx file should have been specified in the content.opf file
    if (m_toc_ncx_item.empty())
    {
        ESP_LOGE(TAG, "No ncx file specified");
        return false;
    }

    ESP_LOGI(TAG, "toc path: %s\n", m_toc_ncx_item.c_str());

    // Read as a stream (NcxStream): a long table of contents, as a tree, held too much.
    NcxStream ncx(sink, m_base_path);
    std::unique_ptr<ByteSource> stream = zip.open_stream(m_toc_ncx_item.c_str());
    if (!stream)
    {
        ESP_LOGE(TAG, "Could not find %s", m_toc_ncx_item.c_str());
        return false;
    }
    xml::XMLDocument doc;
    xml::XMLError result = doc.ParseVisiting(readByteSource, stream.get(), &ncx);
    if (result != xml::XML_SUCCESS)
    {
        throwIfShort(doc, result, "the table of contents");
        ESP_LOGE(TAG, "Error parsing toc %s", doc.ErrorIDToName(result));
        return false;   // what it gave is dropped (load)
    }
    if (!ncx.ncxSeen)
    {
        ESP_LOGE(TAG, "Could not find first child ncx in toc");
        return false;
    }
    if (!ncx.navMapSeen)
    {
        ESP_LOGE(TAG, "Could not find navMap child in ncx");
        return false;
    }
    return true;
}

bool EpubParser::parse_nav_file(TocSink &sink)
{
    // The nav file should have been specified in the content.opf file
    if (m_nav_item.empty())
    {
        ESP_LOGE(TAG, "No nav file specified");
        return false;
    }

    ESP_LOGI(TAG, "nav path: %s\n", m_nav_item.c_str());

    // Read as a stream (NavStream), as the NCX is: a long table of contents, as a tree, held
    // too much.
    NavStream nav(sink, m_nav_item.substr(0, m_nav_item.find_last_of('/') + 1));
    std::unique_ptr<ByteSource> stream = zip.open_stream(m_nav_item.c_str());
    if (!stream)
    {
        ESP_LOGE(TAG, "Could not find %s", m_nav_item.c_str());
        return false;
    }
    xml::XMLDocument doc;
    xml::XMLError result = doc.ParseVisiting(readByteSource, stream.get(), &nav);
    if (result != xml::XML_SUCCESS)
    {
        throwIfShort(doc, result, "the table of contents");
        ESP_LOGE(TAG, "Error parsing toc %s", doc.ErrorIDToName(result));
        return false;   // what it gave is dropped (load)
    }
    if (!nav.htmlSeen)
    {
        ESP_LOGE(TAG, "Could not find first child html in toc");
        return false;
    }
    if (!nav.bodyFound)
    {
        ESP_LOGE(TAG, "Could not find body child in html");
        return false;
    }
    return !nav.failed;
}

EpubParser::EpubParser(const std::string &path)
    : FileParser(path),
      m_path(path),zip(m_path.c_str())
{
}

// load in the meta data for the epub file
// Whether the book's text is under DRM. The EPUB container lists encrypted files in
// META-INF/encryption.xml, each with its
// algorithm. The IDPF and Adobe font obfuscation schemes only scramble fonts; any other
// algorithm applied to a document of the spine is DRM, which the reader cannot undo.
bool EpubParser::content_encrypted()
{
  // OCF reserves META-INF/rights.xml for DRM information. Kobo marks the books it sells
  // with a rights.xml of its own at the archive's top, whose root element is <kdrm>, and
  // encrypts their text without listing it in encryption.xml; but a book can carry the
  // mark with its text in the clear. So a Kobo book counts as encrypted when its first
  // document of the spine does not begin as XML does, with "<" (after a byte order mark
  // or white space).
  if (zip.has_file("META-INF/rights.xml")) return true;
  if (zip.has_file("rights.xml") && m_index.spineCount() > 0) {
    RootNameStream root;
    bool kobo = readStreamed(zip, "rights.xml", root) && root.seen && root.name == "kdrm";
    if (kobo) {
      // Its first bytes alone, streamed: the document read whole was as large as the chapter.
      std::string first = normalise_path(m_index.href(0));
      std::unique_ptr<ByteSource> stream = zip.open_stream(first.c_str());
      uint8_t text[64];
      bool xml = false, decided = false;
      for (size_t read = 0; stream && !decided && read < 4096;) {
        size_t length = stream->read(text, sizeof text), i = 0;
        if (!length) break;
        if (read == 0 && length >= 3 && text[0] == 0xEF && text[1] == 0xBB && text[2] == 0xBF) i = 3;
        while (i < length && isspace(text[i])) i++;
        if (i < length) {
          xml = text[i] == '<';
          decided = true;
        }
        read += length;
      }
      if (!xml) return true;
    }
  }
  if (!zip.has_file("META-INF/encryption.xml")) return false;
  bool encrypted = false;
  EncryptionStream entries;
  entries.entry = [&](const char *algorithm, const char *uri) {
    if (encrypted || !algorithm || !uri || strcmp(algorithm, "http://www.idpf.org/2008/embedding") == 0 ||
        strcmp(algorithm, "http://ns.adobe.com/pdf/enc#RC") == 0)
      return;
    std::string path = normalise_path(decodePercent20(uri));
    for (int i = 0; i < m_index.spineCount() && !encrypted; i++)
      if (normalise_path(m_index.href(i)) == path) encrypted = true;
  };
  // An entry read before the file turns out malformed counts for nothing, as before.
  return readStreamed(zip, "META-INF/encryption.xml", entries) && encrypted;
}

bool EpubParser::load(Book *activeBook)
{
  Memory::NoAllocation noAllocation("parse");
  ESP_LOGI(TAG, "loading EPUB: %s", m_path.c_str());
  // Nothing is drawn while the package and table of contents are read: their inflating
  // takes its windows from the frame on a board without PSRAM.
  FrameLoan loan;
#if defined(DIPTYX_X3_HARDWARE)
  { extern void heapCensus(const char *); heapCensus("load"); }   // TEMPORARY
#endif
  // Read for the library's listing, the book being read keeps its fonts and patterns.
  if (!metadataOnly) {
    FontHandler &fonts = Device::getInstance().renderer->fontHandler;
    fonts.useBook(m_path);
    // This book's fonts are written out as they are needed, by this parser, on a board that
    // uses books' fonts (board.h); elsewhere the book's families resolve by their kinds.
    if (BOARD_CARD_FONTS)
      fonts.offerBookFonts(this, [this](const std::string &path, int &fontClass) { return cache_font(path, fontClass); });
    Hyphenator::forget(); // the patterns of the books before; this one's load as its text needs them
  }
  ESP_LOGI(TAG, "memory: %u internal, %u PSRAM free, largest block %u",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_free_size(MALLOC_CAP_CONTENT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_CONTENT));
  this->activeBook = activeBook;
  // Without PSRAM, the book being read keeps its pages' starts in a file on the card, under the
  // settings they are laid out with now.
  if (!BOARD_PSRAM && !metadataOnly && activeBook && !activeBook->pageStarts.kept())
    activeBook->pageStarts.attach(*activeBook, Book::StartsFile::keyFor(*activeBook, activeBook->getCurrentRenderSettings()));
  std::string content_opf_file;
  if (!find_content_opf_file(content_opf_file))
  {
    return false;
  }
  // get the base path for the content
  m_base_path = content_opf_file.substr(0, content_opf_file.find_last_of('/') + 1);
  if (!parse_content_opf(content_opf_file))
  {
    return false;
  }
  if (m_index.spineCount() == 0 && !metadataOnly)   // not read for the listing
  {
    ESP_LOGE(TAG, "Empty spine");
    return false;
  }
  if (content_encrypted())
  {
    ESP_LOGE(TAG, "The book's text is encrypted: %s", m_path.c_str());
    activeBook->parseError = _("It is protected by DRM, which the reader cannot remove.");
    return false;
  }
  // The table of contents is only used for navigation, so a book without a usable one
  // still opens, with an empty chapter list.
  bool tocParsed = metadataOnly;   // not wanted for the library's listing
  m_index.clearToc();
  m_tocTitlesFirst = -1;
  m_tocTitles.clear();
  m_tocSource = TocSource::None;
  // Each entry kept as its record (TocRecord); the titles are read again for those shown.
  struct RecordSink : TocSink {
    EpubParser &book;
    explicit RecordSink(EpubParser &book) : book(book) {}
    void entry(int, int depth, const std::string &, const std::string &href, const std::string &anchor) override
    {
      TocRecord record;
      record.chapter = (int16_t)book.spineIndexOf(href);
      record.depth = (uint8_t)std::min(depth, 255);
      record.anchored = !anchor.empty();
      record.anchorHash = anchor.empty() ? 0 : TocAnchors::hash(anchor);
      book.m_index.addToc(record);
    }
  } records(*this);
  if (!tocParsed && !m_toc_ncx_item.empty())
  {
    tocParsed = parse_toc_ncx_file(records);
    if (tocParsed) m_tocSource = TocSource::Ncx;
  }
  if (!tocParsed && !m_nav_item.empty())
  {
    m_index.clearToc();
    tocParsed = parse_nav_file(records);
    if (tocParsed) m_tocSource = TocSource::Nav;
  }
  if (!tocParsed)
  {
    m_index.clearToc();
    ESP_LOGW(TAG, "No usable table of contents in %s", m_path.c_str());
  }
  m_index.finish();
  activeBook->author = get_author();
  activeBook->title = get_title();
  activeBook->sortTitle = m_sortTitle;
  activeBook->sortAuthor = m_sortAuthor;
  activeBook->sortTitleRead = true;
  activeBook->series = m_series;
  activeBook->seriesIndex = m_seriesIndex;
  activeBook->seriesRead = true;
  activeBook->published = m_published;
  activeBook->metadataVersion = Book::METADATA_VERSION;
  activeBook->path = get_path();
  // Each picture of the manifest measured once, while nothing is drawn and the frame is lent
  // for the inflating, so no layout reads a header (pictureSizes.h).
  if (!metadataOnly)
  {
    PictureSizes::shared().measure([this](const std::string &path, int &width, int &height) {
      // A deflated picture inflated onto the card now too, while the frame is lent for the
      // window, so its master is decoded from a file: inflated later, under a compile, its
      // window came from the pools, a second window beside a PNG's own.
      if (!BOARD_PSRAM) zip.cache_item(path.c_str());
      Image image(path, m_path);
      image.zip = &zip;
      try {
        image.readSize();
      } catch (const std::bad_alloc &) {
        return false;
      }
      width = image.imageWidth;
      height = image.imageHeight;
      return true;
    });
  }
  // Without PSRAM, the chapters and style sheets are inflated onto the card now, while the
  // frame is lent for the window, so laying them out later reads them as files
  // (ZipFile::cache_item). Once a book's are there, this only finds them.
  if (!BOARD_PSRAM && !metadataOnly)
  {
    int64_t from = esp_timer_get_time();
    int cached = 0;
    for (int i = 0; i < m_index.spineCount(); i++) cached += zip.cache_item(m_index.href(i).c_str());
    for (const auto &sheet : m_styleSheetItems) cached += zip.cache_item(sheet.c_str());
    std::vector<std::string>().swap(m_styleSheetItems);
    // The book's fonts unpacked into the font cache now too: unpacked as a face was first
    // needed, inside a chapter, a font's window of up to 32 KB came from the pools beside the
    // chapter reader's, and was refused (Gut's four fonts, on the X3 with books' fonts).
    int fontClass;
    for (const auto &font : m_fontItems) cache_font(font, fontClass);
    std::vector<std::string>().swap(m_fontItems);
    ESP_LOGI(TAG, "%d chapters inflated on the card, in %lld ms", cached, (long long)((esp_timer_get_time() - from) / 1000));
  }
  return true;
}

int EpubParser::getCurrentPageInChapter(int currentPage)
{
  int pageCounter = currentPage;
  int chapters = std::min(get_spine_items_count(), (int)activeBook->chapterPageCounts.size());
  for(int i = 0;i<chapters;i++)
  {
        if(pageCounter<activeBook->chapterPageCounts[i]) return pageCounter;
        pageCounter-= activeBook->chapterPageCounts[i];
  }
  return 0;
}

std::string EpubParser::getPath() {
  return get_path();
}

std::string EpubParser::getCoverImagePath() {
  return get_cover_image_item();
}

int EpubParser::getCurrentChapter(int currentPage)
{
    int pageCounter = currentPage;
    int chapters = std::min(get_spine_items_count(), (int)activeBook->chapterPageCounts.size());
    for(int i = 0;i<chapters;i++)
    {
        pageCounter-= activeBook->chapterPageCounts[i];
        if(pageCounter<0) return i;
    }
    return 0;
}

int EpubParser::chapterStartSide(int chapter)
{
    if (Device::getInstance().renderSettings.chapterStart == CHAPTERS_NEW_SPREAD) return 0;
    return getCurrentPageAbsolute(chapter, 0) & 1;
}

int EpubParser::chapterLastPage(int chapter)
{
    return chapter >= 0 && chapter < (int)activeBook->chapterLastPages.size() ? activeBook->chapterLastPages[chapter] : -1;
}

bool EpubParser::drawFromPageStarts = true;

// Spreads drawn: a hit is one laid out from its left page's recorded start; a miss, from an
// earlier page's or the chapter's, its "pages skipped" the pages laid out to reach it. "Chapter
// text parsed" counts each spread's reading of its chapter, with the bytes read.
static CacheStats::Counter spreadStartStats("spread starts"), skippedStats("pages laid out to reach a spread"),
    parsedStats("chapter text parsed");

// Spreads laid out from a resume point (hits), or, with a page start to lay out from, from the
// chapter's start (misses).
static CacheStats::Counter resumeStats("spreads resumed partway");
bool EpubParser::useResumes = true;

long EpubParser::ResumeReader::read(void *reader, char *buffer, size_t size)
{
  ResumeReader &r = *static_cast<ResumeReader *>(reader);
  // The text up to the body.
  if (r.given < r.resume->bodyOffset) {
    long n = ChapterReader::read(r.text, buffer, (size_t)std::min<long long>(size, r.resume->bodyOffset - r.given));
    if (n > 0) r.given += n;
    return n;
  }
  // The chapter's body begins where the point says, with the start tag its reopening text
  // begins with, or the point was found in another text of the chapter (its compiled copy
  // and the book's own differ, and resume points are kept in the book's record), and the
  // reading fails here, before it resumes, so it is laid out from the chapter's start. The
  // bytes read are of those passed over below.
  if (r.reopened == 0 && r.given == r.resume->bodyOffset) {
    const std::string &reopen = r.resume->reopen;
    size_t tag = 0;
    while (tag < reopen.size() && tag < 32 && reopen[tag] != ' ' && reopen[tag] != '>' && reopen[tag] != '/') tag++;
    char head[32];
    long n = ChapterReader::read(r.text, head, (size_t)std::min<long long>(tag, r.resume->offset - r.given));
    if (n > 0) r.given += n;
    if (tag == 0 || n != (long)tag || memcmp(head, reopen.data(), tag) != 0) return -1;
  }
  // The elements open at the resume point, reopened.
  if (r.reopened < r.resume->reopen.size()) {
    size_t n = std::min(size, r.resume->reopen.size() - r.reopened);
    memcpy(buffer, r.resume->reopen.data() + r.reopened, n);
    r.reopened += n;
    return (long)n;
  }
  // The text between, passed over.
  while (r.given < r.resume->offset) {
    long n = ChapterReader::read(r.text, buffer, (size_t)std::min<long long>(size, r.resume->offset - r.given));
    if (n <= 0) return n;
    r.given += n;
  }
  long n = ChapterReader::read(r.text, buffer, size);
  if (n > 0) r.given += n;
  return n;
}

// A spread of the board's pages laid out from one chapter: on a board of one page, its page
// alone.
bool EpubParser::renderSpread(int pageNumber, unsigned char *leftScreenBuffer, unsigned char *rightScreenBuffer, int pageCacheIndex)
{
  if(BOARD_PAGES == 1)
  {
    Device::getInstance().renderer->clearScreenBuffer(leftScreenBuffer);
    return renderChapterPages(pageNumber, leftScreenBuffer, nullptr, pageCacheIndex, true);
  }
  return renderChapterPages(pageNumber, leftScreenBuffer, rightScreenBuffer, pageCacheIndex, false);
}

bool EpubParser::renderPageToBuffers(int pageNumber, unsigned char *leftScreenBuffer, unsigned char *rightScreenBuffer, int pageCacheIndex)
{
  if(BOARD_PAGES == 1)
  {
    pageRightChapter[pageCacheIndex] = -1;
    return renderSpread(pageNumber, leftScreenBuffer, rightScreenBuffer, pageCacheIndex);
  }
  int leftChapter = getCurrentChapter(pageNumber);
  int rightChapter = pageNumber + 1 < activeBook->totalPageCount ? getCurrentChapter(pageNumber + 1) : leftChapter;
  pageRightChapter[pageCacheIndex] = -1;
  if(rightChapter == leftChapter)
  {
    endedAtLeftPage = false;
    bool drawn = renderChapterPages(pageNumber, leftScreenBuffer, rightScreenBuffer, pageCacheIndex, false);
    // Its chapter, its count an estimate, ended at the left page: with chapters beginning on
    // the next page, the right page is the next chapter's. The chapter, laid out to its end
    // already, is counted, and the spread drawn again from the counts.
    if(drawn && endedAtLeftPage && Device::getInstance().renderSettings.chapterStart == CHAPTERS_NEXT_PAGE)
    {
      endedAtLeftPage = false;
      countChapter(leftChapter, false);
      if(getCurrentChapter(pageNumber + 1) != leftChapter)
        return renderPageToBuffers(pageNumber, leftScreenBuffer, rightScreenBuffer, pageCacheIndex);
    }
    return drawn;
  }
  // A chapter begins on the right page: each page is laid out by its own chapter.
  Device::getInstance().renderer->clearScreenBuffer(leftScreenBuffer);
  Device::getInstance().renderer->clearScreenBuffer(rightScreenBuffer);
  if(!renderChapterPages(pageNumber + 1, rightScreenBuffer, nullptr, pageCacheIndex, true)) return false;
  long rightPixels = pageImagePixels[pageCacheIndex];
  bool rightImage = pageImagePresent[pageCacheIndex];
  if(!renderChapterPages(pageNumber, leftScreenBuffer, nullptr, pageCacheIndex, true)) return false;
  pageImagePixels[pageCacheIndex] += rightPixels;
  pageImagePresent[pageCacheIndex] = pageImagePresent[pageCacheIndex] || rightImage;
  // The right page begins its chapter, where a preview of it begins.
  pageRightChapter[pageCacheIndex] = rightChapter;
  pageRightElement[pageCacheIndex] = 0;
  pageRightOffset[pageCacheIndex] = 0;
  pageRightForced[pageCacheIndex] = true;
  pageRightBidi[pageCacheIndex] = 0;
  pageRightParagraph[pageCacheIndex] = -1;
  return true;
}

bool EpubParser::renderChapterPages(int pageNumber, unsigned char *leftScreenBuffer, unsigned char *rightScreenBuffer, int pageCacheIndex, bool single)
{
  int currentPageInChapter = getCurrentPageInChapter(pageNumber);
  int currentChapter = getCurrentChapter(pageNumber);
  // The spread is laid out from its left page's start when that is known.
  const Book::Starts &starts = activeBook->pageStarts;
  const int known = (int)starts.count(currentChapter);
  Book::PageStart startFound;
  const Book::PageStart *start = nullptr;
  if(drawFromPageStarts && currentPageInChapter > 0 && currentPageInChapter < known)
  {
    startFound = starts.at(currentChapter, currentPageInChapter);
    if(startFound.usable) start = &startFound;
  }
  // Else from the nearest usable start before it in its chapter, laying out the pages between
  // without drawing them: a usable start holds all layout needs from there on, so the pages
  // after it come out as they do from the chapter's start (layout-check --check-starts).
  int startPage = currentPageInChapter;
  if(drawFromPageStarts && !start && currentPageInChapter > 0)
  {
    for(int page = std::min(currentPageInChapter, known) - 1; page > 0; page--)
    {
      startFound = starts.at(currentChapter, page);
      if(startFound.usable) { start = &startFound; startPage = page; break; }
    }
  }
  PROFILE_LOG(TAG, "timing: page %d (chapter %d, page %d of it) drawn from %s", pageNumber, currentChapter, currentPageInChapter,
              start ? (startPage == currentPageInChapter ? "its start" : "an earlier page's start") : currentPageInChapter == 0 ? "the chapter's start, where it begins"
              : currentPageInChapter >= known ? "the chapter's start, its start unknown" : "the chapter's start, its start unusable");
  if(start && startPage == currentPageInChapter) spreadStartStats.hit();
  else if(currentPageInChapter > 0)
  {
    spreadStartStats.miss();
    for(int page = start ? startPage : 0; page < currentPageInChapter; page++) skippedStats.miss();
  }
  // Reading resumes at the latest resume point before the start, where one was found.
  const Book::Resume *resume = nullptr;
  if(start && useResumes && currentChapter < (int)activeBook->resumes.size())
    for(const Book::Resume &r : activeBook->resumes[currentChapter])
      if(r.page > 0 && r.page <= startPage && (!resume || r.page > resume->page)) resume = &r;
  for(int attempt = 0; attempt < 2; attempt++, resume = nullptr)
  {
  std::string currentChapterPath = get_spine_item(currentChapter);
  ChapterReader text(this, currentChapterPath);
  ResumeReader resuming{&text, resume};
  // Counted however the reading ends.
  struct Parsed {
    ChapterReader &text;
    ~Parsed() { parsedStats.miss(text.consumed()); }
  } parsed{text};
  if(text.ok())
    {
        // Without PSRAM, laid out in an arena, as a chapter is counted (countChapter).
        std::optional<Memory::Arena> pass;
        if(!BOARD_PSRAM) pass.emplace();
        if(!single)
        {
            Device::getInstance().renderer->clearScreenBuffer(leftScreenBuffer);
            Device::getInstance().renderer->clearScreenBuffer(rightScreenBuffer);
        }
        Style::bookLanguage = m_language;
        // A parser of the spread, read from reading (the chapter, or from the resume point),
        // set as both passes need it.
        auto makeParser = [&](ChapterReader &reading, ResumeReader &resumeReading) {
          HtmlParser *made;
          if(resume)
          {
              made = new HtmlParser(ResumeReader::read, &resumeReading, reading.size(), currentChapterPath,currentPageInChapter,this,leftScreenBuffer,rightScreenBuffer);
              made->resuming = true;
              made->offsetShift = resume->offset - resume->bodyOffset - (long long)resume->reopen.size();
          }
          else
              made = new HtmlParser(ChapterReader::read, &reading, reading.size(), currentChapterPath,currentPageInChapter,this,leftScreenBuffer,rightScreenBuffer);
          made->parseInPlace = true;
          made->startSide = chapterStartSide(currentChapter);
          made->contentParser->lastPage = chapterLastPage(currentChapter);
          made->singlePage = single;
          if(start)
          {
              made->previewElement = start->element;
              made->previewOffset = start->offset;
              made->previewForcedBreak = start->forced;
              // Laid out on from the start to the page drawn; a single page stops after it.
              made->previewSpread = true;
              made->previewFirstLetter = start->firstLetter;
              made->previewLeadingSpace = start->leadingSpace;
              made->previewBidi = start->bidi;
              made->previewParagraph = start->paragraph;
              if(startPage != currentPageInChapter) made->previewPage = startPage;
          }
          made->zip = &(this->zip);
          made->abandonOnInput = giveWayToInput;
          return made;
        };
        // Without PSRAM, the spread is first laid out measuring, drawing nothing, its lines
        // recorded (ContentParser::LineTable), so the drawing sets each character in its place
        // as it comes and keeps no line's characters.
        static ContentParser::LineTable lineTable;
        bool measured = false;
#if !BOARD_PSRAM
        // And the levels of its paragraphs that the drawing would hold lines for.
        ContentParser::BidiLog bidiLog;
#endif
        if(!BOARD_PSRAM)
        {
            ChapterReader measureText(this, currentChapterPath);
            ResumeReader measureResuming{&measureText, resume};
            if(measureText.ok())
            {
                std::unique_ptr<HtmlParser> measuring(makeParser(measureText, measureResuming));
                lineTable = ContentParser::LineTable();
                lineTable.page = currentPageInChapter;
                lineTable.frames[0] = leftScreenBuffer;
                lineTable.frames[1] = single ? nullptr : rightScreenBuffer;
                measuring->measuringLines = true;
                measuring->contentParser->keepCharacters = false;
                measuring->contentParser->recordLines = &lineTable;
#if !BOARD_PSRAM
                measuring->contentParser->recordBidi = &bidiLog;
#endif
                measuring->parse();
                if(measuring->abandoned) return false;
                measured = !resume || measuring->resumed;
            }
        }
        if(resume) resumeStats.hit();
        else if(start) resumeStats.miss();
        HtmlParser *parser = makeParser(text, resuming);
        auto unwindParser = Memory::onUnwind([&] { delete parser; });
        if(measured)
        {
            parser->contentParser->keepCharacters = false;
            parser->contentParser->placeLines = &lineTable;
#if !BOARD_PSRAM
            parser->contentParser->placeBidi = &bidiLog;
#endif
        }
        Device::getInstance().renderer->imagePixels = 0;
        // The pages' starts passed on the way to the page are places a later reading may
        // resume.
        std::vector<Book::Resume> found;
        if(start && known > 0)
        {
            parser->resumes = &found;
            parser->knownStarts = &activeBook->pageStarts;
            parser->knownChapter = currentChapter;
            parser->knownCount = known;
            if(currentChapter < (int)activeBook->resumes.size()) parser->resumesHave = &activeBook->resumes[currentChapter];
            parser->resumeGap = std::max(1, (known + (int)Book::RESUMES_PER_CHAPTER - 1) / (int)Book::RESUMES_PER_CHAPTER);
        }
        // The starts of the pages passed, beyond those known: without them (a chapter not yet
        // counted, as the X3 does not count in idle time) each turn laid the chapter out again
        // from the last start known, so a turn late in a long chapter took many seconds.
        // Kept in a file, they go there as they are passed.
        std::vector<std::pair<int, Book::PageStart>> passed;
        if(currentChapter < (int)activeBook->chapterPageCounts.size() && known <= currentPageInChapter + 2)
        {
            if(activeBook->pageStarts.kept())
            {
                if(known == 0) activeBook->pageStarts.append(currentChapter, Book::PageStart());   // its own start
                parser->passedInto = &activeBook->pageStarts;
                parser->passedChapter = currentChapter;
            }
            else parser->passedStarts = &passed;
        }
        parser->parse();
        Memory::Arena::Pause keeping;
        if(parser->abandoned)
        {
            delete parser; parser = nullptr;
            return false;
        }
        if(resume && !parser->resumed)
        {
            // The reading did not resume as recorded: laid out again from the chapter's start.
            // Its points are let go, as a point that fails once fails each time (found in
            // another text of the chapter): each spread of The Last Unicorn's chapter 5 on the
            // X3 tried one, then laid the chapter out again, twice over.
            ESP_LOGW(TAG, "chapter %d: reading could not resume for page %d; its resume points let go", currentChapter,
                     currentPageInChapter);
            delete parser; parser = nullptr;
            if(currentChapter < (int)activeBook->resumes.size()) std::vector<Book::Resume>().swap(activeBook->resumes[currentChapter]);
            continue;
        }
        if(resume) resumesTaken++;
        if(!passed.empty() && !parser->ranOutOfMemory) keepPassedStarts(currentChapter, passed);
        if(!found.empty())
            activeBook->addResumes(currentChapter, BOARD_PSRAM ? std::move(found) : std::vector<Book::Resume>(found),
                                   getCurrentChapter(activeBook->currentPage));
        pageImagePixels[pageCacheIndex] = Device::getInstance().renderer->imagePixels;
        pageElementIndex[pageCacheIndex] = parser->currentElementIndex;
        pageChapterIndex[pageCacheIndex] = currentChapter;
        pageImagePresent[pageCacheIndex] = parser->imagePresentOnPage;
        pageRightElement[pageCacheIndex] = parser->rightPageElement;
        pageRightOffset[pageCacheIndex] = parser->rightPageOffset;
        pageRightForced[pageCacheIndex] = parser->rightPageForced;
        pageRightBidi[pageCacheIndex] = parser->rightPageBidi;
        pageRightParagraph[pageCacheIndex] = parser->rightPageParagraph;
        // The chapter ended before the spread's last page, its count an estimate: before the
        // right page, or on a board of one page, before the page.
        bool ended = single ? BOARD_PAGES == 1 && parser->pageReached() < currentPageInChapter
                            : parser->pageReached() <= currentPageInChapter;
        endedAtLeftPage = ended && currentChapter < (int)activeBook->chapterEstimated.size() && activeBook->chapterEstimated[currentChapter];
        // Or it went on past the spread's last page, which a smaller estimate would turn from
        // into the next chapter: Magic for Beginners' contents, estimated at one page, lost
        // its second on the X3.
        continuedPastSpread = parser->pageReached() > currentPageInChapter + (single || BOARD_PAGES == 1 ? 0 : 1);
        delete parser; parser = nullptr;
        return true;
    }
  break;
  }
  return false;
}

bool EpubParser::renderPreview(int chapter, int element, int offset, bool forced, int bidi, int paragraph, unsigned char *buffer)
{
  if (element < 0 || chapter < 0 || chapter >= get_spine_items_count()) return false;
  std::string chapterPath = get_spine_item(chapter);
  ChapterReader text(this, chapterPath);
  if (!text.ok()) return false;
  Device::getInstance().renderer->clearScreenBuffer(buffer);
  Style::bookLanguage = m_language;
  // On the heap, as every layout's parser is: on the main task's stack, a few KB that its
  // deepest calls need.
  std::unique_ptr<HtmlParser> owned(new HtmlParser(ChapterReader::read, &text, text.size(), chapterPath, 0, this, buffer, nullptr));
  HtmlParser &parser = *owned;
  parser.startSide = 1; // the reader's right page
  parser.contentParser->lastPage = chapterLastPage(chapter);
  parser.previewElement = element;
  parser.previewOffset = offset;
  parser.previewForcedBreak = forced;
  parser.previewBidi = bidi;
  parser.previewParagraph = paragraph;
  parser.parse();
  return parser.previewStarted;
}

// A chapter's estimated page count, from its size, before it is laid out: two pages, a
// spread, per this many bytes of XHTML, about what the library's books average at the
// default font size. Only the order of the estimates matters much: no page is drawn from one.
static const size_t ESTIMATED_BYTES_PER_SPREAD = 4096;

size_t EpubParser::chapterSize(int chapter)
{
    // Through the archive held open: the book's name may hold a new file, written over the
    // open book by a host (Ninep::replaced).
    auto lookUp = [&](int i) {
        uint32_t crc;
        size_t size = 0;
        if(!zip.file_info(normalise_path(get_spine_item(i)).c_str(), crc, size)) size = 0;
        return size;
    };
    if(chapter < 0 || chapter >= get_spine_items_count()) return 0;
    if(!BOARD_PSRAM) return lookUp(chapter);
    if(m_chapterSizes.empty())
    {
        m_chapterSizes.resize(get_spine_items_count(), 0);
        for(int i=0;i<get_spine_items_count();i++) m_chapterSizes[i] = lookUp(i);
    }
    return m_chapterSizes[chapter];
}

// Two pages per so many bytes; a readable chapter has at least one spread.
static int estimatePages(size_t size, double bytesPerSpread)
{
    if(!size) return 0;
    return BOARD_PAGES * std::max(1, (int)(size * (2.0 / BOARD_PAGES) / bytesPerSpread + 0.5));
}

void EpubParser::setChapterPages(int chapter, int pages)
{
    Book *book = activeBook;
    int delta = pages - book->chapterPageCounts[chapter];
    if(!delta) return;
    int positionChapter = getCurrentChapter(book->currentPage);
    int locatedChapter = book->locatedPage >= 0 ? getCurrentChapter(book->locatedPage) : -1;
    book->chapterPageCounts[chapter] = pages;
    book->totalPageCount += delta;
    if(positionChapter > chapter) book->currentPage += delta;
    if(locatedChapter > chapter) book->locatedPage += delta;
    for(Book::BookMark &mark : book->bookMarks)
        if(mark.chapterIndex > chapter) mark.pageIndex += delta;
    if(BOARD_PAGES > 1 && delta % 2)
    {
        // Spreads begin on even pages: the position and bookmarks stay on the spreads that
        // hold their pages.
        book->currentPage &= ~1;
        if(book->locatedPage > 0) book->locatedPage &= ~1;
        for(Book::BookMark &mark : book->bookMarks) mark.pageIndex &= ~1;
        // The chapters after it begin on the other side now: one whose layout depended on
        // its pages' sides is counted again.
        for(int later = chapter + 1; later < (int)book->chapterSides.size(); later++)
        {
            if(book->chapterSides[later] < 0) continue;
            if(book->chapterEstimated.empty()) book->chapterEstimated.assign(book->chapterPageCounts.size(), false);
            book->chapterEstimated[later] = true;
            book->chapterSides[later] = -1;
        }
    }
}

void EpubParser::beginIndexing()
{
    activeBook->wordCount = 0;
    activeBook->chapterPageCounts.clear();
    activeBook->chapterEstimated.clear();
    activeBook->chapterSides.clear();
    // Kept in a file, its key is now the settings being paginated with.
    if(activeBook->pageStarts.kept())
        activeBook->pageStarts.attach(*activeBook, Book::StartsFile::keyFor(*activeBook, activeBook->getCurrentRenderSettings()));
    activeBook->pageStarts.clear();
    activeBook->resumes.clear();
    activeBook->tocPages.assign(m_index.tocCount(), -1);
    activeBook->totalPageCount = 0;
    activeBook->chapterCount = get_spine_items_count();
    for(int i=0;i<get_spine_items_count();i++)
    {
        int pages = estimatePages(chapterSize(i), ESTIMATED_BYTES_PER_SPREAD);
        activeBook->chapterPageCounts.push_back(pages);
        activeBook->chapterEstimated.push_back(true);
        activeBook->totalPageCount += pages;
    }
    if(activeBook->chapterPageCounts.empty()) activeBook->chapterEstimated.clear();
    ESP_LOGI(TAG, "%d chapters, about %d pages", activeBook->chapterCount, activeBook->totalPageCount);
}

bool EpubParser::countChapter(int chapter, bool abandonOnInput)
{
    // Without PSRAM, the sizes its headings and code opened are closed once it is counted,
    // however it ends, as nothing a count lays out is drawn: a chapter is counted and then
    // its spread laid out with no rest between, where the X3's loop closes them, and each
    // size holds its font's CVT and storage, 1 to 1.4 KB for the Vera faces.
    struct ReleaseSizes {
        ~ReleaseSizes()
        {
            if (!BOARD_PSRAM && Device::getInstance().renderer) Device::getInstance().renderer->fontHandler.releaseUnusedSizes();
        }
    } releaseSizes;
    // A count that ran out of memory is not tried again until the next press: the reader asks
    // for it once for each chapter of the book as it looks for a spread to draw, and each try
    // ran out as the last had, Programming Rust's 33 times.
    if(chapter == countFailedChapter && countFailedPresses == Device::getInstance().pressesTaken) return true;
    Book *book = activeBook;
    if(chapter < 0 || chapter >= (int)book->chapterPageCounts.size()) return true;
    // A chapter counted already is laid out again only for its pages' starts, and for its
    // table of contents entries' pages.
    bool estimated = chapter < (int)book->chapterEstimated.size() && book->chapterEstimated[chapter];
    if(!estimated && !book->pageStarts.empty(chapter) && !tocUnplaced(chapter)) return true;
    TocAnchors anchors = tocAnchors(chapter);
    // The chapter holding the reading position, before this chapter's count moves it.
    int positionChapter = getCurrentChapter(book->currentPage);
    int start = getCurrentPageAbsolute(chapter, 0);
    int64_t began = esp_timer_get_time();
    int pages = 0, words = 0;
    bool recountLast = false;
    int position = book->currentPage;   // the reading position's page, found by its element
    std::string path = get_spine_item(chapter);
    ChapterReader text(this, path);
    if(text.ok())
    {
        // Without PSRAM, the chapter is laid out in an arena, given back whole once it is
        // counted, so the pass's blocks leave no holes among what lasts; what it found is
        // copied out of it under a Pause.
        std::optional<Memory::Arena> pass;
        if(!BOARD_PSRAM) pass.emplace();
        Style::bookLanguage = m_language;
        HtmlParser *parser = new HtmlParser(ChapterReader::read, &text, text.size(), path, -2, this, nullptr, nullptr);
        auto unwindParser = Memory::onUnwind([&] { delete parser; });
        parser->parseInPlace = true;
        parser->zip = &(this->zip);
        parser->indexingMode = true;
        parser->abandonOnInput = abandonOnInput;
        if(!abandonOnInput)
        {
            parser->progressTitle = book->title;
            parser->progressFrom = progressFrom;
            parser->progressSpan = progressSpan;
        }
        parser->currentChapterIndex = chapter;
        parser->currentChapterStartPageIndex = start;
        parser->startSide = chapterStartSide(chapter);
        parser->contentParser->lastPage = chapterLastPage(chapter);
        parser->bookMarks.assign(book->bookMarks.begin(), book->bookMarks.end());
        // The reading position, found by its element when this is its chapter.
        parser->bookMarks.push_back(Book::BookMark(book->currentPage, book->currentPageChapterIndex, book->currentPageElementIndex));
        // Kept in a file, the starts go there as they are found, the chapter's own start first,
        // into the file's scratch chapter, made the chapter's once it is counted: a count that
        // does not finish (a press, a shortage) leaves the starts known before.
        std::vector<Book::PageStart> starts;
        bool streamed = book->pageStarts.kept();
        const int scratch = Book::Starts::SCRATCH;
        if(streamed)
        {
            book->pageStarts.clear(scratch);
            book->pageStarts.append(scratch, Book::PageStart());
            parser->startsInto = &book->pageStarts;
            parser->startsChapter = scratch;
        }
        else
        {
            starts.resize(1);
            parser->pageStarts = &starts;
        }
        auto unfinished = Memory::onUnwind([&] { if(streamed) book->pageStarts.clear(scratch); });
        std::vector<Book::Resume> resumePoints;
        parser->resumes = &resumePoints;
        if(!anchors.empty()) parser->tocAnchors = &anchors;
        parser->parse();
        Memory::Arena::Pause keeping;
        if(pass) ESP_LOGI(TAG, "chapter %d: its arena's chunks %u at most, its blocks %u", chapter,   // TEMPORARY
                          (unsigned)pass->peakChunks(), (unsigned)pass->peakUse());
        if(parser->abandoned)
        {
            ESP_LOGI(TAG, "chapter %d: set aside after %d ms for a press", chapter, (int)((esp_timer_get_time() - began) / 1000));
            delete parser; parser = nullptr;
            if(streamed) book->pageStarts.clear(scratch);
            return false;
        }
        // Counted short, it keeps what it had: an estimate stays one (Reader::paginateStep
        // then stops counting the book).
        if(parser->ranOutOfMemory)
        {
            ESP_LOGW(TAG, "chapter %d: memory ran out counting it; its count is not kept", chapter);
            delete parser; parser = nullptr;
            if(streamed) book->pageStarts.clear(scratch);
            countFailedChapter = chapter;
            countFailedPresses = Device::getInstance().pressesTaken;
            return true;
        }
        if(book->currentPageChapterIndex == chapter) position = parser->bookMarks.back().pageIndex;
        parser->bookMarks.pop_back();
        book->bookMarks.assign(parser->bookMarks.begin(), parser->bookMarks.end());
        pages = parser->pageReturn + 1;
        // A chapter ends its spread when each begins one.
        if(BOARD_PAGES > 1 && pages % 2 && Device::getInstance().renderSettings.chapterStart == CHAPTERS_NEW_SPREAD) pages++;
        words = parser->contentParser->wordCount;
        // The side it began on, where its layout depended on its pages' sides.
        bool usedSide = parser->usedSide;
        // A page float deferred from the last page needs the chapter's last page before it
        // ends: the count before this one's, or, when that was not known or has moved, this
        // one's, the chapter counted again with it (once: a float that moves the last page
        // again stays where the second count put it).
        if(parser->contentParser->usedLast)
        {
            int known = chapterLastPage(chapter);
            book->chapterLastPages.resize(book->chapterPageCounts.size(), -1);
            book->chapterLastPages[chapter] = parser->pageReturn;
            if(known != parser->pageReturn && known < 0) recountLast = true;
        }
        else if(chapter < (int)book->chapterLastPages.size()) book->chapterLastPages[chapter] = -1;
        if(usedSide || !book->chapterSides.empty())
        {
            book->chapterSides.resize(book->chapterPageCounts.size(), -1);
            book->chapterSides[chapter] = usedSide ? parser->startSide : -1;
        }
        // Without PSRAM, and not kept in a file, only the chapters beside the reading position
        // keep their pages' starts, as the resume points are kept: twenty bytes a page, a
        // whole book's ran the X3 out of memory as it was counted. The others are laid out from
        // their starts. Copied out of the layout's arena into the view's pool.
        if(streamed) book->pageStarts.move(scratch, chapter);
        else
        {
            if(BOARD_PSRAM || std::abs(chapter - positionChapter) <= 1) book->pageStarts.assign(chapter, starts.data(), starts.size());
            else book->pageStarts.clear(chapter);
            if(!BOARD_PSRAM) dropFarStarts(positionChapter);
        }
        // A few of the places reading may resume, evenly through the chapter, in place of any
        // found before.
        if(chapter < (int)book->resumes.size()) decltype(book->resumes)::value_type().swap(book->resumes[chapter]);
        book->addResumes(chapter, BOARD_PSRAM ? std::move(resumePoints) : std::vector<Book::Resume>(resumePoints),
                         getCurrentChapter(book->currentPage));
        // The entries' pages: the first place each was found, else not found.
        parser->placeTocEntries();
        if(book->tocPages.size() != (size_t)m_index.tocCount()) book->tocPages.assign(m_index.tocCount(), -1);
        for(const auto &anchor : anchors.entries) book->tocPages[anchor.second] = -2;
        for(auto it = parser->tocFound.rbegin(); it != parser->tocFound.rend(); ++it) book->tocPages[it->first] = it->second;
        delete parser; parser = nullptr;
    }
    // A chapter that cannot be read has no pages, but keeps its place; its starts are its
    // beginning alone, so it is not laid out again for them.
    if(!text.ok())
    {
        Book::PageStart own;
        book->pageStarts.assign(chapter, &own, 1);
        if(!estimated) return true;
    }
    if(book->locatedPage >= 0 && getCurrentChapter(book->locatedPage) == chapter) book->locatedPage = -1;
    int estimate = book->chapterPageCounts[chapter];
    setChapterPages(chapter, pages);
    // A reading position in this chapter is found by its element when it was recorded here,
    // and kept within the chapter, in case its element is no longer there; in a chapter
    // counted already, it stays where it is.
    if(positionChapter == chapter && estimated)
        book->currentPage = std::clamp(spreadOf(position), spreadOf(start), std::max(spreadOf(start), spreadOf(start + pages - 1)));
    if(estimated) book->chapterEstimated[chapter] = false;
    book->wordCount += words;
    ESP_LOGI(TAG, "chapter %d: %d pages (estimated %d), %d ms", chapter, pages, estimate,
             (int)((esp_timer_get_time() - began) / 1000));
    if(recountLast)
    {
        // Laid out again with its last page known; its words are counted by that.
        book->wordCount -= words;
        book->pageStarts.clear(chapter);
        return countChapter(chapter, abandonOnInput);
    }
    // The chapters still estimated are estimated again, at the pages per byte of those
    // counted, which follows the book and the font and size it is set in.
    size_t countedBytes = 0;
    int countedPages = 0;
    bool remaining = false;
    size_t spine = (size_t)get_spine_items_count();
    for(size_t i = 0; i < book->chapterEstimated.size() && i < spine; i++)
    {
        if(book->chapterEstimated[i]) remaining = true;
        else if(book->chapterPageCounts[i])
        {
            size_t size = chapterSize(i);
            if(size) { countedBytes += size; countedPages += book->chapterPageCounts[i]; }
        }
    }
    if(!remaining) book->chapterEstimated.clear();
    else if(countedPages)
    {
        double bytesPerSpread = 2.0 * countedBytes / countedPages;
        for(size_t i = 0; i < book->chapterEstimated.size() && i < spine; i++)
            if(book->chapterEstimated[i]) setChapterPages(i, estimatePages(chapterSize(i), bytesPerSpread));
    }
    return true;
}

void EpubParser::keepPassedStarts(int chapter, const std::vector<std::pair<int, Book::PageStart>> &passed)
{
    Book *book = activeBook;
    if(chapter < 0 || chapter >= (int)book->chapterPageCounts.size()) return;
    Book::Starts &known = book->pageStarts;
    if(known.empty(chapter)) known.append(chapter, Book::PageStart());   // the chapter's own start
    for(const auto &[page, start] : passed)
        if(page == (int)known.count(chapter)) known.append(chapter, start);
    // Without PSRAM, as counting keeps them: for the chapters beside the reading position.
    if(!BOARD_PSRAM) dropFarStarts(getCurrentChapter(book->currentPage));
}

void EpubParser::dropFarStarts(int positionChapter)
{
    Book::Starts &starts = activeBook->pageStarts;
    if(starts.kept()) return;   // in a file, they cost no memory
    for(int c = 0; c < (int)starts.chapters(); c++)
        if(std::abs(c - positionChapter) > 1) starts.clear(c);
}

void EpubParser::locatePosition(int chapter)
{
    Book *book = activeBook;
    if(chapter < 0 || chapter >= (int)book->chapterPageCounts.size()) return;
    int start = getCurrentPageAbsolute(chapter, 0);
    book->currentPage = spreadOf(start);
    book->locatedPage = -1;
    if(chapter >= (int)book->chapterEstimated.size() || !book->chapterEstimated[chapter]) return;
    int page = 0;   // the position's page within the chapter
    // Kept in a file from an earlier reading, the starts may reach past the position's text
    // node: its page is the one that node begins on, as the layout would find it, the last
    // whose start lies before the node or at its beginning. Laying the chapter out to it took
    // the X3 7 s at the twelfth page of a chapter.
    const Book::Starts &known = book->pageStarts;
    const int element = book->currentPageElementIndex;
    const int have = known.kept() && book->currentPageChapterIndex == chapter && element > 0 ? (int)known.count(chapter) : 0;
    if(have > 1 && known.at(chapter, have - 1).element > element)
    {
        for(int p = 1; p < have; p++)
        {
            Book::PageStart s = known.at(chapter, p);
            if(s.element < element || (s.element == element && s.offset == 0)) page = p;
            else break;
        }
        ESP_LOGI(TAG, "chapter %d: position on page %d, found in its starts", chapter, page);
    }
    else if(book->currentPageChapterIndex == chapter && element > 0)
    {
        std::string path = get_spine_item(chapter);
        ChapterReader text(this, path);
        if(!text.ok()) return;
        int64_t began = esp_timer_get_time();
        Style::bookLanguage = m_language;
        // Laid out in an arena, as countChapter lays a chapter out, given back whole once the
        // position is found; what it found kept under a Pause. Made in the book's pool, its
        // parser was refused there after counting the chapters before the position (The Burden
        // on the X3, reopened after a layout change).
        std::optional<Memory::Arena> pass;
        if(!BOARD_PSRAM) pass.emplace();
        // On the heap, as every layout's parser is: on the main task's stack, the X3's
        // overran it into the heap once the parser grew.
        std::unique_ptr<HtmlParser> owned(new HtmlParser(ChapterReader::read, &text, text.size(), path, -2, this, nullptr, nullptr));
        HtmlParser &parser = *owned;
        parser.parseInPlace = true;
        parser.zip = &(this->zip);
        parser.indexingMode = true;
        parser.progressTitle = book->title;
        parser.progressFrom = progressFrom;
        parser.progressSpan = progressSpan;
        parser.currentChapterIndex = chapter;
        parser.currentChapterStartPageIndex = start;
        parser.startSide = chapterStartSide(chapter);
        parser.contentParser->lastPage = chapterLastPage(chapter);
        parser.bookMarks.push_back(Book::BookMark(0, chapter, book->currentPageElementIndex));
        parser.stopAtElement = book->currentPageElementIndex;
        // The starts of the pages up to the position: the position's page is drawn from its
        // own, rather than by laying the chapter out to it again. Counting the chapter
        // replaces them with all of them.
        // Kept in a file, they go there as they are found, into its scratch chapter: these and
        // any known before begin alike, so the longer is kept (a page turned to past the
        // position on an earlier reading).
        std::vector<Book::PageStart> starts;
        bool streamed = book->pageStarts.kept();
        const int scratch = Book::Starts::SCRATCH;
        if(streamed)
        {
            book->pageStarts.clear(scratch);
            book->pageStarts.append(scratch, Book::PageStart());
            parser.startsInto = &book->pageStarts;
            parser.startsChapter = scratch;
        }
        else
        {
            starts.resize(1);
            parser.pageStarts = &starts;
        }
        parser.parse();
        Memory::Arena::Pause keeping;
        if(!streamed) book->pageStarts.assign(chapter, starts.data(), starts.size());
        else if(book->pageStarts.count(scratch) > book->pageStarts.count(chapter)) book->pageStarts.move(scratch, chapter);
        else book->pageStarts.clear(scratch);
        // Not reached, the element is gone (a changed file): the chapter's start.
        if(parser.reachedStop) page = std::max(0, parser.bookMarks.back().pageIndex - start);
        ESP_LOGI(TAG, "chapter %d: position on page %d, found in %d ms", chapter, page,
                 (int)((esp_timer_get_time() - began) / 1000));
    }
    // The estimate is raised to cover the spread found, so its book-wide number falls in it.
    if(book->chapterPageCounts[chapter] < page + BOARD_PAGES) setChapterPages(chapter, page + BOARD_PAGES);
    book->currentPage = spreadOf(start + page);
    book->locatedPage = book->currentPage;
}

// A spread beside the reading position, in its chapter still estimated, laid out from that
// chapter as the position's was, rather than after counting the whole chapter: entering a
// long uncounted chapter held the next turn for as long as the count took (25.9 s in
// Golestan). The spread's numbers are the chapter's start plus its pages, moved with the
// position as the chapters before are counted; the estimate is raised to cover the spread, as
// locatePosition raises it for the position's. A chapter that ends before the spread's right
// page is counted instead.
int EpubParser::renderInEstimatedChapter(int pageNumber, unsigned char *leftScreenBuffer, unsigned char *rightScreenBuffer,
                                         int pageCacheIndex, int chapter)
{
    Book *book = activeBook;
    if(chapter < 0 || chapter >= (int)book->chapterEstimated.size() || !book->chapterEstimated[chapter]) return 0;
    int start = getCurrentPageAbsolute(chapter, 0);
    if(pageNumber < start) return 0;
    if(book->chapterPageCounts[chapter] < pageNumber - start + BOARD_PAGES) setChapterPages(chapter, pageNumber - start + BOARD_PAGES);
    if(getCurrentChapter(pageNumber) != chapter || getCurrentChapter(pageNumber + BOARD_PAGES - 1) != chapter) return 0;
    pageRightChapter[pageCacheIndex] = -1;
    endedAtLeftPage = continuedPastSpread = false;
    bool drawn = renderSpread(pageNumber, leftScreenBuffer, rightScreenBuffer, pageCacheIndex);
    if(drawn && continuedPastSpread && book->chapterPageCounts[chapter] < pageNumber - start + BOARD_PAGES + 1)
      setChapterPages(chapter, pageNumber - start + BOARD_PAGES + 1);
    ESP_LOGI(TAG, "spread at page %d: chapter %d, page %d of it, estimated %d pages: %s%s", pageNumber, chapter, pageNumber - start,
             (int)book->chapterPageCounts[chapter], drawn ? "drawn" : "not drawn", endedAtLeftPage ? ", the chapter ended first" : "");
    if(!drawn) return giveWayToInput && Device::getInstance().inputPending() ? -1 : 0;
    if(endedAtLeftPage)
    {
        endedAtLeftPage = false;
        return 0;
    }
    return 1;
}

void EpubParser::checkResumes(int chapter, int &spreads, int &resumed, int &differ)
{
    spreads = resumed = differ = 0;
    Book *book = activeBook;
    if(chapter < 0 || chapter >= (int)book->chapterPageCounts.size()) return;
    bool estimated = chapter < (int)book->chapterEstimated.size() && book->chapterEstimated[chapter];
    if(estimated) countChapter(chapter, false);
    int start = getCurrentPageAbsolute(chapter, 0), pages = book->chapterPageCounts[chapter];
    unsigned char *buffers[4];
    for(unsigned char *&b : buffers) b = (unsigned char *)heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_CONTENT);
    struct Free {
        unsigned char **b;
        ~Free() { for(int i = 0; i < 4; i++) heap_caps_free(b[i]); }
    } freeing{buffers};
    for(unsigned char *b : buffers) if(!b) return;
    // Each spread both of whose pages are the chapter's.
    for(int page = start + ((start & 1) ? 1 : 0); page + 1 < start + pages; page += 2)
    {
        useResumes = false;
        bool plain = renderChapterPages(page, buffers[0], buffers[1], 1, false);
        int element = pageElementIndex[1], rightElement = pageRightElement[1], rightOffset = pageRightOffset[1];
        useResumes = true;
        int taken = resumesTaken;
        bool from = renderChapterPages(page, buffers[2], buffers[3], 1, false);
        if(!plain || !from) continue;
        spreads++;
        if(resumesTaken == taken) continue;
        resumed++;
        bool same = !memcmp(buffers[0], buffers[2], FRAME_BYTES) && !memcmp(buffers[1], buffers[3], FRAME_BYTES);
        if(same && element == pageElementIndex[1] && rightElement == pageRightElement[1] && rightOffset == pageRightOffset[1]) continue;
        differ++;
        ESP_LOGW(TAG, "resume check: chapter %d, page %d of it, differs: %s; element %d, %d; right page at %d.%d, %d.%d",
                 chapter, page - start, same ? "same pixels" : "pixels differ", element, pageElementIndex[1],
                 rightElement, rightOffset, pageRightElement[1], pageRightOffset[1]);
    }
    useResumes = true;
}

// Every chapter at once, with the progress shown: for the manual's reader.
bool EpubParser::indexChapters()
{
    beginIndexing();
    int64_t shownAt = esp_timer_get_time();
    int chapters = (int)activeBook->chapterPageCounts.size();
    for(int i=0;i<chapters;i++)
    {
        if(esp_timer_get_time() - shownAt >= 2000000)
        {
            shownAt = esp_timer_get_time();
            Device::getInstance().notificationHandler->drawIndexingNotification(activeBook->title, 100 * i / chapters);
        }
        countChapter(i, false);
    }
    Device::getInstance().notificationHandler->endIndexing();
    return true;
}

int EpubParser::getTOCLength()
{
  return get_toc_items_count();
}

int EpubParser::getChapterIndexFromTOCindex(int TOCitemIndex)
{
  return get_spine_index_for_toc_index(TOCitemIndex);
}

int EpubParser::pageSpread(const std::string &path) const
{
  return m_index.side(m_index.indexOf(path));
}

TocAnchors EpubParser::tocAnchors(int chapter)
{
  TocAnchors anchors;
  if (chapter < 0 || chapter >= m_index.spineCount()) return anchors;
  size_t count = 0;
  for (int i = 0; i < m_index.tocCount(); i++)
  {
    TocRecord record = m_index.toc(i);
    count += record.anchored && record.chapter == chapter;
  }
  anchors.entries.reserve(count);   // one block, the chapter's entries' size
  for (int i = 0; i < m_index.tocCount(); i++)
  {
    TocRecord record = m_index.toc(i);
    if (record.anchored && record.chapter == chapter) anchors.entries.emplace_back(record.anchorHash, i);
  }
  // By hash, the first entry of each first, as a map kept the first.
  std::stable_sort(anchors.entries.begin(), anchors.entries.end(),
                   [](const std::pair<uint32_t, int> &a, const std::pair<uint32_t, int> &b) { return a.first < b.first; });
  return anchors;
}

bool EpubParser::tocUnplaced(int chapter)
{
  if (chapter < 0 || chapter >= m_index.spineCount()) return false;
  for (int i = 0; i < m_index.tocCount(); i++)
  {
    TocRecord record = m_index.toc(i);
    if (record.anchored && record.chapter == chapter &&
        (i >= (int)activeBook->tocPages.size() || activeBook->tocPages[i] == -1))
      return true;
  }
  return false;
}

int EpubParser::tocEntryPage(int tocIndex, bool count)
{
  if (tocIndex < 0 || tocIndex >= m_index.tocCount()) return -1;
  int chapter = get_spine_index_for_toc_index(tocIndex);
  if (chapter < 0) return -1;
  if (!m_index.toc(tocIndex).anchored) return getCurrentPageAbsolute(chapter, 0);
  if (count && tocUnplaced(chapter)) countChapter(chapter, false);
  int page = tocIndex < (int)activeBook->tocPages.size() ? activeBook->tocPages[tocIndex] : -1;
  return getCurrentPageAbsolute(chapter, page >= 0 ? page : 0);
}

int EpubParser::getTocIndexFromChapterindex(int chapterIndex)
{
  return get_toc_index_for_spine_index(chapterIndex);
}


// A window of the entries' titles is kept, from a little before the entry asked for, and read
// from the table of contents again when an entry outside it is asked for: the contents list
// asks for those it shows, a page at a time.
std::string EpubParser::getTOCItemTitle(int TOCitemIndex)
{
  if (TOCitemIndex < 0 || TOCitemIndex >= m_index.tocCount()) return "";
  if (m_tocTitlesFirst < 0 || TOCitemIndex < m_tocTitlesFirst || TOCitemIndex >= m_tocTitlesFirst + TOC_TITLE_WINDOW) {
    m_tocTitlesFirst = std::max(0, TOCitemIndex - TOC_TITLE_WINDOW / 4);
    m_tocTitles.assign(TOC_TITLE_WINDOW, std::string());
    struct TitleSink : TocSink {
      int first;
      std::vector<std::string> &titles;
      TitleSink(int first, std::vector<std::string> &titles) : first(first), titles(titles) {}
      void entry(int index, int depth, const std::string &title, const std::string &, const std::string &) override
      {
        if (index < first || index >= first + (int)titles.size()) return;
        // Subchapters are marked with a leading dot.
        titles[index - first] = depth > 0 ? "·" + title : title;
      }
    } sink(m_tocTitlesFirst, m_tocTitles);
    if (!readToc(sink)) ESP_LOGW(TAG, "toc titles: the table of contents could not be read again");
  }
  return m_tocTitles[TOCitemIndex - m_tocTitlesFirst];
}

bool EpubParser::readToc(TocSink &sink)
{
  switch (m_tocSource) {
  case TocSource::Ncx: return parse_toc_ncx_file(sink);
  case TocSource::Nav: return parse_nav_file(sink);
  default: return false;
  }
}

int EpubParser::spineIndexOf(const std::string &href) const
{
  return m_index.indexOf(href);
}

const std::string &EpubParser::get_title()
{
  return m_title;
}

const std::string &EpubParser::get_author()
{
  return m_author;
}

const std::string &EpubParser::get_cover_image_item()
{
  return m_cover_image_item;
}


// Fonts are obfuscated by XORing their first bytes with a key from the book's identifiers.
// The IDPF scheme XORs the first 1040 bytes with the SHA-1 of the unique identifier less
// white space, and Adobe's XORs the first 1024 bytes with the 16 bytes of the uuid. Any
// other algorithm is encryption, which the reader cannot undo.
bool EpubParser::font_obfuscation(const std::string &path, size_t &length, std::vector<uint8_t> &key)
{
  length = 0;
  key.clear();
  // The first entry of encryption.xml naming the font, read as the file streams, once a font
  // (cache_font keeps what it found): the list may name every file of the book. Most books
  // have no encryption.xml; look before reading, which logs a missing file.
  std::string algorithm;
  bool listed = false;
  if (zip.has_file("META-INF/encryption.xml"))
  {
    EncryptionStream entries;
    entries.entry = [&](const char *method, const char *uri) {
      if (!listed && method && uri && normalise_path(uri) == path) algorithm = method, listed = true;
    };
    if (!readStreamed(zip, "META-INF/encryption.xml", entries)) listed = false;
  }
  if (listed)
  {
    if (algorithm == "http://www.idpf.org/2008/embedding")
    {
      std::string id;
      for (char c : m_uniqueIdentifier) if (c != ' ' && c != '\t' && c != '\r' && c != '\n') id += c;
      key.resize(20);
      Hash::sha1(id.data(), id.size(), key.data());
      length = 1040;
      return true;
    }
    if (algorithm == "http://ns.adobe.com/pdf/enc#RC")
    {
      std::string hex;
      for (char c : m_uuid) if (isxdigit((unsigned char)c)) hex += c;
      if (hex.size() < 32) return false;
      for (int i = 0; i < 16; i++) key.push_back(strtol(hex.substr(2 * i, 2).c_str(), nullptr, 16));
      length = 1024;
      return true;
    }
    ESP_LOGW(TAG, "%s is encrypted (%s), not merely obfuscated", path.c_str(), algorithm.c_str());
    return false;
  }
  return true;
}

std::string EpubParser::cache_font(const std::string &item_href, int &fontClass)
{
  std::string path = normalise_path(item_href);
  auto known = m_cachedFonts.find(path);
  if (known != m_cachedFonts.end())
  {
    fontClass = known->second.second;
    return known->second.first;
  }
  std::string cached;
  uint32_t crc;
  size_t size, length;
  std::vector<uint8_t> key;
  fontClass = 0;
  if (!zip.file_info(path.c_str(), crc, size)) ESP_LOGW(TAG, "The book has no font %s", path.c_str()); // CSS falls back to the next family
  else if (font_obfuscation(path, length, key))
  {
    // The cache key is the font's CRC-32 and size from the zip directory, so books sharing a
    // font share its cache file. An obfuscated font's key also names its obfuscation key.
    char name[32];
    int n = snprintf(name, sizeof(name), "%08lx%08lx", (unsigned long)crc, (unsigned long)size);
    if (length) snprintf(name + n, sizeof(name) - n, "-%08lx", (unsigned long)mz_crc32(MZ_CRC32_INIT, key.data(), key.size()));
    cached = BookFontCache::find(name, fontClass);
    if (cached.empty())
      cached = BookFontCache::add(name, size, [&](FILE *file) {
        std::vector<uint8_t> piece;
        return zip.extract_to(path.c_str(), [&](size_t offset, const uint8_t *data, size_t count) {
          if (offset < length)
          {
            piece.assign(data, data + count);
            for (size_t i = 0; i < count && offset + i < length; i++) piece[i] ^= key[(offset + i) % key.size()];
            data = piece.data();
          }
          return fwrite(data, 1, count, file) == count;
        });
      }, fontClass);
  }
  m_cachedFonts[path] = {cached, fontClass};
  return cached;
}

// The cache holds at most this much, the least recently used file going first.
// Other files read whole (style sheets), now that chapters are read through ChapterReader.
// Without PSRAM, up to the cache pool's budget, which the other caches of content share.
static CacheStats::Counter itemStats("items", BOARD_PSRAM ? 256 * 1024 : BOARD_CACHE_POOL);   // its cap

EpubParser::~EpubParser()
{
  Device::getInstance().renderer->fontHandler.withdrawBookFonts(this);
  releaseCaches();
  CachePool::leave(m_itemMember);
  CachePool::leave(m_chapterMember);
}

EpubParser::ItemMember::ItemMember(EpubParser *epub) : CachePool::Member(itemStats, 0), epub(epub) {}

uint64_t EpubParser::ItemMember::oldest()
{
  uint64_t when = UINT64_MAX;
  for (const CachedItem &item : epub->m_itemCache)
    if (!item.pins) when = std::min(when, item.used);
  return when;
}

void EpubParser::ItemMember::evictOldest()
{
  auto &cache = epub->m_itemCache;
  auto oldest = cache.end();
  for (auto item = cache.begin(); item != cache.end(); ++item)
    if (!item->pins && (oldest == cache.end() || item->used < oldest->used)) oldest = item;
  if (oldest == cache.end()) return;
  CachePool::removed(*this, oldest->size + 1);
  memoryFree(oldest->data);
  cache.erase(oldest);
  itemStats.holds(held, cache.size());
}

bool EpubParser::releaseCaches()
{
  // All but an item being copied out.
  bool held = false;
  for (auto item = m_itemCache.begin(); item != m_itemCache.end();)
    if (item->pins) ++item;
    else {
      memoryFree(item->data);
      CachePool::removed(m_itemMember, item->size + 1);
      item = m_itemCache.erase(item);
      held = true;
    }
  if (held) itemStats.dropped();
  itemStats.holds(m_itemMember.held, m_itemCache.size());
  // Chapters being read are let go when their reading ends.
  for (auto at = m_chapterCache.begin(); at != m_chapterCache.end();)
  {
    ChapterText *chapter = *at++;
    if (chapter->readers) { chapter->discard = true; continue; }
    held = true;
    dropChapter(chapter);
  }
  return held;
}

// Chapters' text kept, in blocks of this size, within this budget; and at most this many
// chapters kept partly, each with its stream paused where its last reading stopped.
static const size_t CHAPTER_BLOCK = 64 * 1024;
// A chapter's last block holds only what is left of it, so a short chapter takes its size
// of the budget rather than a whole block.
static size_t blockBytes(size_t chapterSize, size_t block)
{
  return std::min(CHAPTER_BLOCK, chapterSize - block * CHAPTER_BLOCK);
}
static const int CHAPTER_STREAMS = 2;
// Hits are readings of a chapter kept, whole or in part; misses, those of one not kept, and
// missBytes every byte inflated, for a kept chapter's rest too; drops, chapters let go before
// all was kept (memory short, or a stream given up), or all at once.
// Without PSRAM, up to the cache pool's budget, which the other caches of content share: a
// chapter is kept while they leave room for it.
static CacheStats::Counter chapterStats("chapters", BOARD_PSRAM ? 1024 * 1024 : BOARD_CACHE_POOL);   // its cap

EpubParser::ChapterMember::ChapterMember(EpubParser *epub) : CachePool::Member(chapterStats, 0), epub(epub) {}

// The least recently read chapter no reading holds.
uint64_t EpubParser::ChapterMember::oldest()
{
  uint64_t when = UINT64_MAX;
  for (ChapterText *chapter : epub->m_chapterCache)
    if (!chapter->readers) when = std::min(when, chapter->used);
  return when;
}

void EpubParser::ChapterMember::evictOldest()
{
  ChapterText *found = nullptr;
  for (ChapterText *chapter : epub->m_chapterCache)
    if (!chapter->readers && (!found || chapter->used < found->used)) found = chapter;
  if (found) epub->dropChapter(found);
}

void EpubParser::dropChapter(ChapterText *chapter)
{
  for (uint8_t *block : chapter->blocks) memoryFree(block);
  CachePool::removed(m_chapterMember, chapter->size);
  m_chapterBytes -= chapter->size;   // reserved whole as it was first kept
  m_chapterCache.erase(std::find(m_chapterCache.begin(), m_chapterCache.end(), chapter));
  delete chapter;
  chapterStats.holds(m_chapterBytes, m_chapterCache.size());
}

std::unique_ptr<ByteSource> EpubParser::openChapterAt(const std::string &path, size_t offset)
{
  std::unique_ptr<ByteSource> source = openChapterSource(normalise_path(path));
  if (source && !source->seek(offset)) source.reset();
  return source;
}

void EpubParser::closeView()
{
  releaseCaches();
  std::unordered_map<std::string, StyleSheet>().swap(m_styleSheets);
  std::vector<std::string>().swap(m_tocTitles);
  m_tocTitlesFirst = -1;
}

std::unique_ptr<ByteSource> EpubParser::openItem(const std::string &path)
{
  return zip.open_stream(path.c_str());
}

std::unique_ptr<ByteSource> EpubParser::openChapterSource(const std::string &path)
{
  return zip.open_stream(path.c_str());
}

EpubParser::ChapterReader::ChapterReader(EpubParser *epub, const std::string &item_href) : epub(epub)
{
  ProfileSpan span(PROFILE_CHAPTER);
  std::string path = normalise_path(item_href);
  for (ChapterText *chapter : epub->m_chapterCache)
    // A chapter kept in part has one stream, so one reader.
    if (chapter->path == path && !chapter->discard && (chapter->complete() || !chapter->readers))
    {
      kept = chapter;
      chapterStats.hit();
      chapter->readers++;
      chapter->used = CachePool::tick();
      length = chapter->size;
      return;
    }
  stream = epub->openChapterSource(path);
  if (!stream)
  {
    ESP_LOGE(TAG, "Failed to read item %s", path.c_str());
    return;
  }
  chapterStats.miss();
  length = stream->size();
  // Kept as it is inflated if it fits, the chapters read least recently giving way.
  size_t need = length;
  if (need > chapterStats.budget || length == 0) return;
  // Nor while it is kept in part and being read already (a spread laid out within the
  // layout of another): that reading keeps it.
  for (ChapterText *chapter : epub->m_chapterCache)
    if (chapter->path == path && !chapter->discard) return;
  auto oldest = [&](bool streaming) {
    ChapterText *found = nullptr;
    for (ChapterText *chapter : epub->m_chapterCache)
      if (!chapter->readers && (!streaming || chapter->rest) && (!found || chapter->used < found->used)) found = chapter;
    return found;
  };
  // The chapters read least recently past the cap, and the cache pool's least recently used
  // past its budget, give way.
  if (!CachePool::makeRoom(epub->m_chapterMember, need)) return;
  int streams = 0;
  for (ChapterText *chapter : epub->m_chapterCache) streams += chapter->rest != nullptr;
  if (streams >= CHAPTER_STREAMS)
  {
    ChapterText *chapter = oldest(true);
    if (!chapter) return;
    epub->dropChapter(chapter);
    chapterStats.dropped();
  }
  kept = new ChapterText();
  kept->path = path;
  kept->size = length;
  kept->rest = std::move(stream);
  // Its whole size counts against the budget from now, so a chapter kept in part cannot
  // grow past it as it is read on.
  epub->m_chapterBytes += length;
  CachePool::added(epub->m_chapterMember, length);
  kept->readers = 1;
  kept->used = CachePool::tick();
  epub->m_chapterCache.push_back(kept);
  chapterStats.holds(epub->m_chapterBytes, epub->m_chapterCache.size());
}

EpubParser::ChapterReader::~ChapterReader()
{
  if (!kept) return;
  kept->readers--;
  if (!kept->readers && kept->discard)
  {
    epub->dropChapter(kept);
    chapterStats.dropped();
  }
}

long EpubParser::ChapterReader::read(void *reader, char *buffer, size_t size)
{
  return static_cast<ChapterReader *>(reader)->readSome(buffer, size);
}

long EpubParser::ChapterReader::readSome(char *buffer, size_t size)
{
  if (position >= length) return 0;
  size = std::min(size, length - position);
  if (!kept)
  {
    size_t n = stream->read(reinterpret_cast<uint8_t *>(buffer), size);
    if (n == 0) return -1;   // shorter than the zip said: damaged
    chapterStats.missBytes += n;
    position += n;
    return (long)n;
  }
  if (position < kept->filled)
  {
    size = std::min(size, kept->filled - position);
    size_t done = 0;
    while (done < size)
    {
      size_t block = (position + done) / CHAPTER_BLOCK, at = (position + done) % CHAPTER_BLOCK;
      size_t n = std::min(size - done, CHAPTER_BLOCK - at);
      memcpy(buffer + done, kept->blocks[block] + at, n);
      done += n;
    }
    position += done;
    return (long)done;
  }
  // Past what is kept: inflated on, where the stream stands. A kept chapter that stopped
  // being kept (memory ran short) has its stream ahead of what is kept, at this reader's
  // position, as no other reader shares it.
  size_t n = kept->rest ? kept->rest->read(reinterpret_cast<uint8_t *>(buffer), size) : 0;
  if (n == 0)
  {
    // Shorter than the zip said: damaged, and not to be read from the cache again.
    kept->discard = true;
    return -1;
  }
  chapterStats.missBytes += n;
  if (!kept->discard && kept->filled == position)
  {
    // The chapter has a reader, this one, so it is not given up as its blocks are made.
    size_t done = 0;
    while (done < n)
    {
      size_t block = (position + done) / CHAPTER_BLOCK, at = (position + done) % CHAPTER_BLOCK;
      if (block == kept->blocks.size())
      {
        size_t bytes = blockBytes(kept->size, block);
        // A cache's (Memory::kept), within its pool's pages: without PSRAM, taken from the heap
        // it was a cache in the memory left for the other tasks.
        uint8_t *more = (uint8_t *)memoryCacheAllocate(bytes);
        if (!more)
        {
          kept->discard = true;
          break;
        }
        kept->blocks.push_back(more);
      }
      size_t take = std::min(n - done, CHAPTER_BLOCK - at);
      memcpy(kept->blocks[block] + at, buffer + done, take);
      done += take;
    }
    kept->filled += done;
    if (kept->complete()) kept->rest.reset();   // its buffers, no longer needed
  }
  position += n;
  return (long)n;
}

// The caller frees what it is given and may write into it (the parser does, parsing in place),
// so a file in the cache is copied, its null terminator with it.
uint8_t *EpubParser::get_item_contents(const std::string &item_href, size_t *size)
{
  ProfileSpan span(PROFILE_CHAPTER);
  std::string path = normalise_path(item_href);
  for (auto &item : m_itemCache)
    if (item.path == path)
    {
      // Pinned while its copy is made, which may have the other items give way (it returns
      // null rather than throwing).
      item.pins++;
      uint8_t *copy = (uint8_t *)memoryAllocate(item.size + 1);   // freed with memoryFree
      item.pins--;
      if (!copy) break;
      memcpy(copy, item.data, item.size + 1);
      item.used = CachePool::tick();
      if (size) *size = item.size;
      itemStats.hit();
      return copy;
    }
  size_t length = 0;
  auto content = zip.read_file_to_memory(path.c_str(), &length);
  if (!content)
  {
    ESP_LOGE(TAG, "Failed to read item %s", path.c_str());
    return nullptr;
  }
  itemStats.miss(length);
  // Returned to the caller, but freed should keeping a copy of it throw.
  auto unwindContent = Memory::onUnwind([&] { memoryFree(content); });
  if (size) *size = length;
  // The items used least recently past the cap, and the cache pool's past its budget, give
  // way.
  if (CachePool::makeRoom(m_itemMember, length + 1))
  {
    if (uint8_t *kept = (uint8_t *)memoryCacheAllocate(length + 1))   // a cache's (Memory::kept)
    {
      auto unwindKept = Memory::onUnwind([&] { memoryFree(kept); });
      memcpy(kept, content, length + 1);
      m_itemCache.push_back({path, kept, length, CachePool::tick()});
      CachePool::added(m_itemMember, length + 1);
      itemStats.holds(m_itemMember.held, m_itemCache.size());
    }
  }
  return content;
}

long EpubParser::parseStyleSheet(const std::string &item_href, StyleSheet &sheet, const std::string &base,
                                 Memory::Pool *reading)
{
  std::string path = normalise_path(item_href);
  // Named for the card (StyleSheet::parseStream) by its bytes, as the zip gives their CRC-32
  // and size, and by the path its URLs are resolved against, which its compiled rules hold.
  std::string card;
  uint32_t crc;
  size_t size = 0;
  bool known = zip.file_info(path.c_str(), crc, size);
  if (known)
  {
    uint32_t hash = 2166136261u;   // FNV-1a of the base
    for (unsigned char c : base) hash = (hash ^ c) * 16777619u;
    char name[48];
    snprintf(name, sizeof name, "%08lx-%lu-%08lx", (unsigned long)crc, (unsigned long)size, (unsigned long)hash);
    card = name;
  }
  // Opened, and inflated, only as its text is first read: a sheet compiled for the card
  // already is not read at all. Opened first, The Anatomy of Story's page_styles.css was
  // inflated for each chapter it was linked from, and as memory ran short that cut each
  // chapter short, 5,733 times.
  std::unique_ptr<ByteSource> stream;
  bool opened = false;
  auto open = [&]() {
    if (opened) return stream != nullptr;
    opened = true;
    // Inflated in reading's pool: in the sheet's, kept, a sheet first compiled for the card
    // was refused its 3.7 KB there, cutting As You Wish's chapters short 49 times.
    std::optional<Memory::Region::Use> region;
    if (reading) region.emplace(*reading);
    stream = zip.open_stream(path.c_str());
    if (!stream) ESP_LOGE(TAG, "Failed to read item %s", item_href.c_str());
    else itemStats.miss(stream->size());
    return stream != nullptr;
  };
  if (!known && !open()) return -1;
  sheet.parseStream([&](char *buffer, size_t n) -> size_t {
    if (!open()) return 0;
    return stream->read(reinterpret_cast<uint8_t *>(buffer), n);
  }, base, card, reading);
  if (opened && !stream) return -1;
  return (long)(stream ? stream->size() : size);
}

int EpubParser::get_spine_items_count()
{
  return m_index.spineCount();
}

std::string EpubParser::get_spine_item(int spine_index)
{
  if (spine_index < 0 || spine_index >= m_index.spineCount()) {
      ESP_LOGI(TAG, "get_spine_item index:%d is out_of_range", spine_index);
      spine_index = 0;
  }
  return m_index.href(spine_index);
}

int EpubParser::get_toc_items_count()
{
  return m_index.tocCount();
}

// The spine item a table of contents entry names (found as it was read), or the start of the
// book for one naming nothing in the spine.
int EpubParser::get_spine_index_for_toc_index(int toc_index)
{
  if (toc_index < 0 || toc_index >= m_index.tocCount()) return 0;
  int chapter = m_index.toc(toc_index).chapter;
  if (chapter >= 0) return chapter;
  ESP_LOGI(TAG, "Section not found");
  return 0;
}

// The first table of contents entry naming a spine item, or -1.
int EpubParser::get_toc_index_for_spine_index(int spine_index)
{
  for (int i = 0; i < m_index.tocCount(); i++)
    if (m_index.toc(i).chapter == spine_index) return i;
  ESP_LOGI(TAG, "Section not found");
  return -1;
}



const StyleSheet *EpubParser::styleSheetAfter(const std::string &sequence) const
{
  auto found = m_styleSheets.find(sequence);
  return found == m_styleSheets.end() ? nullptr : &found->second;
}

// A chapter's linked style sheets, parsed, by the sequence of them (htmlParser.cpp counts
// the lookups; misses count the bytes parsed).
CacheStats::Counter styleSheetStats("style sheets");

void EpubParser::keepStyleSheet(const std::string &sequence, const StyleSheet &sheet)
{
  // Without PSRAM, one: each is a copy of its rules' tables and the book's font faces (What
  // If?'s 26, three strings each), and its linked sheets' rules are on the card, so another is
  // soon made again.
  const size_t KEPT = BOARD_PSRAM ? 4 : 1;
  if (m_styleSheets.size() >= KEPT) {
    styleSheetStats.evicted(m_styleSheets.size());
    m_styleSheets.clear();
  }
  m_styleSheets[sequence] = sheet;
  styleSheetStats.holds(0, m_styleSheets.size());
}
