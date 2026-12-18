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

// Paginate EPUBs with the firmware's own layout code, as the reader does when it opens a
// book whose page index is missing or stale: EpubParser::load, then indexChapters, which
// lays out every chapter without drawing to count its pages. Each book is read in a
// process of its own, so a crash or hang in one is reported and the run goes on.
//
// For each book this prints one tab-separated line: the status (OK, FAIL, CRASH, or HANG),
// the chapter count, the page count, the seconds load and indexChapters took, the peak
// heap use in KB while the book was read, the book's path, and notes: where it stopped,
// the error, each sanitizer finding, malformed chapters, chapters cut short for want of
// memory, and with --draw the slowest spread. A book's sanitizer reports are kept in the
// log directory, as N.log for the Nth book.
#include "frame.h"
#include "imageHandler.h"
#include "profile.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include "host.h"
#include "Epub.h"
#include "hyphenator.h"
#include "device.h"
#include "notificationHandler.h"
#include "miniz_custom.h"
#if defined(__SANITIZE_ADDRESS__)
#include <sanitizer/lsan_interface.h>
#endif

// The sanitizers' defaults: UBSan reports every finding with a backtrace and continues, so a
// book's findings are all seen; leaks are looked for once each book is closed, not at exit.
extern "C" const char *__ubsan_default_options() { return "print_stacktrace=1:halt_on_error=0"; }
extern "C" const char *__asan_default_options() { return "detect_leaks=1:leak_check_at_exit=0"; }
extern "C" const char *__lsan_default_options() { return "leak_check_at_exit=0"; }

static const char USAGE[] =
    "usage: layout-check [options] EPUB...\n"
    "  --fonts DIR     the card's fonts, as in /sdcard/fonts (default: none, so the built-in faces)\n"
    "  --font FILE     a font file to add to them; repeat for a family's faces\n"
    "  --family NAME   the font family, as Book settings lists it (default: the first --font's\n"
    "                  family, else Bitstream Vera Sans)\n"
    "  --size PT       the font size in points, the nearest the family offers (default 16 px)\n"
    "  --pixels N      the font size in pixels per em\n"
    "  --usage WHICH   where the reader's font replaces the book's: all, body (default), or none\n"
    "  --line-height F the reader's Line height, a factor on the book's (default 1, As book)\n"
    "  --psram BYTES   free PSRAM when a book is opened, below which chapters are cut short\n"
    "                  (default 64M, more than any book needs; the device has about 6M)\n"
    "  -j N            read N books at once (default 1)\n"
    "  --timeout S     report a book as hung after S seconds (default 600)\n"
    "  --work DIR      the run's card and data directories (default: a new one in $TMPDIR)\n"
    "  --logs DIR      where sanitizer reports go (default: WORK/logs)\n"
    "  --draw          also draw every spread of each book, as turning its pages does, and\n"
    "                  report the slowest\n"
    "  --check-starts  draw every spread from its chapter's start and from its own, and\n"
    "                  count those that differ\n"
    "  --open PAGE     also open each book, paginated, at page PAGE (from 0), as a start into it\n"
    "                  does: load it with its page counts but no pages' starts, draw the spread,\n"
    "                  and lay out the spreads after and before it, timing each\n"
    "  --render PAGE   also draw the spread holding page PAGE (from 0) of each book...\n"
    "  --png PREFIX    ...into PREFIX.png, or PREFIX-N.png for the Nth book of several\n"
    "  --metadata      print each book's title, author, sort names, and series as the device\n"
    "                  reads them, rather than lay it out\n"
    "  --inject N      fail allocations at N points of each book's opening, one at a time,\n"
    "                  catching each as the device does, and look for leaks\n"
    "  --budget NAME=BYTES  set a cache's budget (chapters, items, dithered) or the PSRAM\n"
    "                  those leave free (spare), as the console's \"cache budget\"\n"
    "  --margins H[,V] the page margins in points (default 4)\n"
    "  --paragraph-spacing LINES, --paragraph-indent EMS  as Book settings sets them (-1 As book)\n"
    "  --bold          the Default font weight Bold\n"
    "  --read TURNS    after counting, read as cache-test --budgets does on the device, after a\n"
    "                  restart and reopened: open the middle chapter, turn TURNS spreads\n"
    "                  forward and --back N (default 3) back, printing each step's seconds as\n"
    "                  READ lines (with --cache-stats, its counts)\n"
    "  --read-open P,Q the pages the book is opened at first, after a restart and reopened, as\n"
    "                  the device opens it where it was left before opening the chapter\n"
    "  --cache-stats   print each cache's hits, misses, and size after each phase of each book\n"
    "                  (paginate, draw, open), as CACHE lines\n"
    "  --tlsf SIZE     give the firmware ESP-IDF's heap (TLSF) of SIZE, as the device's PSRAM,\n"
    "                  so its free space breaks up as the device's does (no sanitizers)\n"
    "  --tlsf-dump PREFIX  with --serial and --tlsf, write the heap's blocks, with where each\n"
    "                  in use was allocated, to PREFIX-N.tsv after each book N whose largest\n"
    "                  free block fell by 64K or more, and PREFIX-end.tsv after the last\n"
    "  --serial        read the books one after another in this process, as the device opens\n"
    "                  them, and print the heap still allocated after each, to find growth\n"
    "                  that outlives a book\n"
    "  --hyphenation DIR  the card's hyphenation folder (default: none, so English built in)\n"
    "  --hyphens WHICH    the Hyphenation setting: always (default), book, or off\n"
    "  --chapters WHERE   where chapters begin: next (the next page, default) or spread\n"
    "  --hyphenate        print each word given in place of EPUBs with its breaks marked,\n"
    "                  in --lang's patterns (default en-us), rather than lay out books\n"
    "  -v              print the firmware's log to stderr\n";

struct Options {
    std::string fontsDir, family, work, logs, png, hyphenationDir, lang = "en-us";
    std::vector<std::string> hyphenate; // words to print with their breaks, rather than lay out books
    int hyphens = HYPHENATE_ALWAYS;
    int chapterStart = CHAPTERS_NEXT_PAGE;
    std::vector<std::string> fonts;
    double points = 0;
    int pixels = 16; // the firmware's default size
    int usage = FontHandler::USE_BODY;
    int jobs = 1;
    double lineHeight = 0;     // the reader's line height factor, or 0 for As book
    double marginH = -1, marginV = -1;      // --margins H,V in points, or the firmware's default
    double paragraphSpacing = -2, paragraphIndent = -2;   // lines and ems; -1 As book; -2 the default
    int bold = -1;             // --bold: the Default font weight Bold
    int timeout = 600;
    int render = -1;
    int open = -1;
    bool drawAll = false;
    bool checkStarts = false;
    bool serial = false;
    size_t tlsf = 0;
    std::string tlsfDump;
    bool metadata = false;
    bool cacheStats = false;
    int read = -1;             // --read TURNS: read as the device does (see readLikeDevice)
    int back = 3;              // --back N: spreads turned back after --read's
    int readOpen[2] = {-1, -1}; // --read-open P,Q: the pages the book opens at in each state
    std::vector<std::pair<std::string, size_t>> budgets;   // --budget NAME=BYTES   // --cache-stats: the caches' counts after each phase of a book
    int inject = 0;            // --inject N: fail allocations at N points of each book's opening
};

static FILE *out; // the report, since the firmware prints to stdout
static Options opt;

static double now()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static long parseSize(const char *s)
{
    char *end;
    double v = strtod(s, &end);
    switch (*end) {
    case 'k': case 'K': v *= 1024; break;
    case 'm': case 'M': v *= 1024 * 1024; break;
    case 'g': case 'G': v *= 1024 * 1024 * 1024; break;
    }
    return (long)v;
}

static void makeDir(const std::string &path)
{
    if (mkdir(path.c_str(), 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "layout-check: cannot make %s: %s\n", path.c_str(), strerror(errno));
        exit(2);
    }
}

static std::string absolute(const std::string &path)
{
    char *real = realpath(path.c_str(), nullptr);
    if (!real) {
        fprintf(stderr, "layout-check: %s: %s\n", path.c_str(), strerror(errno));
        exit(2);
    }
    std::string result = real;
    free(real);
    return result;
}

static std::string baseName(const std::string &path)
{
    size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// Make the card: its fonts directory links to the fonts given, so the firmware indexes
// them as it would the card's.
static void makeCard()
{
    std::string fontsDir = host.cardDir + "/fonts";
    makeDir(host.cardDir);
    makeDir(fontsDir);
    std::vector<std::string> files;
    if (!opt.fontsDir.empty()) {
        DIR *dir = opendir(opt.fontsDir.c_str());
        if (!dir) {
            fprintf(stderr, "layout-check: %s: %s\n", opt.fontsDir.c_str(), strerror(errno));
            exit(2);
        }
        while (struct dirent *entry = readdir(dir))
            if (entry->d_name[0] != '.') files.push_back(absolute(opt.fontsDir + "/" + entry->d_name));
        closedir(dir);
    }
    for (const auto &font : opt.fonts) files.push_back(absolute(font));
    // The card's hyphenation folder, if one is given.
    if (!opt.hyphenationDir.empty()) {
        std::string link = host.cardDir + "/hyphenation";
        unlink(link.c_str());
        if (symlink(absolute(opt.hyphenationDir).c_str(), link.c_str()) != 0) {
            fprintf(stderr, "layout-check: cannot link %s: %s\n", link.c_str(), strerror(errno));
            exit(2);
        }
    }
    for (const auto &file : files) {
        std::string link = fontsDir + "/" + baseName(file);
        unlink(link.c_str());
        if (symlink(file.c_str(), link.c_str()) != 0) {
            fprintf(stderr, "layout-check: cannot link %s: %s\n", link.c_str(), strerror(errno));
            exit(2);
        }
    }
}

// Start the firmware's renderer and fonts as boot does, and choose the book font as the
// settings would.
static void startFirmware()
{
    Device &device = Device::getInstance();
    Renderer *renderer = new Renderer();
    device.renderer = renderer;
    device.notificationHandler = new NotificationHandler();
    // As boot does, the renderer is given a framebuffer to start with. HtmlParser replaces
    // it, so it is kept here too, where the leak check sees it.
    static std::vector<unsigned char> framebuffer(FRAME_BYTES);
    renderer->framebuffer = framebuffer.data();
    FontHandler &fonts = renderer->fontHandler;
    fonts.indexFonts();
    fonts.setUiFamily(""); // Device::applyMenuFont with the default setting
    std::string family = opt.family;
    if (family.empty() && !opt.fonts.empty()) {
        std::string path = "/sdcard/fonts/" + baseName(opt.fonts[0]);
        for (const auto &f : fonts.families)
            for (const auto &style : f.stylePaths)
                if (style == path) family = f.name;
        if (family.empty()) {
            fprintf(stderr, "layout-check: %s is not a font the firmware lists\n", opt.fonts[0].c_str());
            exit(2);
        }
    }
    if (family.empty()) family = FontHandler::BUILTIN_FAMILY;
    int index = -1;
    for (size_t i = 0; i < fonts.families.size(); i++)
        if (fonts.families[i].name == family || fonts.families[i].label == family) index = i;
    if (index < 0) {
        fprintf(stderr, "layout-check: no font family %s; the families are:\n", family.c_str());
        for (const auto &f : fonts.families) fprintf(stderr, "  %s\n", f.label.c_str());
        exit(2);
    }
    device.renderSettings.fontFamily = index;
    int pixels = opt.pixels;
    if (opt.points > 0) {
        // The nearest size the family offers, as Book settings lists them.
        int want = lround(opt.points * 10), best = -1;
        for (auto [offered, decipoints] : fonts.families[index].sizes())
            if (best < 0 || abs(decipoints - want) < abs(best - want)) {
                best = decipoints;
                pixels = offered;
            }
    }
    device.renderSettings.fontPoints = pixels;
    device.renderSettings.fontUsage = opt.usage;
    if (opt.lineHeight > 0) device.renderSettings.lineHeight = (int)lround(opt.lineHeight * SPACING_ONE);
    device.renderSettings.hyphenation = opt.hyphens;
    device.renderSettings.chapterStart = opt.chapterStart;
    if (opt.marginH >= 0) device.renderSettings.marginsHorizontal = (int)lround(opt.marginH * SPACING_ONE);
    if (opt.marginV >= 0) device.renderSettings.marginsVertical = (int)lround(opt.marginV * SPACING_ONE);
    if (opt.paragraphSpacing > -2) device.renderSettings.paragraphSpacing = opt.paragraphSpacing < 0 ? -1 : (int)lround(opt.paragraphSpacing * SPACING_ONE);
    if (opt.paragraphIndent > -2) device.renderSettings.paragraphIndent = opt.paragraphIndent < 0 ? -1 : (int)lround(opt.paragraphIndent * SPACING_ONE);
    if (opt.bold >= 0) device.renderSettings.fontBold = opt.bold;
    device.loadFont();
    fprintf(stderr, "layout-check: %s at %d px (%s), usage %s\n", fonts.currentFont.family.c_str(),
            fonts.currentFont.pixels, FontHandler::sizeName(fonts.currentFont.decipoints).c_str(),
            opt.usage == FontHandler::USE_ALL ? "all" : opt.usage == FontHandler::USE_BODY ? "body" : "none");
}

// Write a spread, the left page then the right, as a grayscale PNG. A page is 480 pixels
// wide and 648 high, stored as the panels take it (the layout of the dump diptyx cmd screens reads).
static bool writeSpread(const std::string &path, const unsigned char *left, const unsigned char *right)
{
    const int width = EPD_HEIGHT, height = EPD_WIDTH;
    std::vector<uint8_t> pixels(2 * width * height);
    for (int page = 0; page < 2; page++) {
        const unsigned char *buf = page ? right : left;
        for (int y = 0; y < height; y++)
            for (int x = 0; x < width; x++) {
                int fx = width - 1 - x;
                // The two planes' level of ink (frame.h), drawn at the grays the panels showed:
                // white, about a third, about two thirds, black.
                int at = y / 8 + fx * (height / 8), bit = 1 << (7 - y % 8);
                bool low = buf[at] & bit, high = buf[PLANE_BYTES + at] & bit;
                static const uint8_t gray[4] = {255, 170, 85, 0};
                pixels[y * 2 * width + page * width + x] = gray[low ? (high ? 3 : 2) : (high ? 1 : 0)];
            }
    }
    size_t size = 0;
    void *png = tdefl_write_image_to_png_file_in_memory(pixels.data(), 2 * width, height, 1, &size);
    FILE *f = png ? fopen(path.c_str(), "wb") : nullptr;
    bool ok = f && fwrite(png, 1, size, f) == size;
    if (f) ok = fclose(f) == 0 && ok;
    mz_free(png);
    return ok;
}

// Draw the spread beginning at page as the reader does when it is turned to: the pages,
// then the page numbers over them. The time it took is recorded if it is the slowest.
static bool drawSpread(EpubParser &parser, Book &book, int page, unsigned char *left, unsigned char *right)
{
    BookResult &result = *host.result;
    Renderer *renderer = Device::getInstance().renderer;
    result.drawing = page;
    double start = now();
    book.currentPage = page;
    bool drawn = parser.renderPageToBuffers(page, left, right, 1);
    if (drawn) {
        renderer->drawPageOverlay(left, page + 1, book.totalPageCount);
        renderer->drawPageOverlay(right, page + 2, book.totalPageCount);
        result.spreads++;
        // $LAYOUT_CHECK_HASH: a checksum of each spread drawn, to compare two builds' pixels.
        if (getenv("LAYOUT_CHECK_HASH")) {
            uint64_t h = 1469598103934665603ULL;
            for (const unsigned char *p : {left, right})
                for (size_t i = 0; i < FRAME_BYTES; i++) h = (h ^ p[i]) * 1099511628211ULL;
            fprintf(out, "SPREAD\t%s\t%d\t%016llx\n", host.bookPath.c_str(), page, (unsigned long long)h);
        }
    }
    double seconds = now() - start;
    if (seconds > result.slowestSpread) {
        result.slowestSpread = seconds;
        result.slowestPage = page;
    }
    result.drawing = -1;
    return drawn;
}

#if __has_include("allocation.h")
#include "allocation.h"
// Open and paginate the book with one allocation failed on purpose, at each of opt.inject
// points spread over an opening's allocations (and each of the first twenty), catching the
// failure as the device's main loop does: the book's objects are destroyed as it unwinds, and
// LeakSanitizer then looks for anything left behind. A picture's failure is caught where the
// picture is drawn, and the opening goes on without it.
static void injectFailures(const std::string &path)
{
    BookResult &result = *host.result;
    auto open = [&](unsigned failAt) {
        Memory::failAfter(failAt);
        try {
            Book book(path, baseName(path), "", "", 0);
            EpubParser parser(path);
            if (parser.load(&book)) {
                Device::getInstance().state = Device::State::Reading;
                parser.indexChapters();
                std::vector<unsigned char> left(FRAME_BYTES), right(left.size());
                if (book.totalPageCount > 0) parser.renderPageToBuffers(0, left.data(), right.data(), 1);
            }
        } catch (const std::bad_alloc &) {
            result.injectCaught++;
        }
        Memory::failAfter(0);
#if defined(__SANITIZE_ADDRESS__)
        __lsan_do_recoverable_leak_check();
#endif
    };
    unsigned start = Memory::allocations();
    open(0);
    unsigned total = Memory::allocations() - start;
    result.injectAllocations = total;
    for (int k = 1; k <= opt.inject + 20; k++) {
        unsigned n = k <= 20 ? k : 1 + (unsigned)((uint64_t)total * (k - 20) / (opt.inject + 1));
        if (n > total) break;
        open(n);
        result.injectTried++;
    }
}
#else
static void injectFailures(const std::string &) {}
#endif

#if __has_include("cacheStats.h")
#include "cacheStats.h"
// The caches' counts since the last phase, as "CACHE PHASE NAME hits=..." lines.
static void cacheStatsAfter(const char *phase)
{
    if (!opt.cacheStats) return;
    std::string prefix = std::string("CACHE\t") + phase + "\t";
    CacheStats::print(out, prefix.c_str());
    fflush(out);
    CacheStats::reset();
}
#else
static void cacheStatsAfter(const char *) {}
#endif

// Read as cache-test --budgets reads on the device, after the book is counted: in two states,
// "restart" (a parser of its own, the dithered pictures and the book's faces let go, as after
// a restart) and "reopen" (another new parser, all else kept, as after closing the book and
// opening it again). In each, open the chapter in the middle of the spine (its spread, then
// the next and the previous, as the reader prerenders them), turn opt.read spreads forward
// (each turn laying out the spread after the new one), then opt.back back (each laying out
// the one before). Each step's seconds are printed as "READ STATE-STEP SECONDS", and with
// --cache-stats its counts, steps "jump" and "turns".
static double phaseStart;
static void readPhase(const std::string &phase)
{
    fprintf(out, "READ\t%s\t%.6f\n", phase.c_str(), now() - phaseStart);
#ifdef DIPTYX_PROFILE
    // Each component's own time in the step (built with -DPROFILE=ON), as the device's "profile" gives it.
    static int64_t lastSelf[PROFILE_COUNT];
    static uint32_t lastCalls[PROFILE_COUNT];
    fprintf(out, "PROFILE\t%s", phase.c_str());
    for (int i = 0; i < PROFILE_COUNT; i++) {
        fprintf(out, "\t%s=%lld/%u", profileNames[i], (long long)(profileSelfUs[i] - lastSelf[i]), (unsigned)(profileCalls[i] - lastCalls[i]));
        lastSelf[i] = profileSelfUs[i];
        lastCalls[i] = profileCalls[i];
    }
    fprintf(out, "\n");
#endif
    cacheStatsAfter(phase.c_str());
    phaseStart = now();
}

static void readLikeDevice(Book &book, const std::string &path, unsigned char *left, unsigned char *right)
{
    cacheStatsAfter("draw");   // whatever came before
    int chapters = (int)book.chapterPageCounts.size();
    int first = 0;
    for (int c = 0; c < chapters / 2; c++) first += book.chapterPageCounts[c];
    first &= ~1;
    for (const char *state : {"restart", "reopen"}) {
        if (!strcmp(state, "restart")) {
            Image::forgetDithered();
            Device::getInstance().renderer->fontHandler.useBook("");
        }
        Book again(book);
        // A copy leaves out the pages' starts, which the device reads from the book's record.
        again.pageStarts = book.pageStarts;
        again.tocPages = book.tocPages;
        again.currentPage = first;
        EpubParser parser(path);
        if (!parser.load(&again)) return;
        auto spread = [&](int p) {
            if (p < 0 || p >= again.totalPageCount) return;
            again.currentPage = p;
            parser.renderPageToBuffers(p, left, right, 1);
        };
        // Opened where it was left, as the device opens it before the chapter is opened, so
        // the caches start as the device's do; not counted in the steps.
        int at = opt.readOpen[strcmp(state, "restart") ? 1 : 0];
        if (at >= 0) {
            spread(at);
            spread(at + 2);
            spread(at - 2);
        }
        CacheStats::reset();
#ifdef DIPTYX_PROFILE
        readPhase(std::string(state) + "-open");   // so each step's profile is its own
#endif
        phaseStart = now();
        int page = first;
        spread(page);
        spread(page + 2);
        spread(page - 2);
        readPhase(std::string(state) + "-jump");
        for (int k = 0; k < opt.read && page + 2 < again.totalPageCount; k++) {
            page += 2;
            spread(page + 2);
        }
        for (int k = 0; k < opt.back && page >= 2; k++) {
            page -= 2;
            spread(page - 2);
        }
        readPhase(std::string(state) + "-turns");
    }
}

// Read one book in this process, filling in result.
static void readBook(const std::string &path, int number, int count)
{
    if (opt.inject) {
        injectFailures(path);
        host.result->loaded = host.result->indexed = true;   // what failed is in the notes
        return;
    }
    BookResult &result = *host.result;
    Device &device = Device::getInstance();
    host.bookPath = path;
    host.bookBase = host.peak = host.allocated;
#if __has_include("cacheStats.h")
    CacheStats::reset();   // the work directory's setup is not the book's
    for (auto &[name, bytes] : opt.budgets)
        if (!CacheStats::setBudget(name, bytes)) fprintf(stderr, "layout-check: no cache %s\n", name.c_str());
#endif
    double start = now();
    {
        Book book(path, baseName(path), "", "", 0);
        EpubParser parser(path);
        result.loaded = parser.load(&book);
        if (result.loaded && opt.metadata) {
            fprintf(out, "META\t%s\t%s\t%s\t%s\t%s\t%g\t%s\n", book.title.c_str(), book.author.c_str(), book.sortTitle.c_str(),
                    book.sortAuthor.c_str(), book.series.c_str(), book.seriesIndex, path.c_str());
            fflush(out);
        }
        else if (result.loaded) {
            device.state = Device::State::Reading;
            parser.indexChapters();
            cacheStatsAfter("paginate");
            result.indexed = true;
            result.chapters = book.chapterCount;
            result.pages = book.totalPageCount;
        }
        result.seconds = now() - start;
        result.peak = host.peak - host.bookBase;
        std::vector<unsigned char> left(FRAME_BYTES), right(left.size());
        if (result.indexed && opt.drawAll) {
            for (int page = 0; page < book.totalPageCount; page += 2) drawSpread(parser, book, page, left.data(), right.data());
            result.peak = host.peak - host.bookBase;
            cacheStatsAfter("draw");
        }
        // Each spread after the first of its chapter drawn as the reader drew it before, laying
        // the chapter out from its start, and as it does now, from the left page's recorded
        // start (Book::pageStarts): the two must be the same, pixel for pixel.
        if (result.indexed && opt.checkStarts) {
            std::vector<unsigned char> fromChapter(left.size()), fromChapterRight(left.size());
            result.firstDiffer = -1;
            for (int page = 2; page < book.totalPageCount; page += 2) {
                int inChapter = parser.getCurrentPageInChapter(page), chapter = parser.getCurrentChapter(page);
                if (inChapter == 0) continue;
                if (chapter < (int)book.pageStarts.size() && inChapter < (int)book.pageStarts[chapter].size() &&
                    book.pageStarts[chapter][inChapter].usable) result.startsUsable++;
                EpubParser::drawFromPageStarts = false;
                bool a = drawSpread(parser, book, page, fromChapter.data(), fromChapterRight.data());
                EpubParser::drawFromPageStarts = true;
                bool b = drawSpread(parser, book, page, left.data(), right.data());
                result.startsChecked++;
                if (a != b || fromChapter != left || fromChapterRight != right) {
                    // $LAYOUT_CHECK_DIFFS names a folder for the first such spread of each book,
                    // drawn both ways: N-chapter.png and N-start.png.
                    const char *diffs = getenv("LAYOUT_CHECK_DIFFS");
                    if (result.firstDiffer < 0 && diffs) {
                        std::string base = std::string(diffs) + "/" + std::to_string(number);
                        writeSpread(base + "-chapter.png", fromChapter.data(), fromChapterRight.data());
                        writeSpread(base + "-start.png", left.data(), right.data());
                    }
                    if (result.firstDiffer < 0) result.firstDiffer = page;
                    result.startsDiffer++;
                }
            }
        }
        if (result.indexed && opt.open >= 0) {
            int page = std::min(opt.open, std::max(0, book.totalPageCount - 1)) & ~1;
            Book again(book); // the page counts, not the pages' starts, which are not saved
            again.currentPage = page;
            EpubParser reopened(path);
            double t0 = now();
            bool loaded = reopened.load(&again);
            double t1 = now();
            if (loaded) reopened.renderPageToBuffers(page, left.data(), right.data(), 1);
            double t2 = now();
            if (loaded && page + 2 < again.totalPageCount) reopened.renderPageToBuffers(page + 2, left.data(), right.data(), 2);
            double t3 = now();
            if (loaded && page >= 2) reopened.renderPageToBuffers(page - 2, left.data(), right.data(), 0);
            double t4 = now();
            result.opening[0] = t1 - t0, result.opening[1] = t2 - t1, result.opening[2] = t3 - t2, result.opening[3] = t4 - t3;
            cacheStatsAfter("open");
        }
        if (result.indexed && opt.read >= 0) readLikeDevice(book, path, left.data(), right.data());
        if (result.indexed && opt.render >= 0) {
            int page = std::min(opt.render, std::max(0, book.totalPageCount - 1)) & ~1;
            std::string png = opt.png + (count > 1 ? "-" + std::to_string(number) : "") + ".png";
            if (drawSpread(parser, book, page, left.data(), right.data()) && !writeSpread(png, left.data(), right.data()))
                fprintf(stderr, "layout-check: cannot write %s\n", png.c_str());
        }
    }
#if defined(__SANITIZE_ADDRESS__)
    __lsan_do_recoverable_leak_check();
#endif
}

// The sanitizer reports in a book's log, each once: an error's kind and where it was
// found, with source paths from the firmware's directory.
static std::string sanitizerFindings(const std::string &log, bool &leak)
{
    std::ifstream in(log);
    std::string line, found;
    leak = false;
    auto shorten = [](std::string text) {
        size_t at = text.find("/firmware_source/");
        if (text[0] == '/' && at != std::string::npos) text = text.substr(at + 17);
        return text;
    };
    auto add = [&](const std::string &finding) {
        if (found.find(finding) == std::string::npos) found += (found.empty() ? "" : ", ") + finding;
    };
    while (std::getline(in, line)) {
        size_t at;
        if (line.find("ERROR: LeakSanitizer") != std::string::npos) leak = true;
        else if ((at = line.find("ERROR: AddressSanitizer: ")) != std::string::npos) {
            // The kind of error, then the first frame in the firmware or the libraries.
            std::string kind = line.substr(at + 25);
            kind = kind.substr(0, kind.find(" on "));
            std::string frame;
            while (std::getline(in, line) && frame.empty())
                if (line.find("    #") == 0 && line.find("/firmware_source/") != std::string::npos)
                    frame = shorten(line.substr(line.rfind(' ') + 1));
            add(kind + " at " + frame);
        } else if ((at = line.find(": runtime error: ")) != std::string::npos)
            add(shorten(line.substr(0, at)) + ": " + line.substr(at + 17));
        else if (line.find("esp_restart called") != std::string::npos)
            add("esp_restart called");
    }
    return found;
}

struct Slot {
    pid_t pid = 0;
    int book = -1;
    double started = 0;
    bool killed = false;
};

int main(int argc, char **argv)
{
    static const struct option longOptions[] = {
        {"fonts", required_argument, nullptr, 'F'}, {"font", required_argument, nullptr, 'f'},
        {"family", required_argument, nullptr, 'a'}, {"size", required_argument, nullptr, 's'},
        {"pixels", required_argument, nullptr, 'p'}, {"usage", required_argument, nullptr, 'u'},
        {"line-height", required_argument, nullptr, 'g'},
        {"psram", required_argument, nullptr, 'm'}, {"timeout", required_argument, nullptr, 't'},
        {"work", required_argument, nullptr, 'w'}, {"logs", required_argument, nullptr, 'l'},
        {"draw", no_argument, nullptr, 'd'}, {"read", required_argument, nullptr, 'R'}, {"margins", required_argument, nullptr, 'G'},
        {"paragraph-spacing", required_argument, nullptr, 'Q'}, {"paragraph-indent", required_argument, nullptr, 'N'}, {"bold", no_argument, nullptr, 'D'}, {"back", required_argument, nullptr, 'b'}, {"read-open", required_argument, nullptr, 'P'}, {"cache-stats", no_argument, nullptr, 'K'}, {"budget", required_argument, nullptr, 'B'}, {"check-starts", no_argument, nullptr, 'C'}, {"serial", no_argument, nullptr, 'S'}, {"tlsf", required_argument, nullptr, 'T'}, {"tlsf-dump", required_argument, nullptr, 'U'}, {"metadata", no_argument, nullptr, 'M'},
        {"hyphenation", required_argument, nullptr, 'H'}, {"hyphens", required_argument, nullptr, 'Y'}, {"chapters", required_argument, nullptr, 'X'},
        {"hyphenate", no_argument, nullptr, 'W'}, {"lang", required_argument, nullptr, 'L'}, {"render", required_argument, nullptr, 'r'}, {"open", required_argument, nullptr, 'O'}, {"png", required_argument, nullptr, 'o'},
        {"inject", required_argument, nullptr, 'I'},
        {"help", no_argument, nullptr, 'h'}, {nullptr, 0, nullptr, 0}};
    int c;
    while ((c = getopt_long(argc, argv, "j:vh", longOptions, nullptr)) != -1) {
        switch (c) {
        case 'F': opt.fontsDir = optarg; break;
        case 'f': opt.fonts.push_back(optarg); break;
        case 'a': opt.family = optarg; break;
        case 's': opt.points = atof(optarg); break;
        case 'p': opt.pixels = atoi(optarg); break;
        case 'u':
            if (!strcmp(optarg, "all")) opt.usage = FontHandler::USE_ALL;
            else if (!strcmp(optarg, "body")) opt.usage = FontHandler::USE_BODY;
            else if (!strcmp(optarg, "none")) opt.usage = FontHandler::USE_NONE;
            else { fputs(USAGE, stderr); return 2; }
            break;
        case 'g': opt.lineHeight = atof(optarg); break;
        case 'm': host.psram = parseSize(optarg); break;
        case 't': opt.timeout = atoi(optarg); break;
        case 'w': opt.work = optarg; break;
        case 'l': opt.logs = optarg; break;
        case 'd': opt.drawAll = true; break;
        case 'K': opt.cacheStats = true; break;
        case 'R': opt.read = atoi(optarg); break;
        case 'G': if (sscanf(optarg, "%lf,%lf", &opt.marginH, &opt.marginV) == 1) opt.marginV = opt.marginH; break;
        case 'Q': opt.paragraphSpacing = atof(optarg); break;
        case 'N': opt.paragraphIndent = atof(optarg); break;
        case 'D': opt.bold = 1; break;
        case 'b': opt.back = atoi(optarg); break;
        case 'P': sscanf(optarg, "%d,%d", &opt.readOpen[0], &opt.readOpen[1]); break;
        case 'B': {
            const char *eq = strchr(optarg, '=');
            if (!eq) { fprintf(stderr, "layout-check: --budget NAME=BYTES\n"); return 2; }
            opt.budgets.push_back({std::string(optarg, eq - optarg), (size_t)parseSize(eq + 1)});
            break;
        }
        case 'C': opt.checkStarts = true; break;
        case 'S': opt.serial = true; break;
        case 'T': opt.tlsf = parseSize(optarg); break;
        case 'U': opt.tlsfDump = optarg; break;
        case 'M': opt.metadata = true; break;
        case 'I': opt.inject = atoi(optarg); break;
        case 'H': opt.hyphenationDir = optarg; break;
        case 'Y':
            if (!strcmp(optarg, "always")) opt.hyphens = HYPHENATE_ALWAYS;
            else if (!strcmp(optarg, "book")) opt.hyphens = HYPHENATE_BOOK;
            else if (!strcmp(optarg, "off")) opt.hyphens = HYPHENATE_OFF;
            else { fputs(USAGE, stderr); return 2; }
            break;
        case 'X':
            if (!strcmp(optarg, "next")) opt.chapterStart = CHAPTERS_NEXT_PAGE;
            else if (!strcmp(optarg, "spread")) opt.chapterStart = CHAPTERS_NEW_SPREAD;
            else { fputs(USAGE, stderr); return 2; }
            break;
        case 'W': opt.hyphenate.push_back(""); break;
        case 'L': opt.lang = optarg; break;
        case 'r': opt.render = atoi(optarg); break;
        case 'O': opt.open = atoi(optarg); break;
        case 'o': opt.png = optarg; break;
        case 'j': opt.jobs = std::max(1, atoi(optarg)); break;
        case 'v': host.verbose = true; break;
        default: fputs(USAGE, stderr); return c == 'h' ? 0 : 2;
        }
    }
    if (optind >= argc || (opt.render >= 0) != !opt.png.empty()) {
        fputs(USAGE, stderr);
        return 2;
    }
    std::vector<std::string> books(argv + optind, argv + argc);
    if (opt.hyphenate.empty())
        for (auto &book : books) book = absolute(book);
    if (!opt.png.empty() && opt.png[0] != '/') opt.png = absolute(".") + "/" + opt.png;

    // The report goes to the real stdout; what the firmware prints goes to stderr with -v,
    // else nowhere.
    out = fdopen(dup(1), "w");
    setvbuf(out, nullptr, _IOLBF, 0);
    int quiet = host.verbose ? dup(2) : open("/dev/null", O_WRONLY);
    dup2(quiet, 1);
    close(quiet);

    if (opt.work.empty()) {
        const char *tmp = getenv("TMPDIR");
        std::string pattern = std::string(tmp ? tmp : "/tmp") + "/layout-check.XXXXXX";
        if (!mkdtemp(pattern.data())) {
            perror("layout-check: mkdtemp");
            return 2;
        }
        opt.work = pattern;
    }
    makeDir(opt.work);
    opt.work = absolute(opt.work);
    if (opt.logs.empty()) opt.logs = opt.work + "/logs";
    makeDir(opt.logs);
    opt.logs = absolute(opt.logs);
    host.cardDir = opt.work + "/card";
    host.dataDir = opt.work + "/data";
    makeCard();
    makeDir(host.dataDir);
    fprintf(stderr, "layout-check: work in %s\n", opt.work.c_str());

    hostCountHeap();
    if (opt.tlsf && !hostTlsfStart(opt.tlsf)) {
        fprintf(stderr, "layout-check: --tlsf needs a build with ESP-IDF's heap and no sanitizers\n");
        return 2;
    }
    startFirmware();
    fflush(nullptr);

    // --hyphenate: each word with its breaks marked, as the layout would find them.
    if (!opt.hyphenate.empty()) {
        const Hyphenator *hyphenator = Hyphenator::forLanguage(Hyphenator::languageId(opt.lang));
        if (!hyphenator) {
            fprintf(stderr, "layout-check: no hyphenation patterns for %s\n", opt.lang.c_str());
            return 1;
        }
        for (const std::string &text : books) {
            std::vector<int> word;
            for (size_t i = 0; i < text.size();) {
                unsigned char c = text[i];
                int length = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
                int code = length == 1 ? c : c & (0x7F >> length);
                for (int k = 1; k < length && i + k < text.size(); k++) code = (code << 6) | (text[i + k] & 0x3F);
                word.push_back(hyphenLower(code));
                i += length;
            }
            std::vector<bool> breaks;
            hyphenator->breaks(word.data(), word.size(), breaks);
            std::string marked;
            size_t letter = 0;
            for (size_t i = 0; i < text.size(); letter++) {
                if (letter > 0 && letter < breaks.size() && breaks[letter]) marked += '-';
                unsigned char c = text[i];
                int length = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
                marked += text.substr(i, length);
                i += length;
            }
            fprintf(out, "%s\n", marked.c_str());
        }
        return 0;
    }

    // In one process, a book's leftovers stay for the next, as on the device: print the heap
    // allocated after each book, and how much more than after the one before.
    if (opt.serial) {
        BookResult result;
        host.dataDir = opt.work + "/data-0";
        makeDir(host.dataDir);
        long before = host.allocated;
        size_t lastLargest = 0;
        fprintf(out, opt.tlsf ? "book\tpages\theld KB\tgrew KB\tfree KB\tlargest KB\tfailed\tpath\n"
                              : "book\tpages\theld KB\tgrew KB\tpath\n");
        for (size_t i = 0; i < books.size(); i++) {
            memset(&result, 0, sizeof(result));
            result.drawing = -1;
            host.result = &result;
            hostTlsfBook(i + 1);
            readBook(books[i], i + 1, books.size());
            if (opt.tlsf) {
                size_t free, largest;
                long failed;
                hostTlsfInfo(free, largest, failed);
                fprintf(out, "%zu\t%d\t%ld\t%ld\t%zu\t%zu\t%ld\t%s\n", i + 1, result.pages, host.allocated / 1024,
                        (host.allocated - before) / 1024, free / 1024, largest / 1024, failed, books[i].c_str());
                if (!opt.tlsfDump.empty() && lastLargest && largest + 64 * 1024 <= lastLargest)
                    hostTlsfDump((opt.tlsfDump + "-" + std::to_string(i + 1) + ".tsv").c_str());
                lastLargest = largest;
            } else
                fprintf(out, "%zu\t%d\t%ld\t%ld\t%s\n", i + 1, result.pages, host.allocated / 1024,
                        (host.allocated - before) / 1024, books[i].c_str());
            fflush(out);
            before = host.allocated;
        }
        if (!opt.tlsfDump.empty()) hostTlsfDump((opt.tlsfDump + "-end.tsv").c_str());
        return 0;
    }

    // Each book's result is in memory shared with its process.
    int jobs = std::min<int>(opt.jobs, books.size());
    BookResult *results = (BookResult *)mmap(nullptr, sizeof(BookResult) * jobs, PROT_READ | PROT_WRITE,
                                             MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    std::vector<Slot> slots(jobs);
    size_t next = 0;
    int running = 0, failures = 0;
    while (next < books.size() || running) {
        for (int s = 0; s < jobs && next < books.size(); s++) {
            if (slots[s].pid) continue;
            BookResult *result = &results[s];
            memset(result, 0, sizeof(*result));
            result->drawing = -1;
            int number = next + 1;
            std::string log = opt.logs + "/" + std::to_string(number) + ".log";
            std::string data = opt.work + "/data-" + std::to_string(s);
            makeDir(data);
            fflush(nullptr);
            pid_t pid = fork();
            if (pid == 0) {
                int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if (!host.verbose) dup2(fd, 2);
                if (!host.verbose) dup2(fd, 1);
                close(fd);
                fprintf(stderr, "layout-check: %s\n", books[next].c_str());
                host.result = result;
                host.dataDir = data;
                readBook(books[next], number, books.size());
                fflush(nullptr);
                _exit(0);
            }
            slots[s] = {pid, (int)next, now(), false};
            next++;
            running++;
        }
        int status;
        pid_t pid = waitpid(-1, &status, WNOHANG);
        if (pid <= 0) {
            for (auto &slot : slots)
                if (slot.pid && !slot.killed && now() - slot.started > opt.timeout) {
                    kill(slot.pid, SIGKILL);
                    slot.killed = true;
                }
            usleep(20000);
            continue;
        }
        int s = 0;
        while (s < jobs && slots[s].pid != pid) s++;
        if (s == jobs) continue;
        Slot slot = slots[s];
        slots[s].pid = 0;
        running--;
        const BookResult &r = results[s];
        std::string log = opt.logs + "/" + std::to_string(slot.book + 1) + ".log";
        bool leak;
        std::string finding = sanitizerFindings(log, leak);
        const char *state;
        std::vector<std::string> notes;
        double seconds = r.indexed ? r.seconds : now() - slot.started;
        // Where a book stopped: the spread being drawn, or the chapter being laid out.
        std::string where = r.drawing >= 0 ? "drawing page " + std::to_string(r.drawing)
                                           : r.chapter[0] ? "in " + std::string(r.chapter) : "";
        if (slot.killed) {
            state = "HANG";
            if (!where.empty()) notes.push_back(where);
        } else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            state = "CRASH";
            if (!where.empty()) notes.push_back(where);
            if (WIFSIGNALED(status)) notes.push_back(std::string("signal ") + strsignal(WTERMSIG(status)));
        } else
            state = r.loaded && r.indexed ? "OK" : "FAIL";
        if (strcmp(state, "OK") && r.error[0]) notes.push_back(r.error);
        if (leak) notes.push_back("memory leaked");
        if (!finding.empty()) notes.push_back(finding);
        if (!finding.empty() || leak) notes.push_back("see " + std::to_string(slot.book + 1) + ".log");
        if (r.malformed) notes.push_back(std::to_string(r.malformed) + " chapters malformed");
        if (r.spreads && opt.drawAll)
            notes.push_back("drew " + std::to_string(r.spreads) + " spreads, the slowest at page " + std::to_string(r.slowestPage) +
                            " in " + std::to_string(r.slowestSpread).substr(0, 5) + " s");
        if (opt.open >= 0)
            notes.push_back("opened in " + std::to_string(r.opening[0]).substr(0, 5) + " s, drawn in " +
                            std::to_string(r.opening[1]).substr(0, 5) + " s, next " + std::to_string(r.opening[2]).substr(0, 5) +
                            " s, previous " + std::to_string(r.opening[3]).substr(0, 5) + " s");
        if (opt.inject)
            notes.push_back("failed " + std::to_string(r.injectTried) + " of " + std::to_string(r.injectAllocations) +
                            " allocations in turn, " + std::to_string(r.injectCaught) + " caught at the book");
        if (r.lowMemory) notes.push_back(std::to_string(r.lowMemory) + " chapters cut short for memory");
        if (opt.checkStarts)
            notes.push_back(std::to_string(r.startsUsable) + " of " + std::to_string(r.startsChecked) + " spreads from their starts");
        if (opt.checkStarts && r.startsDiffer)
            notes.push_back(std::to_string(r.startsDiffer) + " of " + std::to_string(r.startsChecked) +
                            " spreads differ from their pages' starts, the first at page " + std::to_string(r.firstDiffer));
        if (strcmp(state, "OK")) failures++;
        std::string joined;
        for (const auto &note : notes) joined += (joined.empty() ? "" : "; ") + note;
        fprintf(out, "%s\t%d\t%d\t%.2f\t%ld\t%s\t%s\n", state, r.chapters, r.pages, seconds, (r.peak + 1023) / 1024,
                books[slot.book].c_str(), joined.c_str());
        // A clean book's log holds only its name.
        if (finding.empty() && !leak && !strcmp(state, "OK") && !host.verbose) unlink(log.c_str());
    }
    fflush(nullptr);
    _exit(failures ? 1 : 0);
}
