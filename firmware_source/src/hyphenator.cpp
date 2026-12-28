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

#include "cacheStats.h"
#include "allocation.h"
#include "board.h"
#include "hyphenator.h"
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <map>
#include <memory>
#include "esp_log.h"

static const char *TAG = "Hyphenator";

#ifdef DIPTYX_SIMULATOR
// The simulator's (tools/simulator/host/sim.h): while one lives, this thread's allocations are
// the host's, outside the device's heap.
namespace Sim {
struct HostMemory {
    HostMemory();
    ~HostMemory();
};
}
#endif
static const char *FOLDER = "/sdcard/hyphenation";

// US and British English, built in.
extern const uint8_t en_us_hyph_start[] asm("_binary_en_us_hyph_start");
extern const uint8_t en_us_hyph_end[] asm("_binary_en_us_hyph_end");
extern const uint8_t en_gb_hyph_start[] asm("_binary_en_gb_hyph_start");
extern const uint8_t en_gb_hyph_end[] asm("_binary_en_gb_hyph_end");

// Languages' patterns, read into their tables when a book first asks for them.
static CacheStats::Counter patternStats("hyphenation patterns");
static std::vector<std::string> tags;                         // by language id
static std::map<int, std::unique_ptr<Hyphenator>> loaded;    // nullptr where there is none
static std::map<std::string, std::string> cardIndex;         // index.txt: tag to file
static bool cardIndexRead = false;

int Hyphenator::languageId(const std::string &tag)
{
    std::string normal;
    for (char c : tag) {
        if (c == '_') c = '-';
        if (c == ' ' || c == '\t') continue;
        normal += (char)tolower((unsigned char)c);
    }
    if (normal.empty()) return -1;
    for (size_t i = 0; i < tags.size(); i++)
        if (tags[i] == normal) return (int)i;
    // Kept for the mode, so never in an arena a job reads a book in (allocation.h).
    Memory::Arena::Pause lasting;
    tags.push_back(normal);
    return (int)tags.size() - 1;
}

const char *Hyphenator::languageTag(int id)
{
    return id >= 0 && id < (int)tags.size() ? tags[id].c_str() : nullptr;
}

void Hyphenator::forget()
{
    loaded.clear();
    cardIndex.clear();
    cardIndexRead = false;
}

void Hyphenator::forgetAll()
{
    forget();
    decltype(tags)().swap(tags);
}

static void readCardIndex()
{
    if (cardIndexRead) return;
    cardIndexRead = true;
    FILE *f = fopen((std::string(FOLDER) + "/index.txt").c_str(), "r");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    if (!f) return;
    char line[128], tag[64], file[64];
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "%63s %63s", tag, file) == 2) cardIndex[tag] = file;
    Memory::released(f, fclose);
}

// A .hyph file being read, from the card a few KB at a time or from flash, so the patterns go
// into the table as they are read, with no copy of the file alongside.
struct Hyphenator::Source {
    FILE *file = nullptr;
    const char *memory = nullptr;
    size_t size = 0, at = 0;
    char buffer[4096];
    size_t length = 0, next = 0;
    int get()
    {
        if (memory) return at < size ? (unsigned char)memory[at++] : -1;
        if (next == length) {
            length = file ? fread(buffer, 1, sizeof buffer, file) : 0;
            next = 0;
            if (!length) return -1;
        }
        return (unsigned char)buffer[next++];
    }
    // The next whitespace-separated word, skipping comments from "#" to the line's end.
    bool word(std::string &out)
    {
        out.clear();
        int c;
        do {
            c = get();
            if (c == '#')
                while (c != '\n' && c >= 0) c = get();
        } while (c == ' ' || c == '\t' || c == '\n' || c == '\r');
        while (c >= 0 && c != ' ' && c != '\t' && c != '\n' && c != '\r') {
            out += (char)c;
            c = get();
        }
        return !out.empty();
    }
};

const Hyphenator *Hyphenator::forLanguage(int id)
{
    if (id < 0 || id >= (int)tags.size()) return nullptr;
    auto found = loaded.find(id);
    if (found != loaded.end()) {
        patternStats.hit();
        return found->second.get();
    }
    patternStats.miss();
    // The card's index and the patterns are kept until the book is closed (forget), so never
    // in the arena of the job that first asks for them.
    Memory::Region::Use region(Memory::kept);
    readCardIndex();
#if BOARD_PSRAM
    // A language whose table cannot be had, once the caches have given way, is not hyphenated:
    // German's is 342 KB and Hungarian's 637 KB.
    auto parseFitting = [](Hyphenator &candidate, Source &source, const std::string &tag) {
        try {
            return candidate.parse(source);
        } catch (const std::bad_alloc &) {
            ESP_LOGW(TAG, "%s: not enough memory for its patterns", tag.c_str());
            return false;
        }
    };
#endif
    // The tag as given, then without its last subtag, and so on: "en-gb-oxendict", "en-gb", "en".
    std::unique_ptr<Hyphenator> hyphenator;
    std::string tag = tags[id];
    while (!tag.empty() && !hyphenator) {
        auto file = cardIndex.find(tag);
#if !BOARD_PSRAM
        // Read in place, through the stash, whatever its size.
        if (file != cardIndex.end()) {
            auto candidate = std::make_unique<Hyphenator>();
            if (candidate->useCard(std::string(FOLDER) + "/" + file->second + ".hyph")) {
                ESP_LOGI(TAG, "%s: %s.hyph from the card, %u bytes, read in place", tags[id].c_str(), file->second.c_str(),
                         (unsigned)candidate->rawSize);
#ifdef DIPTYX_SIMULATOR
                {
                    Sim::HostMemory host;
                    Memory::OutsidePools outside;
                    Source source;
                    source.file = fopen((std::string(FOLDER) + "/" + file->second + ".hyph").c_str(), "rb");
                    auto copy = std::make_unique<Hyphenator>();
                    if (source.file && copy->parse(source)) {
                        ESP_LOGI(TAG, "%s: checked against a copy parsed whole, %u patterns", tags[id].c_str(), (unsigned)copy->count);
                        candidate->parsedCopy = std::move(copy);
                    }
                    if (source.file) fclose(source.file);
                }
#endif
                hyphenator = std::move(candidate);
                break;
            }
        }
#else
        if (file != cardIndex.end()) {
            Source source;
            source.file = fopen((std::string(FOLDER) + "/" + file->second + ".hyph").c_str(), "rb");
            auto candidate = std::make_unique<Hyphenator>();
            bool parsed = source.file && parseFitting(*candidate, source, tags[id]);
            if (source.file) fclose(source.file);
            if (parsed) {
                ESP_LOGI(TAG, "%s: %s.hyph from the card, %u patterns in %u bytes", tags[id].c_str(),
                         file->second.c_str(), (unsigned)candidate->count, (unsigned)candidate->table.size());
                hyphenator = std::move(candidate);
                break;
            }
        }
#endif
        const uint8_t *start = nullptr, *end = nullptr;
        if (tag == "en-gb") start = en_gb_hyph_start, end = en_gb_hyph_end;
        else if (tag == "en-us" || tag == "en") start = en_us_hyph_start, end = en_us_hyph_end;
        if (start) {
            // Read where it is, in flash: packed, US English took 40 KB, British 65.
            auto candidate = std::make_unique<Hyphenator>();
            if (candidate->useBuiltIn((const char *)start, (const char *)end)) {
                ESP_LOGI(TAG, "%s: built-in %s, %u patterns, read in place", tags[id].c_str(), tag == "en-gb" ? "en-gb" : "en-us",
                         (unsigned)candidate->count);
                hyphenator = std::move(candidate);
                break;
            }
        }
        size_t dash = tag.find_last_of('-');
        tag = dash == std::string::npos ? std::string() : tag.substr(0, dash);
    }
    if (!hyphenator) ESP_LOGI(TAG, "%s: no hyphenation patterns", tags[id].c_str());
    const Hyphenator *result = hyphenator.get();
    loaded[id] = std::move(hyphenator);
    return result;
}

// The UTF-8 bytes of a code point.
// A code point's UTF-8 bytes at out[length], which advances, if they fit in size.
static bool putUtf8(char *out, size_t &length, size_t size, int c)
{
    char bytes[4];
    size_t n;
    if (c < 0x80) { bytes[0] = (char)c; n = 1; }
    else if (c < 0x800) { bytes[0] = (char)(0xC0 | (c >> 6)); bytes[1] = (char)(0x80 | (c & 0x3F)); n = 2; }
    else if (c < 0x10000) {
        bytes[0] = (char)(0xE0 | (c >> 12)); bytes[1] = (char)(0x80 | ((c >> 6) & 0x3F)); bytes[2] = (char)(0x80 | (c & 0x3F)); n = 3;
    } else {
        bytes[0] = (char)(0xF0 | (c >> 18)); bytes[1] = (char)(0x80 | ((c >> 12) & 0x3F));
        bytes[2] = (char)(0x80 | ((c >> 6) & 0x3F)); bytes[3] = (char)(0x80 | (c & 0x3F)); n = 4;
    }
    if (length + n > size) return false;
    memcpy(out + length, bytes, n);
    length += n;
    return true;
}

// The code points in UTF-8 bytes.
static int codePoints(const char *bytes, size_t length)
{
    int n = 0;
    for (size_t i = 0; i < length; i++) n += ((unsigned char)bytes[i] & 0xC0) != 0x80;
    return n;
}

// Order letters as the file sorts them: by bytes, a prefix first.
static int compareLetters(const char *a, size_t aLength, const char *b, size_t bLength)
{
    int order = memcmp(a, b, std::min(aLength, bLength));
    return order ? order : aLength < bLength ? -1 : aLength > bLength;
}

// A .hyph file: "left N", "right N", and "table N" (the packed table's size) before
// "patterns"; then the patterns, sorted by their letters' bytes, until "exceptions", then the
// exception words. Lines beginning "#" are comments.
bool Hyphenator::parse(Source &source)
{
    enum { HEADER, PATTERNS, EXCEPTIONS } section = HEADER;
    std::string word, value, previous;
    std::vector<uint8_t> digits;
    while (source.word(word)) {
        if (section == HEADER) {
            if (word == "patterns") section = PATTERNS;
            else if ((word == "left" || word == "right" || word == "table") && source.word(value)) {
                size_t n = strtoul(value.c_str(), nullptr, 10);
                if (word == "table") {
                    table.reserve(n);
                    blocks.reserve(n / 64 + 1);
                } else (word == "left" ? left : right) = std::max<int>(1, n);
            }
            continue;
        }
        if (word == "exceptions") {
            section = EXCEPTIONS;
            continue;
        }
        if (section == PATTERNS) {
            // letters with digits between them: "a1b" is letters "ab", digits 0 1 0
            std::string letters;
            digits.assign(1, 0);
            for (size_t i = 0; i < word.size(); i++) {
                unsigned char c = word[i];
                if (c >= '0' && c <= '9') digits.back() = c - '0';
                else {
                    letters += (char)c;
                    // a letter's continuation bytes join it; the gap after it gets a digit
                    while (i + 1 < word.size() && ((unsigned char)word[i + 1] & 0xC0) == 0x80) letters += word[++i];
                    digits.push_back(0);
                }
            }
            if (letters.empty() || letters.size() > 255) continue;
            // The search relies on the file's order, which hyphenation.py writes.
            if (count && compareLetters(previous.data(), previous.size(), letters.data(), letters.size()) >= 0) {
                ESP_LOGE(TAG, "The patterns are not sorted at \"%s\"; rebuild the file with hyphenation.py", word.c_str());
                return false;
            }
            if (count % 16 == 0) blocks.push_back(table.size());
            table += (char)letters.size();
            table += letters;
            for (size_t k = 0; k < digits.size(); k += 2)
                table += (char)(digits[k] | (k + 1 < digits.size() ? digits[k + 1] << 4 : 0));
            longest = std::max(longest, (int)digits.size() - 1);
            previous = letters;
            count++;
        } else {
            // "as-so-ciate": the letters, then 1 at each gap a "-" marks
            std::string letters, marks;
            for (size_t i = 0; i < word.size(); i++) {
                if (word[i] == '-') {
                    if (!marks.empty()) marks.back() = 1;
                    continue;
                }
                letters += word[i];
                if (((unsigned char)word[i] & 0xC0) != 0x80) marks += (char)0;
            }
            exceptions[letters] = marks;
        }
    }
    return count > 0;
}

bool Hyphenator::find(const char *key, size_t length, bool &longer, uint8_t *digits) const
{
    if (raw) return findBuiltIn(key, length, longer, digits);
    const char *base = table.data();
    auto next = [&](size_t at) { size_t letters = (unsigned char)base[at]; return at + 1 + letters + (codePoints(base + at + 1, letters) + 2) / 2; };
    // A longer pattern beginning with the key sorts right after it, as a prefix sorts first.
    auto extends = [&](size_t at) {
        size_t letters = at < table.size() ? (unsigned char)base[at] : 0;
        return letters > length && memcmp(base + at + 1, key, length) == 0;
    };
    longer = false;
    // The last block whose first pattern does not come after key, then along it.
    size_t low = 0, high = blocks.size();
    while (low < high) {
        size_t middle = (low + high) / 2;
        const char *entry = base + blocks[middle];
        if (compareLetters(entry + 1, (unsigned char)entry[0], key, length) <= 0) low = middle + 1;
        else high = middle;
    }
    if (low == 0) {
        longer = !blocks.empty() && extends(blocks[0]);
        return false;
    }
    size_t at = blocks[low - 1];
    while (at < table.size()) {
        size_t letters = (unsigned char)base[at];
        int order = compareLetters(base + at + 1, letters, key, length);
        if (order == 0) {
            longer = extends(next(at));
            const uint8_t *packed = (const uint8_t *)base + at + 1 + letters;
            int gaps = codePoints(base + at + 1, letters) + 1;
            for (int k = 0; k < gaps; k++) digits[k] = (packed[k >> 1] >> ((k & 1) * 4)) & 15;
            return true;
        }
        if (order > 0) {
            longer = extends(at);
            return false;
        }
        at = next(at);
    }
    return false;
}

// A pattern line's letters, without its digits, into letters (at most 255 bytes); its
// length, or -1 when it is longer.
static int lineLetters(const char *line, const char *end, char *letters)
{
    int n = 0;
    for (const char *c = line; c < end && *c != '\n'; c++) {
        if (*c >= '0' && *c <= '9') continue;
        if (n == 255) return -1;
        letters[n++] = *c;
    }
    return n;
}

// The longest line a file read in place is read with: a pattern's letters and digits, or an
// exception word.
static const size_t LINE_MOST = 300;

size_t Hyphenator::rawBytes(size_t at, char *out, size_t n) const
{
    if (at >= rawSize) return 0;
    n = std::min(n, rawSize - at);
    if (rawMemory) memcpy(out, rawMemory + at, n);
    else if (!rawFile || !rawFile->read((uint32_t)at, out, (uint32_t)n)) return 0;
    return n;
}

size_t Hyphenator::rawLineAfter(size_t at, size_t end) const
{
    char chunk[64];
    while (at < end) {
        size_t n = rawBytes(at, chunk, std::min(sizeof chunk, end - at));
        if (!n) return end;
        const char *newline = (const char *)memchr(chunk, '\n', n);
        if (newline) return at + (newline - chunk) + 1;
        at += n;
    }
    return end;
}

size_t Hyphenator::rawLineStart(size_t at, size_t floor) const
{
    char chunk[64];
    while (at > floor) {
        size_t n = std::min(sizeof chunk, at - floor);
        if (rawBytes(at - n, chunk, n) != n) return floor;
        for (size_t k = n; k-- > 0;)
            if (chunk[k] == '\n') return at - n + k + 1;
        at -= n;
    }
    return floor;
}

int Hyphenator::rawLine(size_t at, size_t end, char *out, size_t size) const
{
    if (at >= end) return 0;
    size_t n = rawBytes(at, out, std::min(size, end - at));
    const char *newline = (const char *)memchr(out, '\n', n);
    if (newline) return (int)(newline - out);
    if (n == size && at + n < end) return -1;
    return (int)n;
}

bool Hyphenator::useBuiltIn(const char *begin, const char *end)
{
    // Its header's lengths, then where its patterns and exceptions begin and end. An embedded
    // file may end in a null.
    while (end > begin && end[-1] == 0) end--;
    raw = true;
    rawMemory = begin;
    rawSize = end - begin;
    size_t line = 0;
    char text[LINE_MOST];
    while (line < rawSize) {
        size_t next = rawLineAfter(line, rawSize);
        int n = rawLine(line, rawSize, text, sizeof text - 1);
        if (n >= 0) {
            text[n] = 0;
            if (!strncmp(text, "left ", 5)) left = std::max(1, atoi(text + 5));
            else if (!strncmp(text, "right ", 6)) right = std::max(1, atoi(text + 6));
            else if (!strcmp(text, "patterns")) {
                line = next;
                break;
            }
        }
        line = next;
    }
    rawPatterns = line;
    char letters[256];
    while (line < rawSize) {
        size_t next = rawLineAfter(line, rawSize);
        int n = rawLine(line, rawSize, text, sizeof text);
        if (n == 10 && !memcmp(text, "exceptions", 10)) break;
        int lettersLength = n >= 0 ? lineLetters(text, text + n, letters) : -1;
        longest = std::max(longest, lettersLength >= 0 ? codePoints(letters, lettersLength) : 0);
        count++;
        line = next;
    }
    rawPatternsEnd = line;
    rawExceptions = line < rawSize ? rawLineAfter(line, rawSize) : rawSize;
    rawExceptionsEnd = rawSize;
    return count > 0;
}

bool Hyphenator::useCard(const std::string &path)
{
    auto file = std::make_unique<Stash::File>();
    if (!file->open(path)) return false;
    raw = true;
    rawFile = std::move(file);
    rawSize = rawFile->size();
    // The header, from the front, to "patterns"; the exceptions, found from the back, as the
    // file is not read whole. Its longest pattern is not known, so the search takes keys of
    // up to KEY_MOST letters, which finds what the patterns hold all the same: it stops at
    // the first key no longer pattern begins with.
    char text[LINE_MOST];
    size_t line = 0;
    bool patterns = false;
    while (line < rawSize && !patterns) {
        size_t next = rawLineAfter(line, rawSize);
        int n = rawLine(line, rawSize, text, sizeof text - 1);
        if (n >= 0) {
            text[n] = 0;
            if (!strncmp(text, "left ", 5)) left = std::max(1, atoi(text + 5));
            else if (!strncmp(text, "right ", 6)) right = std::max(1, atoi(text + 6));
            else if (!strcmp(text, "patterns")) patterns = true;
        }
        line = next;
    }
    if (!patterns) return false;
    rawPatterns = line;
    rawPatternsEnd = rawExceptions = rawExceptionsEnd = rawSize;
    for (size_t end = rawSize; end > rawPatterns;) {
        size_t start = rawLineStart(end - 1, rawPatterns);
        int n = rawLine(start, rawSize, text, sizeof text);
        if (n == 10 && !memcmp(text, "exceptions", 10)) {
            rawPatternsEnd = start;
            rawExceptions = rawLineAfter(start, rawSize);
            break;
        }
        end = start;
    }
    longest = KEY_MOST;
    count = rawPatternsEnd > rawPatterns;
    return count > 0;
}

bool Hyphenator::findBuiltIn(const char *key, size_t length, bool &longer, uint8_t *digits) const
{
    char text[LINE_MOST], letters[256];
    int lineLength = 0;
    // The letters of the pattern line at at (text holding the line), or -1.
    auto lettersAt = [&](size_t at) {
        lineLength = rawLine(at, rawPatternsEnd, text, sizeof text);
        return lineLength < 0 ? -1 : lineLetters(text, text + lineLength, letters);
    };
    // The first line whose letters do not sort before the key.
    size_t low = rawPatterns, high = rawPatternsEnd;
    while (low < high) {
        size_t line = rawLineStart(low + (high - low) / 2, rawPatterns);
        int n = lettersAt(line);
        if (n >= 0 && compareLetters(letters, n, key, length) < 0) low = rawLineAfter(line, rawPatternsEnd);
        else high = line;
    }
    auto extends = [&](size_t line) {
        if (line >= rawPatternsEnd) return false;
        int n = lettersAt(line);
        return n > (int)length && memcmp(letters, key, length) == 0;
    };
    longer = false;
    if (low >= rawPatternsEnd) return false;
    int n = lettersAt(low);
    if (n != (int)length || memcmp(letters, key, length) != 0) {
        longer = extends(low);
        return false;
    }
    // Its digits: one a gap, the gap before each letter and the one after the last.
    int gap = 0;
    digits[0] = 0;
    for (int i = 0; i < lineLength; i++) {
        unsigned char b = text[i];
        if (b >= '0' && b <= '9') digits[gap] = b - '0';
        else if ((b & 0xC0) != 0x80) digits[++gap] = 0;
    }
    longer = extends(rawLineAfter(low, rawPatternsEnd));
    return true;
}

bool Hyphenator::exception(const char *letters, size_t length, char *marks, size_t &marked) const
{
    marked = 0;
    if (!raw) {
        auto found = exceptions.find(std::string(letters, length));
        if (found == exceptions.end()) return false;
        marked = std::min(found->second.size(), (size_t)WORD_MOST);
        memcpy(marks, found->second.data(), marked);
        return true;
    }
    // "as-so-ciate": the letters, then 1 at each gap a "-" marks, as parse reads them.
    char text[LINE_MOST];
    for (size_t at = rawExceptions; at < rawExceptionsEnd;) {
        size_t next = rawLineAfter(at, rawExceptionsEnd);
        int n = rawLine(at, rawExceptionsEnd, text, sizeof text);
        at = next;
        if (n < 0) continue;
        const char *line = text, *stop = text + n;
        size_t matched = 0;
        bool same = true;
        for (const char *c = line; c < stop && same; c++) {
            if (*c == '-') continue;
            same = matched < length && letters[matched] == *c;
            matched++;
        }
        if (same && matched == length) {
            for (const char *c = line; c < stop; c++) {
                if (*c == '-') {
                    if (marked) marks[marked - 1] = 1;
                    continue;
                }
                if (((unsigned char)*c & 0xC0) != 0x80 && marked < (size_t)WORD_MOST) marks[marked++] = 0;
            }
            return true;
        }
    }
    return false;
}

void Hyphenator::breaks(const int *word, int n, bool *out) const
{
    found(word, n, out);
#ifdef DIPTYX_SIMULATOR
    if (parsedCopy) {
        bool expected[WORD_MOST + 1];
        parsedCopy->found(word, n, expected);
        for (int p = 0; p <= n && p <= WORD_MOST; p++)
            if (expected[p] != out[p]) {
                fprintf(stderr, "hyphenation: a word of %d letters breaks otherwise read in place than parsed, at %d\n", n, p);
                abort();
            }
    }
#endif
}

void Hyphenator::found(const int *word, int n, bool *out) const
{
    for (int p = 0; p <= n && p <= WORD_MOST; p++) out[p] = false;
    if (n < left + right || n > WORD_MOST) return;
    // Within fixed buffers: a word of at most WORD_MOST letters, and patterns of at most
    // KEY_MOST, as every language's are.
    char letters[WORD_MOST * 4];
    size_t length = 0;
    for (int i = 0; i < n; i++)
        if (!putUtf8(letters, length, sizeof letters, word[i])) return;
    // An exception gives the word's breaks outright.
    char marks[WORD_MOST];
    size_t marked;
    if (exception(letters, length, marks, marked)) {
        for (int p = 1; p < n && p < (int)marked; p++)
            out[p] = marks[p - 1] && p >= left && n - p >= right;
        return;
    }
    // Every pattern found in ".word." raises the digits in the gaps it spans; a break may come
    // where the highest digit is odd.
    int s[WORD_MOST + 2];
    int size = 0;
    s[size++] = '.';
    for (int i = 0; i < n; i++) s[size++] = word[i];
    s[size++] = '.';
    uint8_t points[WORD_MOST + 3] = {};
    char key[KEY_MOST * 4];
    uint8_t digits[KEY_MOST + 2];
    int span = std::min(longest, (int)KEY_MOST);
    for (int i = 0; i < size; i++) {
        size_t keyLength = 0;
        for (int j = i; j < size && j - i < span; j++) {
            if (!putUtf8(key, keyLength, sizeof key, s[j])) break;
            bool longer;
            if (find(key, keyLength, longer, digits))
                for (int k = 0; k <= j - i + 1; k++)
                    points[i + k] = std::max<uint8_t>(points[i + k], digits[k]);
            if (!longer) break;   // no pattern begins with these letters and goes on
        }
    }
    // A break before letter p is the gap between s[p] and s[p + 1].
    for (int p = left; p <= n - right; p++) out[p] = points[p + 1] & 1;
}

void Hyphenator::breaks(const int *word, int n, std::vector<bool> &out) const
{
    bool found[WORD_MOST + 1];
    breaks(word, n, found);
    out.assign(n + 1, false);
    for (int p = 0; p <= n && p <= WORD_MOST; p++) out[p] = found[p];
}

bool hyphenLetter(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7) ||  // Latin-1 and Latin Extended
           (c >= 0x300 && c <= 0x36F) ||                           // combining marks
           (c >= 0x370 && c <= 0x58F && c != 0x37E && c != 0x387) || // Greek, Cyrillic, Armenian
           (c >= 0x900 && c <= 0xDFF) ||                           // the Indic scripts
           (c >= 0xE00 && c <= 0xE7F) ||                           // Thai
           (c >= 0x10A0 && c <= 0x10FF) ||                         // Georgian
           (c >= 0x1200 && c <= 0x139F) ||                         // Ethiopic
           (c >= 0x1E00 && c <= 0x1FFF);                           // Latin Extended Additional, Greek Extended
    // An apostrophe ends a run of letters, as in TeX, so "didn't" is not broken as "did-n't".
}

int hyphenLower(int c)
{
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
    if (c >= 0x100 && c <= 0x17F && c != 0x130 && c != 0x138 && c != 0x149 && c != 0x178 && c != 0x17F) {
        // Latin Extended-A pairs its letters, uppercase first: even, except 0x139 to 0x148 and
        // 0x179 to 0x17E, which start odd
        bool oddFirst = (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E);
        return (c & 1) == (oddFirst ? 1 : 0) ? c + 1 : c;
    }
    if (c == 0x178) return 0xFF;
    if (c >= 0x391 && c <= 0x3AB && c != 0x3A2) return c + 32;
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    if (c >= 0x460 && c <= 0x4FF && !(c >= 0x482 && c <= 0x489)) return (c & 1) ? c : c + 1;
    return c;
}
