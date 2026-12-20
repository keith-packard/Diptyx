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

// The library's books in the catalog on the card, a run a batch (libraryCatalog.h).
#include "libraryCatalog.h"
#include "allocation.h"
#include "bookHandler.h"
#include "device.h"
#include "SDCard.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <algorithm>
#include <dirent.h>
#include <memory>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

bool checkValidFileExtension(const char *filename);   // bookHandler.cpp

static const char *TAG = "libraryCatalog";
static const char *CATALOG_DIR = "/sdcard/book_data/catalog";
// Books a run: the entries gathered before a run is written, each its strings and keys
// (about 800 bytes a book).
static const size_t BATCH = 16;
// Runs read at once hold a file each, of the card's eight; more than this, and the library
// is not read (merging runs into larger ones is to come).
static const size_t MAX_RUNS = 5;

namespace LibraryCatalog {
namespace {

std::vector<std::unique_ptr<Catalog::Run>> runs;

std::string runPath(int n) { return std::string(CATALOG_DIR) + "/run-" + std::to_string(n); }

// A book file found on the card.
struct Found {
    std::string path;
    uint64_t size;
    time_t modified;
};

// The card's books, each folder read once in one pass (SDCard::readDirectory), skipping what
// the library's listing skips (BookHandler::listBooks): the fonts, the books' records, and
// the hyphenation patterns, and a folder seen already (a damaged card's loops).
void findBooks(std::vector<Found> &found)
{
    Device &dev = Device::getInstance();
    if (!dev.sd) return;
    std::set<uint32_t> seen;
    std::vector<std::string> pending{"/sdcard"};
    while (!pending.empty()) {
        std::string dir = std::move(pending.back());
        pending.pop_back();
        uint32_t cluster = 0;
        std::vector<SDCard::DirectoryEntry> entries;
        if (!dev.sd->readDirectory(dir, cluster, entries)) continue;
        if (cluster && !seen.insert(cluster).second) continue;
        for (const SDCard::DirectoryEntry &entry : entries) {
            // Hidden ones too: other firmware's caches (CrossInk's .crosspoint holds text
            // files, which would be listed as books).
            if (entry.name.empty() || entry.name[0] == '.') continue;
            std::string path = dir + "/" + entry.name;
            if (entry.directory) {
                // And the X3's own firmware's cache, whose reading times are text files.
                if (entry.name != "fonts" && entry.name != "book_data" && entry.name != "hyphenation" && entry.name != "XTCache")
                    pending.push_back(path);
            } else if (checkValidFileExtension(entry.name.c_str()))
                found.push_back({path, entry.size, entry.modified});
        }
    }
    std::sort(found.begin(), found.end(), [](const Found &a, const Found &b) { return a.path < b.path; });
}

// The runs on the card, opened, in order; false if one cannot be.
bool openRuns()
{
    runs.clear();
    for (int n = 1;; n++) {
        struct stat st;
        if (stat(runPath(n).c_str(), &st) != 0) return true;
        if (runs.size() >= MAX_RUNS) return false;
        auto run = std::make_unique<Catalog::Run>();
        if (!run->open(runPath(n))) return false;
        runs.push_back(std::move(run));
    }
}

// Whether the runs together list exactly these books, each at its size and time.
bool listsExactly(const std::vector<Found> &found)
{
    std::vector<std::pair<std::string, std::pair<uint32_t, uint32_t>>> listed;
    Catalog::Book book;
    for (auto &run : runs)
        for (uint32_t n = 0; n < run->count(); n++) {
            if (!run->book(n, book)) return false;
            listed.push_back({book.path, {book.fileSize, book.fileTime}});
        }
    if (listed.size() != found.size()) return false;
    std::sort(listed.begin(), listed.end());
    for (size_t i = 0; i < found.size(); i++)
        if (listed[i].first != found[i].path || listed[i].second.first != (uint32_t)found[i].size ||
            listed[i].second.second != (uint32_t)found[i].modified)
            return false;
    return true;
}

// Every run file removed, the catalog's folder left.
void removeRuns()
{
    runs.clear();
    for (int n = 1;; n++)
        if (unlink(runPath(n).c_str()) != 0) break;
}

} // namespace

int update(void (*progress)(int done, int of))
{
    int64_t from = esp_timer_get_time();
    std::vector<Found> found;
    findBooks(found);
    if (openRuns() && listsExactly(found)) {
        ESP_LOGI(TAG, "%u books, as catalogued in %u runs, checked in %lld ms", (unsigned)found.size(), (unsigned)runs.size(),
                 (long long)((esp_timer_get_time() - from) / 1000));
        return (int)found.size();
    }
    removeRuns();
    mkdir(CATALOG_DIR, 0777);
    BookHandler &handler = *Device::getInstance().bookHandler;
    std::vector<Catalog::Book> batch;
    int written = 0, run = 0;
    // Each book is read in an arena, given back whole before the next, so reading one book
    // after another leaves no holes in the heap: without it, the X3's heap broke up into
    // pieces too small for a later book's package. What is kept, the book's entry, and the
    // batch, are made outside it.
    size_t peakChunks = 0, peakUse = 0;
    {
    Memory::Arena arena;
    for (size_t i = 0; i < found.size(); i++) {
        if (progress) progress((int)i, (int)found.size());
        {
            Catalog::Book book;
            bool got = handler.catalogEntry(found[i].path, found[i].size, found[i].modified, book);
            Memory::Arena::Pause pause;
            if (got) batch.push_back(book);
        }
        peakChunks = std::max(peakChunks, arena.peakChunks());
        peakUse = std::max(peakUse, arena.peakUse());
        if (!arena.reset()) {
            ESP_LOGW(TAG, "%s: blocks are held in the arena after it was read", found[i].path.c_str());
            static int reported = 0;
            if (reported++ < 2) arena.reportHeld("catalog");   // TEMPORARY
        }
        if (batch.size() == BATCH || (i + 1 == found.size() && !batch.empty())) {
            Memory::Arena::Pause pause;
            run++;
            size_t count = batch.size();
            if (!Catalog::writeRun(runPath(run), run, run, 0, batch)) {
                ESP_LOGE(TAG, "the catalog's run %d could not be written", run);
                return -1;
            }
            written += (int)count;
            std::vector<Catalog::Book>().swap(batch);
        }
    }
    }   // the arena given back, before the runs are opened from the heap
    ESP_LOGI(TAG, "a book's reading took at most %u bytes of the arena's chunks, %u of them in use at once",
             (unsigned)peakChunks, (unsigned)peakUse);
    if (!openRuns()) return -1;
    ESP_LOGI(TAG, "%d books catalogued in %d runs, in %lld ms", written, run, (long long)((esp_timer_get_time() - from) / 1000));
    return written;
}

bool forEach(Catalog::Order order, const std::function<bool(const Catalog::Book &book, const std::string &key)> &each)
{
    // A cursor in each run, the least key first, as a merge takes them.
    struct Cursor {
        Catalog::Run *run;
        uint32_t position;
        std::string key;
    };
    std::vector<Cursor> cursors;
    for (auto &run : runs)
        if (run->count()) cursors.push_back({run.get(), 0, run->keyAt(order, 0)});
    Catalog::Book book;
    while (!cursors.empty()) {
        auto least = std::min_element(cursors.begin(), cursors.end(), [](const Cursor &a, const Cursor &b) { return a.key < b.key; });
        uint32_t number = least->run->bookAt(order, least->position);
        if (!least->run->book(number, book)) return false;
        if (!(book.flags & Catalog::REMOVED) && !each(book, least->key)) return true;
        if (++least->position < least->run->count()) least->key = least->run->keyAt(order, least->position);
        else cursors.erase(least);
    }
    return true;
}

}
