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

// The library's books in the catalog on the card, in runs (libraryCatalog.h).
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
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

bool checkValidFileExtension(const char *filename);   // bookHandler.cpp

static const char *TAG = "libraryCatalog";
static const char *CATALOG_DIR = "/sdcard/book_data/catalog";
// Books a run: the entries gathered before a run is written, each its strings and keys
// (about 800 bytes a book).
static const size_t BATCH = 16;
// And at most this many bytes of strings (Catalog::stringBytes), which a run holds as one
// block and again in its map of those placed: 16 of the Christie books, with their long paths,
// records, and keys, came to 10.5 KB, more than one of the X3's pages.
static const size_t BATCH_BYTES = 3072;
// The runs kept once the catalog is brought up to date: each holds one of the card's eight
// files open while the library is read. Past it, runs are merged, MERGED at a time, the
// smallest first: each open, the run written, and the merge's own three files.
static const size_t KEEP = 4, MERGED = 3;
// Folders nested deeper than this are not looked in: the walk holds each level's listing.
static const int DEEPEST = 16;

namespace LibraryCatalog {
namespace {

std::vector<std::unique_ptr<Catalog::Run>> runs;

std::string runPath(const std::string &name) { return std::string(CATALOG_DIR) + "/" + name; }
std::string runName(uint32_t number)
{
    char name[16];
    snprintf(name, sizeof name, "run-%06u", (unsigned)number);
    return name;
}

// A run as found on the card: its name, books, and batches.
struct Found {
    std::string name;
    uint32_t books, first, last;
};

// The runs on the card, in order of their names, and the number the next is named by. A
// write cut short leaves its run as NAME.new: finished here when it is whole and NAME is
// gone (a crash between deleting an old NAME and the rename), dropped otherwise, as are a
// merge's own files. A run whose batches lie within another's is what a merge, cut short
// before deleting them, merged: dropped.
std::vector<Found> findRuns(uint32_t &next)
{
    std::vector<std::string> names, others;
    next = 1;
    if (DIR *dir = opendir(CATALOG_DIR)) {
        while (struct dirent *e = readdir(dir)) {
            std::string name = e->d_name;
            if (name.rfind("run-", 0) == 0) (name.find('.') == std::string::npos ? names : others).push_back(name);
        }
        closedir(dir);
    }
    for (const std::string &name : others) {
        std::string base = name.substr(0, name.find('.'));
        Catalog::Run run;
        if (name == base + ".new" && std::find(names.begin(), names.end(), base) == names.end() &&
            run.open(runPath(name))) {
            run.close();
            if (rename(runPath(name).c_str(), runPath(base).c_str()) == 0) {
                names.push_back(base);
                continue;
            }
        }
        remove(runPath(name).c_str());
    }
    std::sort(names.begin(), names.end());
    std::vector<Found> found;
    for (const std::string &name : names) {
        next = std::max(next, (uint32_t)strtoul(name.c_str() + 4, nullptr, 10) + 1);
        Catalog::Run run;
        if (!run.open(runPath(name))) {
            ESP_LOGW(TAG, "%s cannot be read: dropped", name.c_str());
            remove(runPath(name).c_str());
            continue;
        }
        found.push_back({name, run.count(), run.firstBatch(), run.lastBatch()});
    }
    for (size_t i = 0; i < found.size();) {
        bool within = false;
        for (size_t j = 0; j < found.size() && !within; j++)
            within = j != i && found[j].first <= found[i].first && found[i].last <= found[j].last &&
                     (found[j].first != found[i].first || found[j].last != found[i].last || j < i);
        if (within) {
            ESP_LOGW(TAG, "%s was merged into another: dropped", found[i].name.c_str());
            remove(runPath(found[i].name).c_str());
            found.erase(found.begin() + i);
        } else
            i++;
    }
    return found;
}

// The runs merged, MERGED at a time, until KEEP are left: those adjacent in their batches
// holding the fewest books together, so a book's run is rewritten a few times as the library
// grows, and the merged run's batches are exactly its runs' (findRuns drops a run whose
// batches lie within another's). A merge leaves the books flagged removed out.
bool compact(uint32_t &next)
{
    for (;;) {
        std::vector<Found> found = findRuns(next);
        if (found.size() <= KEEP) return true;
        std::sort(found.begin(), found.end(), [](const Found &a, const Found &b) { return a.first < b.first; });
        size_t cheapest = 0;
        uint64_t fewest = UINT64_MAX;
        for (size_t i = 0; i + MERGED <= found.size(); i++) {
            uint64_t books = 0;
            for (size_t j = i; j < i + MERGED; j++) books += found[j].books;
            if (books < fewest) {
                fewest = books;
                cheapest = i;
            }
        }
        found = std::vector<Found>(found.begin() + cheapest, found.begin() + cheapest + MERGED);
        std::vector<std::unique_ptr<Catalog::Run>> merging;
        std::vector<Catalog::Run *> from;
        uint32_t first = UINT32_MAX, last = 0;
        for (const Found &f : found) {
            merging.push_back(std::make_unique<Catalog::Run>());
            if (!merging.back()->open(runPath(f.name))) return false;
            from.push_back(merging.back().get());
            first = std::min(first, f.first);
            last = std::max(last, f.last);
        }
        int64_t start = esp_timer_get_time();
        std::string name = runName(next++);
        if (!Catalog::mergeRuns(runPath(name), from, first, last, 0)) {
            ESP_LOGE(TAG, "the runs could not be merged into %s", name.c_str());
            return false;
        }
        merging.clear();
        for (const Found &f : found) remove(runPath(f.name).c_str());
        ESP_LOGI(TAG, "%s, %u to %u books, merged into %s in %lld ms", found[0].name.c_str(), (unsigned)found[0].books,
                 (unsigned)found.back().books, name.c_str(), (long long)((esp_timer_get_time() - start) / 1000));
    }
}

// The runs on the card, opened; false if one cannot be.
bool openRuns()
{
    runs.clear();
    uint32_t next;
    for (const Found &f : findRuns(next)) {
        auto run = std::make_unique<Catalog::Run>();
        if (!run->open(runPath(f.name))) return false;
        runs.push_back(std::move(run));
    }
    return true;
}

// Every run removed, the catalog's folder left.
void removeRuns()
{
    runs.clear();
    uint32_t next;
    for (const Found &f : findRuns(next)) remove(runPath(f.name).c_str());
}

// The card's books in the path order (Catalog::pathKey): each folder read once, in one pass
// (SDCard::readDirectory), its names in byte order, a folder's books met as its name comes,
// skipping what the library's listing skips (BookHandler::listBooks): the fonts, the books'
// records, the hyphenation patterns, and hidden names, and a folder already being read
// further up (a damaged card's loops). Nothing is kept but each level's listing.
void walk(const std::string &dir, std::vector<uint32_t> &above,
          const std::function<void(const std::string &path, uint64_t size, time_t modified)> &each)
{
    Device &dev = Device::getInstance();
    uint32_t cluster = 0;
    std::vector<SDCard::DirectoryEntry> entries;
    if ((int)above.size() >= DEEPEST || !dev.sd->readDirectory(dir, cluster, entries)) return;
    if (cluster && std::find(above.begin(), above.end(), cluster) != above.end()) return;
    above.push_back(cluster);
    std::sort(entries.begin(), entries.end(),
              [](const SDCard::DirectoryEntry &a, const SDCard::DirectoryEntry &b) { return a.name < b.name; });
    for (const SDCard::DirectoryEntry &entry : entries) {
        // Hidden ones too: other firmware's caches (CrossInk's .crosspoint holds text files,
        // which would be listed as books).
        if (entry.name.empty() || entry.name[0] == '.') continue;
        std::string path = dir + "/" + entry.name;
        if (entry.directory) {
            // And the X3's own firmware's cache, whose reading times are text files.
            if (entry.name != "fonts" && entry.name != "book_data" && entry.name != "hyphenation" && entry.name != "XTCache")
                walk(path, above, each);
        } else if (checkValidFileExtension(entry.name.c_str()))
            each(path, entry.size, entry.modified);
    }
    above.pop_back();
}

} // namespace

// Whether the catalog was compared with the card since the firmware started and since the
// card last changed (cardChanged), the books it found, and how many times the card was walked.
static bool upToDate = false;
static int listedLast = 0;
static uint32_t walks = 0;

void cardChanged() { upToDate = false; }
bool current() { return upToDate; }
uint32_t generation() { return walks; }

// The card walked and the catalog brought up to it; cutShort when memory ran out first.
static int walkAndUpdate(void (*progress)(int done, int of), bool &cutShort);

int update(void (*progress)(int done, int of))
{
    if (upToDate && (!runs.empty() || openRuns())) return listedLast;
    bool cutShort = false;
    walks++;
    int listed = walkAndUpdate(progress, cutShort);
    upToDate = listed >= 0 && !cutShort;
    listedLast = listed;
    return listed;
}

static int walkAndUpdate(void (*progress)(int done, int of), bool &cutShort)
{
    int64_t from = esp_timer_get_time();
    Device &dev = Device::getInstance();
    if (!dev.sd) return -1;
    mkdir("/sdcard/book_data", 0777);   // a new card's first
    mkdir(CATALOG_DIR, 0777);
    uint32_t next = 1;
    if (!compact(next) || !openRuns()) {
        ESP_LOGW(TAG, "the catalog cannot be read: made again");
        removeRuns();
        next = 1;
    }
    uint32_t catalogued = 0;
    for (auto &run : runs) catalogued += run->count();

    // The card and the catalog side by side, both in the path order: a book only on the card
    // is added, one only in the catalog is flagged removed in place, and one in both whose
    // file's size or time differ is both.
    struct Cursor {
        Catalog::Run *run;
        uint32_t position;
        std::string key;
    };
    std::vector<Cursor> cursors;
    for (auto &run : runs)
        if (run->count()) cursors.push_back({run.get(), 0, run->keyAt(Catalog::PATH, 0)});
    BookHandler &handler = *dev.bookHandler;
    std::vector<Catalog::Book> batch;
    size_t batchBytes = 0;
    int listed = 0, added = 0, gone = 0;
    bool failed = false;
    size_t peakChunks = 0, peakUse = 0;
    auto writeBatch = [&] {
        if (batch.empty() || failed) return;
        std::string name = runName(next);
        if (!Catalog::writeRun(runPath(name), next, next, 0, batch)) {
            ESP_LOGE(TAG, "the catalog's %s could not be written", name.c_str());
            failed = true;
        }
        next++;
        std::vector<Catalog::Book>().swap(batch);
        batchBytes = 0;
    };
    // Each book is read in an arena, given back whole before the next, so reading one book
    // after another leaves no holes in the heap: without it, the X3's heap broke up into
    // pieces too small for a later book's package. What is kept, the book's entry, is copied
    // out of it.
    auto add = [&](const std::string &path, uint64_t size, time_t modified) {
        Catalog::Book book;
        bool got;
        {
            Memory::Arena arena;
            {
                Catalog::Book read;
                got = handler.catalogEntry(path, size, modified, read);
                Memory::Arena::Pause pause;
                if (got) book = read;
            }
            peakChunks = std::max(peakChunks, arena.peakChunks());
            peakUse = std::max(peakUse, arena.peakUse());
            if (!arena.reset()) {
                ESP_LOGW(TAG, "%s: blocks are held in the arena after it was read", path.c_str());
                static int reported = 0;
                if (reported++ < 2) arena.reportHeld("catalog");   // TEMPORARY
            }
        }
        if (!got) return;
        size_t bytes = Catalog::stringBytes(book);
        if (!batch.empty() && batchBytes + bytes > BATCH_BYTES) writeBatch();
        batch.push_back(std::move(book));
        batchBytes += bytes;
        added++;
        if (batch.size() == BATCH) writeBatch();
    };
    // The catalog's books up to key: each gone from the card, but for one at key whose file
    // is as catalogued, the first such. Whether one was.
    auto passTo = [&](const std::string *key, uint64_t size, time_t modified) {
        bool kept = false;
        for (;;) {
            auto least = std::min_element(cursors.begin(), cursors.end(),
                                          [](const Cursor &a, const Cursor &b) { return a.key < b.key; });
            if (least == cursors.end() || (key && least->key > *key)) return kept;
            uint32_t number = least->run->bookAt(Catalog::PATH, least->position);
            Catalog::Book state;
            if (least->run->state(number, state) && !(state.flags & Catalog::REMOVED)) {
                if (key && least->key == *key && !kept && state.fileSize == (uint32_t)size &&
                    state.fileTime == (uint32_t)modified)
                    kept = true;
                else if (least->run->setState(number, state.progress, state.flags | Catalog::REMOVED))
                    gone++;
                else
                    failed = true;
            }
            if (++least->position < least->run->count()) least->key = least->run->keyAt(Catalog::PATH, least->position);
            else cursors.erase(least);
        }
    };
    std::vector<uint32_t> above;
    try {
        walk("/sdcard", above, [&](const std::string &path, uint64_t size, time_t modified) {
            if (failed) return;
            listed++;
            if (progress) progress(listed, (int)catalogued);
            std::string key = Catalog::pathKey(path);
            if (!passTo(&key, size, modified)) add(path, size, modified);
        });
        passTo(nullptr, 0, 0);
        writeBatch();
    } catch (const std::bad_alloc &) {
        // Running out stops the update, not the library: the runs written so far are whole,
        // so they are listed, and the books not yet catalogued are read at the next listing.
        // Before, the shortage left the library with no entries at all.
        ESP_LOGE(TAG, "out of memory with %d books looked at: those catalogued are listed, the rest next time", listed);
        cutShort = true;
        std::vector<Catalog::Book>().swap(batch);
        runs.clear();
        if (!openRuns()) return -1;
        int count = 0;
        for (auto &run : runs) count += (int)run->count();
        return count;
    }
    if (failed) return -1;
    if (added || gone) {
        runs.clear();
        if (!compact(next) || !openRuns()) return -1;
        ESP_LOGI(TAG, "a book's reading took at most %u bytes of the arena's chunks, %u of them in use at once",
                 (unsigned)peakChunks, (unsigned)peakUse);
    }
    ESP_LOGI(TAG, "%d books on the card, %d added and %d gone, in %u runs, in %lld ms", listed, added, gone,
             (unsigned)runs.size(), (long long)((esp_timer_get_time() - from) / 1000));
    return listed;
}

bool forEachKey(Catalog::Order order, const std::function<bool(const std::string &key)> &each, const std::string &from)
{
    struct Cursor {
        Catalog::Run *run;
        uint32_t position;
        std::string key;
    };
    std::vector<Cursor> cursors;
    for (auto &run : runs) {
        uint32_t first = from.empty() ? 0 : run->lowerBound(order, from);
        if (first < run->count()) cursors.push_back({run.get(), first, run->keyAt(order, first)});
    }
    Catalog::Book state;
    while (!cursors.empty()) {
        auto least = std::min_element(cursors.begin(), cursors.end(), [](const Cursor &a, const Cursor &b) { return a.key < b.key; });
        if (!least->run->state(least->run->bookAt(order, least->position), state)) return false;
        if (!(state.flags & Catalog::REMOVED) && !each(least->key)) return true;
        if (++least->position < least->run->count()) least->key = least->run->keyAt(order, least->position);
        else cursors.erase(least);
    }
    return true;
}

bool forEachGroup(Catalog::Order order,
                  const std::function<bool(const std::string &part, const std::string &name, int books)> &each,
                  const std::string &from)
{
    struct Cursor {
        Catalog::Run *run;
        uint32_t position;
        std::string key;
    };
    std::vector<Cursor> cursors;
    for (auto &run : runs) {
        uint32_t first = from.empty() ? 0 : run->lowerBound(order, from);
        if (first < run->count()) cursors.push_back({run.get(), first, run->keyAt(order, first)});
    }
    std::string part, name;
    int books = 0;
    Catalog::Book book;
    while (!cursors.empty()) {
        auto least = std::min_element(cursors.begin(), cursors.end(), [](const Cursor &a, const Cursor &b) { return a.key < b.key; });
        uint32_t number = least->run->bookAt(order, least->position);
        if (!least->run->state(number, book)) return false;
        if (!(book.flags & Catalog::REMOVED)) {
            std::string keyPart = least->key.substr(0, least->key.find('\0'));
            if (books == 0 || keyPart != part) {
                if (books && !each(part, name, books)) return true;
                part = std::move(keyPart);
                if (!least->run->book(number, book)) return false;
                name = book.author;
                books = 0;
            }
            books++;
        }
        if (++least->position < least->run->count()) least->key = least->run->keyAt(order, least->position);
        else cursors.erase(least);
    }
    if (books) each(part, name, books);
    return true;
}

bool groupBooks(Catalog::Order order, const std::string &part, const std::function<void(size_t count)> &begin,
                const std::function<void(size_t index, const Catalog::Book &book)> &each)
{
    std::string from = part + '\0';
    struct Place {
        uint32_t run, number;
    };
    std::vector<Place> places;
    struct Cursor {
        uint32_t run, position;
        std::string key;
    };
    std::vector<Cursor> cursors;
    for (uint32_t r = 0; r < runs.size(); r++) {
        uint32_t first = runs[r]->lowerBound(order, from);
        if (first < runs[r]->count()) cursors.push_back({r, first, runs[r]->keyAt(order, first)});
    }
    while (!cursors.empty()) {
        auto least = std::min_element(cursors.begin(), cursors.end(), [](const Cursor &a, const Cursor &b) { return a.key < b.key; });
        if (least->key.compare(0, from.size(), from) != 0) break;
        Catalog::Run &run = *runs[least->run];
        places.push_back({least->run, run.bookAt(order, least->position)});
        if (++least->position < run.count()) least->key = run.keyAt(order, least->position);
        else cursors.erase(least);
    }
    std::vector<uint32_t> byPlace(places.size());
    for (uint32_t i = 0; i < byPlace.size(); i++) byPlace[i] = i;
    std::sort(byPlace.begin(), byPlace.end(), [&](uint32_t a, uint32_t b) {
        return places[a].run != places[b].run ? places[a].run < places[b].run : places[a].number < places[b].number;
    });
    begin(places.size());
    Catalog::Book book;
    for (uint32_t i : byPlace) {
        if (!runs[places[i].run]->listing(places[i].number, book)) return false;
        each(i, book);
    }
    return true;
}

std::string groupName(Catalog::Order order, const std::string &part)
{
    std::string from = part + '\0';
    // Each run's groups lie in order of their first positions: the one holding the part's
    // first position, found by halving.
    std::string best, bestKey;
    for (auto &run : runs) {
        uint32_t position = run->lowerBound(order, from);
        if (position >= run->count()) continue;
        std::string key = run->keyAt(order, position);
        if (key.compare(0, from.size(), from) != 0 || (!bestKey.empty() && key >= bestKey)) continue;
        uint32_t low = 0, high = run->groups(order);
        Catalog::Group g;
        while (low < high) {
            uint32_t mid = low + (high - low) / 2;
            if (!run->group(order, mid, g)) break;
            if (g.first + g.count <= position) low = mid + 1;
            else if (g.first > position) high = mid;
            else {
                best = g.name;
                bestKey = key;
                break;
            }
        }
    }
    return best;
}

bool forEach(Catalog::Order order, const std::function<bool(const Catalog::Book &book, const std::string &key)> &each,
             const std::string &from)
{
    // A cursor in each run, the least key first, as a merge takes them.
    struct Cursor {
        Catalog::Run *run;
        uint32_t position;
        std::string key;
    };
    std::vector<Cursor> cursors;
    for (auto &run : runs) {
        uint32_t first = from.empty() ? 0 : run->lowerBound(order, from);
        if (first < run->count()) cursors.push_back({run.get(), first, run->keyAt(order, first)});
    }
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
