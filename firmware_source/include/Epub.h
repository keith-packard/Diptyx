#pragma once
#include <string>
#include <vector>
#include <unordered_map>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "fileParser.h"
#include "miniCSS.h"

class ZipFile;

class EpubTocEntry
{
public:
  std::string title;
  std::string href;
  std::string anchor;
  int level;
  EpubTocEntry(std::string title, std::string href, std::string anchor, int level) : title(title), href(href), anchor(anchor), level(level) {}
};

class EpubParser: public FileParser
{
private:
  // the title read from the EPUB meta data
  std::string m_title;
  std::string m_sortTitle; // empty when the book gives none
  std::string m_sortAuthor; // likewise
  // the author
  std::string m_author;
  // the cover image
  std::string m_cover_image_item;
  // the ncx file
  std::string m_toc_ncx_item;
  //the nav file (for EPUB3)
  std::string m_nav_item;
  // where is the EPUBfile?
  std::string m_path;
  // the spine of the EPUB file
  std::vector<std::pair<std::string, std::string>> m_spine;
  // the toc of the EPUB file
  std::vector<EpubTocEntry> m_toc;
  // the base path for items in the EPUB file
  std::string m_base_path;
  // find the path for the content.opf file
  bool find_content_opf_file(std::string &content_opf_file);
  bool parse_content_opf(std::string &content_opf_file);
  // Whether META-INF/encryption.xml encrypts any of the spine's documents (DRM), as
  // opposed to obfuscating fonts.
  bool content_encrypted();
  bool parse_toc_ncx_file();
  bool parse_nav_file();
  ZipFile zip;
  std::unordered_map<std::string, StyleSheet> m_styleSheets; // styleSheetAfter's, by sequence

public:
  // Chapters usually link the same style sheets. After a chapter has read a sequence of them
  // (their paths, one per line), the sheet as it stands is kept, so the next chapter linking
  // the same ones copies it rather than reading and parsing them again. A few are kept.
  const StyleSheet *styleSheetAfter(const std::string &sequence) const;
  void keepStyleSheet(const std::string &sequence, const StyleSheet &sheet);
  EpubParser(const std::string& m_path);
  ~EpubParser() {}
  std::string &get_base_path() { return m_base_path; }
  int getCurrentPageInChapter(int currentPage) override;
  int getCurrentChapter(int currentPage) override;
  bool load(Book *activeBook) override;
  bool renderPageToBuffers(int pageNumber, unsigned char *leftScreenBuffer, unsigned char *rightScreenBuffer, int pageCacheIndex=1) override;
  bool renderPreview(int chapter, int element, int offset, unsigned char *buffer) override;
  bool indexChapters() override;
  int getTOCLength() override; 
  int getChapterIndexFromTOCindex(int TOCitemIndex) override;
  int getTocIndexFromChapterindex(int chapterIndex) override;
  std::string getPath() override;
  std::string getCoverImagePath() override;
  std::string getTOCItemTitle(int chapterIndex) override;
  

  const std::string &get_path() const { return m_path; }
  const std::string &get_title();
  const std::string &get_author();
  const std::string &get_cover_image_item();
  uint8_t *get_item_contents(const std::string &item_href, size_t *size = nullptr);

  std::string &get_spine_item(int spine_index);
  int get_spine_item_id(std::string spine_key);
  int get_spine_items_count();

  EpubTocEntry &get_toc_item(int toc_index);
  int get_toc_items_count();
  // work out the section index for a toc index
  int get_spine_index_for_toc_index(int toc_index);
  int get_toc_index_for_spine_index(int spine_index);
};