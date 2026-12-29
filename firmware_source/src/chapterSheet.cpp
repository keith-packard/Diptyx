/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of this
 * software and associated documentation files (the "Software"), to deal in the Software
 * without restriction, including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
 * to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or
 * substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
 * PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
 * FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

#include "chapterSheet.h"
#include "Epub.h"
#include "byteSource.h"
#include "allocation.h"
#include "board.h"
#include "cacheStats.h"
#include "xmlTree.h"
#include <esp_log.h>
#include <algorithm>
#include <string.h>

extern CacheStats::Counter styleSheetStats;
// Style sheets parsed again at each reading of a chapter, as nothing keeps them: a chapter's
// own <style> sheets, and the sheets it links after one.
static CacheStats::Counter inlineStyleStats("chapter style sheets");
static const char *TAG = "chapterSheet";
// Without PSRAM, a chapter's <style> block up to this long is parsed into memory; a longer one
// is kept on the card.
static const size_t INLINE_IN_MEMORY = 2048;

void ChapterSheet::readStyle(const xml::XMLElement &element)
{
  for (const xml::XMLNode *child = element.FirstChild(); child; child = child->NextSibling())
    if (child->ToText()) {
      const char *text = child->Value();
      size_t length = strlen(text);
      inlineStyleStats.miss(length);
      // A short block is parsed into memory, which it takes little of (many chapters carry
      // one of a rule or two, as much as a sheet's file on the card takes for its chains).
      if (BOARD_PSRAM || length <= INLINE_IN_MEMORY) {
        sheet.parse(text, basePath);
        continue;
      }
      // Without PSRAM, a longer one is kept on the card as a linked sheet is
      // (StyleSheet::parseStream), named by its text and the chapter's path, which its URLs
      // are resolved against.
      uint32_t hash = 2166136261u, baseHash = 2166136261u;   // FNV-1a
      for (size_t i = 0; i < length; i++) hash = (hash ^ (unsigned char)text[i]) * 16777619u;
      for (unsigned char c : basePath) baseHash = (baseHash ^ c) * 16777619u;
      char name[48];
      snprintf(name, sizeof name, "i%08lx-%lu-%08lx", (unsigned long)hash, (unsigned long)length, (unsigned long)baseHash);
      // In kept, as a linked sheet's are: its sheet on the card is listed for every sheet.
      Memory::Region::Use region(Memory::kept);
      size_t at = 0;
      sheet.parseStream([&](char *buffer, size_t size) {
        size_t n = std::min(size, length - at);
        memcpy(buffer, text + at, n);
        at += n;
        return n;
      }, basePath, name, region.was);
    }
  shared = false; // no other chapter has this sheet
}

void ChapterSheet::readStyleText(const std::function<bool(const Pieces &each)> &text)
{
  // Named as readStyle names a long one, by its text and the chapter's path, so the same text
  // held or not finds the same sheet on the card.
  uint32_t hash = 2166136261u, baseHash = 2166136261u;   // FNV-1a
  size_t length = 0;
  std::string kept;
  bool fits = true;
  if (!text([&](const char *piece, size_t n) {
        for (size_t i = 0; i < n; i++) hash = (hash ^ (unsigned char)piece[i]) * 16777619u;
        length += n;
        if (fits && kept.size() + n <= INLINE_IN_MEMORY) kept.append(piece, n);
        else if (fits) {
          fits = false;
          std::string().swap(kept);
        }
      }))
    return;
  inlineStyleStats.miss(length);
  shared = false; // no other chapter has this sheet
  if (fits) {
    sheet.parse(kept, basePath);
    return;
  }
  for (unsigned char c : basePath) baseHash = (baseHash ^ c) * 16777619u;
  char name[48];
  snprintf(name, sizeof name, "i%08lx-%lu-%08lx", (unsigned long)hash, (unsigned long)length, (unsigned long)baseHash);
  // Read only if the sheet is not on the card yet: its text given again into a file, which
  // the sheet is read from as it streams.
  static const char *SPILL = "/sdcard/book_data/style.tmp";
  FILE *spill = nullptr;
  bool spilled = false;
  auto unwind = Memory::onUnwind([&] { if (spill) fclose(spill); remove(SPILL); });
  Memory::Region::Use region(Memory::kept);
  sheet.parseStream([&](char *buffer, size_t size) -> size_t {
    if (!spilled) {
      spilled = true;
      FILE *out = fopen(SPILL, "wb");
      bool wrote = true;
      bool given = out && text([&](const char *piece, size_t n) {
        if (fwrite(piece, 1, n, out) != n) wrote = false;
      });
      bool ok = given && wrote;
      if (out) ok = fclose(out) == 0 && ok;
      spill = ok ? fopen(SPILL, "rb") : nullptr;
      if (!spill) ESP_LOGW(TAG, "%s: the style's text could not be kept on the card", name);
    }
    return spill ? fread(buffer, 1, size, spill) : 0;
  }, basePath, name, region.was);
  if (spill) fclose(spill);
  spill = nullptr;
  if (spilled) remove(SPILL);
}

bool ChapterSheet::readStyleAt(const xml::XMLElement &element, const std::function<std::unique_ptr<ByteSource>()> &open)
{
  xml::XMLDocument *doc = const_cast<xml::XMLDocument *>(element.GetDocument());
  if (!doc || !doc->CanReadAgain() || element.FirstChild() || element.StartOffset() < 0) return false;
  readStyleText([&](const Pieces &each) {
    std::unique_ptr<ByteSource> source = open();
    if (!source) return false;
    // Its own text alone, as readStyle reads the element's text children.
    struct Text : xml::XMLVisitor {
      const Pieces &each;
      explicit Text(const Pieces &each) : each(each) {}
      bool VisitEnter(const xml::XMLElement &, const xml::XMLAttribute *) override { return false; }
      bool Visit(const xml::XMLText &text) override
      {
        each(text.Value(), strlen(text.Value()));
        return true;
      }
    } pieces(each);
    struct Read {
      static long more(void *context, char *buffer, size_t size)
      {
        return (long)static_cast<ByteSource *>(context)->read(reinterpret_cast<uint8_t *>(buffer), size);
      }
    };
    xml::XMLError result = doc->ReadAgain(const_cast<xml::XMLElement &>(element), Read::more, source.get(), &pieces);
    if (result != xml::XML_SUCCESS) ESP_LOGW(TAG, "<style> at %lld could not be read again", element.StartOffset());
    return result == xml::XML_SUCCESS;
  });
  return true;
}

bool ChapterSheet::readLink(const xml::XMLElement &element)
{
  const char *rel = element.Attribute("rel");
  if (!rel) return false;
  ESP_LOGD(TAG, "link found in chapter: %s", rel);
  if (strcmp(rel, "stylesheet") != 0) return false;
  const char *href = element.Attribute("href");
  if (!href) return false;
  std::string hrefStr = attributePath(href);
  if (hrefStr.size() < 4 || hrefStr.compare(hrefStr.size() - 4, 4, ".css") != 0) return false;
  ESP_LOGD(TAG, "css stylesheet found in chapter: %s", href);
  std::string cssPath = resolve_relative_path(basePath, hrefStr, epub->get_base_path());
  ESP_LOGD(TAG, "css path: %s", cssPath.c_str());
  std::string next = sequence + cssPath + "\n";
  const StyleSheet *kept = shared ? epub->styleSheetAfter(next) : nullptr;
  if (shared) {
    if (kept) styleSheetStats.hit();
    else styleSheetStats.miss();
  }
  if (kept) {
    sheet = *kept;
  } else {
    // Made in the kept region, out of the pass's arena (Memory::kept): kept for the book's
    // later chapters, or, a sheet of its own, freed from there with it. Its sheets on the card
    // are shared by every sheet linking them, and listed for as long as any does, so a
    // compiler's, made in its arena, held that arena's pages and its heap's slot after it.
    Memory::Region::Use region(Memory::kept);
    // Read as it streams in, never held whole (none on the web).
    long size = cssPath.empty() ? -1 : epub->parseStyleSheet(cssPath, sheet, cssPath, region.was);
    if (size >= 0) {
      if (shared) styleSheetStats.missBytes += size;
      else inlineStyleStats.miss(size);
    }
    if (shared) epub->keepStyleSheet(next, sheet);
  }
  sequence = next;
  return true;
}
