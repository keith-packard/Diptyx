#pragma once
#include <string>
#include <list>
#include <vector>
#include <unordered_map>
#include <deque>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <memory>
#include <functional>
#include "fileParser.h"
#include "byteSource.h"
#include "allocation.h"
#include "bookIndex.h"
#include "cachePool.h"
#include "miniCSS.h"
#include "tocAnchors.h"

class ZipFile;

// A path within the book with its dot segments resolved, as the zip names its files.
std::string normalise_path(const std::string &path);

// An entry of the table of contents as its reader gives it (EpubParser::readToc): its index in
// the order of a walk of the tree, its depth (0 at the top), its title, its target's spine item
// and the anchor in it, if any.
struct TocSink {
  virtual void entry(int index, int depth, const std::string &title, const std::string &href, const std::string &anchor) = 0;
  virtual ~TocSink() = default;
};

class EpubParser: public FileParser
{
private:
  // the title read from the EPUB meta data
  std::string m_title;
  std::string m_uniqueIdentifier; // the identifier the package names unique, the IDPF font key
  std::string m_uuid;             // a urn:uuid identifier, the Adobe font key
  std::unordered_map<std::string, std::pair<std::string, int>> m_cachedFonts; // cache_font's results, by font
  // Find how a file is obfuscated: its first length bytes are XORed with key, repeated; a
  // length of 0 means it is not obfuscated. This returns false when it is encrypted.
  bool font_obfuscation(const std::string &path, size_t &length, std::vector<uint8_t> &key);
  std::string m_sortTitle; // empty when the book gives none
  std::string m_sortAuthor; // likewise
  std::string m_series;     // the series the book belongs to, or empty
  float m_seriesIndex = 0;  // its place in the series
  std::string m_published;  // when it was published, YYYY, YYYY-MM, or YYYY-MM-DD; or empty
  // the author
  std::string m_author;
  int m_language = -1; // dc:language, as a Hyphenator::languageId, which its chapters' text takes
  // the cover image
  std::string m_cover_image_item;
  // the ncx file
  std::string m_toc_ncx_item;
  //the nav file (for EPUB3)
  std::string m_nav_item;
  // where is the EPUBfile?
  std::string m_path;
  // The spine (each item's path, and the page it asks to begin on, from its itemref's
  // properties, page-spread-left or -right or rendition:page-spread-*: 0 any, 1 left, 2
  // right) and the table of contents, an entry a record of a few bytes: its chapter (spine
  // item, or -1), its depth, and whether it names an element there, by a hash of the id
  // (TocAnchors). Both grow with the book, so without PSRAM they are kept on the card
  // (bookIndex.h). Titles are kept for a window of the entries alone, read from the book again
  // as the window moves (getTOCItemTitle).
  mutable BookIndex m_index;   // read through its cache, which changes as it reads
  using TocRecord = BookIndex::TocRecord;
  std::vector<std::string> m_styleSheetItems;   // without PSRAM, the CSS files to cache as it loads
  enum class TocSource : uint8_t { None, Ncx, Nav } m_tocSource = TocSource::None;
  static const int TOC_TITLE_WINDOW = 32;
  int m_tocTitlesFirst = -1;               // the first entry the window's titles are for, or -1
  // The chapter whose count last ran out of memory, and the presses taken then: it is not
  // counted again before the next press (countChapter).
  int countFailedChapter = -1;
  uint32_t countFailedPresses = 0;
  std::vector<std::string> m_tocTitles;
  int spineIndexOf(const std::string &href) const;
  // the base path for items in the EPUB file
  std::string m_base_path;
  // find the path for the content.opf file
  bool find_content_opf_file(std::string &content_opf_file);
  bool parse_content_opf(std::string &content_opf_file);
  // Whether META-INF/encryption.xml encrypts any of the spine's documents (DRM), as
  // opposed to obfuscating fonts.
  bool content_encrypted();
  bool parse_toc_ncx_file(TocSink &sink);
  bool parse_nav_file(TocSink &sink);
  ZipFile zip;
  std::unordered_map<std::string, StyleSheet> m_styleSheets; // styleSheetAfter's, by sequence

public:
  // Read the table of contents from its source, each entry given to sink; once the book is
  // loaded. Public for the host's checks (layout-check --metadata).
  bool readToc(TocSink &sink);
  // Chapters usually link the same style sheets. After a chapter has read a sequence of them
  // (their paths, one per line), the sheet as it stands is kept, so the next chapter linking
  // the same ones copies it rather than reading and parsing them again. A few are kept.
  const StyleSheet *styleSheetAfter(const std::string &sequence) const;
  void keepStyleSheet(const std::string &sequence, const StyleSheet &sheet);
  // A chapter's text from offset on, read apart from its layout's own reading (an element read
  // again, XMLDocument::ReadAgain): from the card's inflated copy without PSRAM, where seeking
  // is a seek. Null when it cannot be had.
  std::unique_ptr<ByteSource> openChapterAt(const std::string &path, size_t offset);
  // A file of the book (path normalised), inflated as it is read.
  std::unique_ptr<ByteSource> openItem(const std::string &path);
  // A chapter (path normalised) as the layout reads it: its compiled copy when compiling is on
  // (compiledChapter.h), else the book's own.
  std::unique_ptr<ByteSource> openChapterSource(const std::string &path);
  EpubParser(const std::string& m_path);
  ~EpubParser();
  std::string &get_base_path() { return m_base_path; }
  // The book's archive, which its pictures are read from (the compiler's, compiledChapter.cpp).
  ZipFile *zipFile() { return &zip; }
  int getCurrentPageInChapter(int currentPage) override;
  int getCurrentChapter(int currentPage) override;
  // The side a chapter's first page is on: 0 left, 1 right. Chapters begin on the next page,
  // either side, unless the reader asks for each to begin a spread.
  int chapterStartSide(int chapter);
  // A chapter's last page, for page floats deferred from it, or -1 when it is not known.
  int chapterLastPage(int chapter);
  bool load(Book *activeBook) override;
  bool streamTitle(const std::function<void(std::string_view)> &piece) override;
  bool renderPageToBuffers(int pageNumber, unsigned char *leftScreenBuffer, unsigned char *rightScreenBuffer, int pageCacheIndex=1) override;
  // Draw pageNumber and the page after it of its chapter, or pageNumber alone into
  // leftScreenBuffer (single), for a spread whose pages are two chapters'.
  bool renderChapterPages(int pageNumber, unsigned char *leftScreenBuffer, unsigned char *rightScreenBuffer, int pageCacheIndex, bool single);
  bool renderSpread(int pageNumber, unsigned char *leftScreenBuffer, unsigned char *rightScreenBuffer, int pageCacheIndex);
  // The spread just drawn ended its chapter at its left page while the chapter's count was
  // an estimate: its right page belongs to the next chapter.
  bool endedAtLeftPage = false;
  bool continuedPastSpread = false; // the spread just drawn: its chapter went on past it
  bool renderPreview(int chapter, int element, int offset, bool forced, int bidi, int paragraph, unsigned char *buffer) override;
  bool indexChapters() override;
  void beginIndexing() override;
  bool countChapter(int chapter, bool abandonOnInput) override;
  bool compileAhead(int chapter) override;
  bool m_compiledAll = false;   // compileAhead has nothing more to do for the book
  void closeView() override;
  bool compileNeeded(const std::string &path) override;
  bool recordsPageStarts() const override { return true; }
  // Whether spreads are drawn from their pages' starts (Book::pageStarts); off, for testing.
  static bool drawFromPageStarts;
  void locatePosition(int chapter) override;
  // The starts of pages a drawing passed, each page's added where the chapter's known starts
  // end with the page before it.
  void keepPassedStarts(int chapter, const std::vector<std::pair<int, Book::PageStart>> &passed);
  // Without PSRAM, the starts held of the chapters not beside the reading position's let go;
  // kept in a file, none are.
  void dropFarStarts(int positionChapter);
  int renderInEstimatedChapter(int pageNumber, unsigned char *leftScreenBuffer, unsigned char *rightScreenBuffer,
                               int pageCacheIndex, int chapter) override;
  // The spine items' sizes, for estimating their page counts: with PSRAM, found once for the
  // whole spine (chapterSize).
  std::vector<size_t> m_chapterSizes;
  // The files read last, inflated, for get_item_contents to copy rather than read and inflate
  // again: a chapter's style sheets, read again with it.
  // An item kept; pinned while it is copied out (get_item_contents), as the copy's allocation
  // may have the others give way. A list, so one stays where it is as others go.
  struct CachedItem { std::string path; uint8_t *data; size_t size; uint64_t used; int pins = 0; };
  std::list<CachedItem> m_itemCache;
  bool releaseCaches() override;
  // The items' and the chapters' places in the cache pool (cachePool.h), whose order of use
  // their entries take.
  struct ItemMember : CachePool::Member {
    EpubParser *epub;
    explicit ItemMember(EpubParser *epub);
    uint64_t oldest() override;
    void evictOldest() override;
  } m_itemMember{this};
  struct ChapterMember : CachePool::Member {
    EpubParser *epub;
    explicit ChapterMember(EpubParser *epub);
    uint64_t oldest() override;
    void evictOldest() override;
  } m_chapterMember{this};
  // Chapters' text, inflated, kept for the next reading of them (a spread laid out again, or
  // the next, reads its chapter again from its start): in blocks, so no chapter needs one
  // large allocation, within a fixed budget, the least recently read going first. A reading
  // that stops early (a spread is laid out once its pages are) leaves the chapter kept as far
  // as it went, with its inflating stream paused there, so the next reading takes what is
  // kept and inflates on from there, rather than inflating the chapter again from its start;
  // only a few chapters keep a stream, as each holds miniz's buffers. A chapter larger than
  // the budget is inflated afresh each time it is read, never held whole.
  struct ChapterText {
    std::string path;
    size_t size = 0;
    size_t filled = 0;                  // the bytes kept, from the start
    // Added to as the chapter is read in a layout, and kept after it, from the heap as the
    // blocks themselves are (Memory::Mode).
    std::vector<uint8_t *, Memory::Mode<uint8_t *>> blocks;
    std::unique_ptr<ByteSource> rest;   // inflates on from filled, until all is kept
    uint64_t used = 0;                  // in the cache pool's order of use
    int readers = 0;
    bool discard = false;
    bool complete() const { return filled == size; }
  };
  // A list, so a release while one is added (its node allocated) finds it whole; a chapter
  // with readers is never given up, only marked to be (discard).
  std::list<ChapterText *> m_chapterCache;
  size_t m_chapterBytes = 0;
  void dropChapter(ChapterText *chapter);
  // One reading of a chapter, from the cache or the zip; an xml::Source.
  class ChapterReader {
  public:
    ChapterReader(EpubParser *epub, const std::string &path);
    ~ChapterReader();
    bool ok() const { return kept || stream; }
    size_t size() const { return length; }
    size_t consumed() const { return position; }   // bytes read so far
    static long read(void *reader, char *buffer, size_t size);
  private:
    long readSome(char *buffer, size_t size);
    EpubParser *epub;
    ChapterText *kept = nullptr;          // read from its blocks, then inflated on and kept
    std::unique_ptr<ByteSource> stream;   // a chapter not kept
    size_t length = 0, position = 0;
  };
  // A chapter's reading resumed at a resume point (Book::Resume): its text up to its body,
  // the text reopening the elements open there, then its text from the resume point on, what
  // lies between read and passed over (inflating is cheap beside parsing). An xml::Source.
  struct ResumeReader {
    ChapterReader *text;
    const Book::Resume *resume;
    long long given = 0;     // the chapter's bytes given or passed over
    size_t reopened = 0;     // the reopening text's bytes given
    static long read(void *reader, char *buffer, size_t size);
  };
  // Whether spreads are laid out from resume points where there are; off, for checking them.
  static bool useResumes;
  int resumesTaken = 0;   // spreads laid out from a resume point
  // Draw every spread of a chapter with and without its resume points, as the console's
  // "resume check" asks, counting the spreads, those resumed, and those that differ.
  void checkResumes(int chapter, int &spreads, int &resumed, int &differ) override;
  // A spine item's size, uncompressed, 0 for one not in the zip. Without PSRAM it is looked up
  // in the zip's directory each time, so nothing held grows with the spine: a book of 1,000
  // chapters asked for 24 KB at once for the list of their paths, and did not open.
  size_t chapterSize(int chapter);
  // Set a chapter's page count, moving the reading position and the bookmarks after it.
  void setChapterPages(int chapter, int pages);
  int getTOCLength() override; 
  int getChapterIndexFromTOCindex(int TOCitemIndex) override;
  int getTocIndexFromChapterindex(int chapterIndex) override;
  std::string getPath() override;
  std::string getCoverImagePath() override;
  std::string getTOCItemTitle(int chapterIndex) override;
  int tocEntryPage(int tocIndex, bool count) override;
  // The page the spine item at this path asks to begin on: 0 any, 1 left (verso), 2 right.
  int pageSpread(const std::string &path) const;
  // The entries naming elements in a chapter, by their ids' hashes, to their indexes.
  TocAnchors tocAnchors(int chapter);
  // Whether a chapter has entries naming its elements that have not been looked for.
  bool tocUnplaced(int chapter);
  

  const std::string &get_path() const { return m_path; }
  // Find a font of the book's in the book font cache, adding it if it is not there. The
  // font is decompressed to the cache with the obfuscation META-INF/encryption.xml lists
  // for it undone (the IDPF and Adobe schemes). This returns the cached font's path and its
  // OutlineFont::Class, or an empty path when the font cannot be cached, and so is not used.
  std::string cache_font(const std::string &item_href, int &fontClass);
  const std::string &get_title();
  const std::string &get_author();
  const std::string &get_cover_image_item();
  uint8_t *get_item_contents(const std::string &item_href, size_t *size = nullptr);
  // Parse a style sheet of the book into sheet as it is read (StyleSheet::parseStream); its
  // size, or -1 when it cannot be read.
  long parseStyleSheet(const std::string &item_href, StyleSheet &sheet, const std::string &base);

  std::string get_spine_item(int spine_index);
  int get_spine_item_id(std::string spine_key);
  int get_spine_items_count();

  int get_toc_items_count();
  // work out the section index for a toc index
  int get_spine_index_for_toc_index(int toc_index);
  int get_toc_index_for_spine_index(int spine_index);
};