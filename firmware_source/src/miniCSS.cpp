#include "profile.h"
#include "allocation.h"
#include "cacheStats.h"
#include "miniCSS.h"
#include "board.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include <optional>
#include <cstdint>
#include "xmlTree.h"
#include "split.h"
#include "stash.h"
#include <algorithm>
#include <strings.h>
#include <string.h>
#include <sys/stat.h>
#include <unordered_map>
#include "cardFolder.h"

// The properties books' sheets and the reader's give most, and those the layout reads, sorted,
// kept in flash; a name not among them is UNKNOWN_PROPERTY.
static const char *const CSS_PROPERTIES[] = {
    "-epub-hyphens", "-moz-hyphens", "-ms-hyphens", "-webkit-hyphens", "-webkit-initial-letter",
    "-webkit-shape-margin", "-webkit-shape-outside", "adobe-hyphenate", "background", "background-color",
    "border", "border-bottom", "border-bottom-color", "border-bottom-style", "border-bottom-width",
    "border-collapse", "border-color", "border-left", "border-left-color", "border-left-style",
    "border-left-width", "border-radius", "border-right", "border-right-color", "border-right-style",
    "border-right-width", "border-spacing", "border-style", "border-top", "border-top-color",
    "border-top-style", "border-top-width", "border-width", "bottom", "break-after", "break-before",
    "break-inside", "caption-side", "clear", "color", "content", "direction", "display", "float",
    "float-defer", "float-offset", "float-reference", "font", "font-family", "font-feature-settings",
    "font-kerning", "font-size", "font-stretch", "font-style", "font-variant", "font-variant-caps",
    "font-variant-ligatures", "font-variant-numeric", "font-weight", "height", "hyphens",
    "initial-letter", "left", "letter-spacing", "line-height", "list-style", "list-style-image",
    "list-style-position", "list-style-type", "margin", "margin-bottom", "margin-inline-end",
    "margin-inline-start", "margin-left", "margin-right", "margin-top", "max-height", "max-width",
    "min-height", "min-width", "orphans", "outline", "overflow", "padding", "padding-bottom",
    "padding-inline-end", "padding-inline-start", "padding-left", "padding-right", "padding-top",
    "page-break-after", "page-break-before", "page-break-inside", "position", "right",
    "shape-image-threshold", "shape-margin", "shape-outside", "src", "text-align", "text-align-last",
    "text-decoration", "text-indent", "text-rendering", "text-shadow", "text-transform", "top",
    "unicode-bidi", "vertical-align", "visibility", "white-space", "widows", "width", "word-break",
    "word-spacing", "word-wrap", "writing-mode", "z-index",
};

std::string_view cssProperty(std::string_view name)
{
    auto first = std::begin(CSS_PROPERTIES), last = std::end(CSS_PROPERTIES);
    auto found = std::lower_bound(first, last, name, [](const char *a, std::string_view b) { return std::string_view(a) < b; });
    if (found != last && name == *found) return *found;
    // Others share one name, as nothing reads them: each kept once for as long as the
    // firmware ran, books' vendor properties added up from book to book, in whichever mode
    // first named them.
    return UNKNOWN_PROPERTY;
}

// The text without the white space around it, where it is.
static std::string_view trimmed(std::string_view text)
{
    const auto begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string_view::npos) return {};
    const auto end = text.find_last_not_of(" \t\r\n");
    return text.substr(begin, end - begin + 1);
}

std::string trim(const std::string& str) {
    const auto begin = str.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) return "";
    const auto end = str.find_last_not_of(" \t\r\n");
    return str.substr(begin, end - begin + 1);
}

static std::string lower(std::string s)
{
    for (char &c : s) c = tolower((unsigned char)c);
    return s;
}

// The reader's defaults for HTML elements, as browsers have them, with list and quote
// indents suited to the narrow page. The reader's paragraph spacing and indent, when set,
// replace paragraphs' margins and indents.
static const char USER_AGENT_CSS[] = R"(
p { margin-top: 1em; margin-bottom: 1em }
h1 { font-size: 2em; font-weight: bold; margin-top: 0.67em; margin-bottom: 0.67em }
h2 { font-size: 1.5em; font-weight: bold; margin-top: 0.83em; margin-bottom: 0.83em }
h3 { font-size: 1.17em; font-weight: bold; margin-top: 1em; margin-bottom: 1em }
h4 { font-weight: bold; margin-top: 1.33em; margin-bottom: 1.33em }
h5 { font-size: 0.83em; font-weight: bold; margin-top: 1.67em; margin-bottom: 1.67em }
h6 { font-size: 0.67em; font-weight: bold; margin-top: 2.33em; margin-bottom: 2.33em }
b, strong, th { font-weight: bold }
i, em, cite, var, dfn, address { font-style: italic }
code, kbd, samp, tt { font-family: monospace }
pre { font-family: monospace; white-space: pre; margin-top: 1em; margin-bottom: 1em }
center, caption, th { text-align: center }
small { font-size: smaller }
big { font-size: larger }
sub { vertical-align: sub; font-size: smaller }
sup { vertical-align: super; font-size: smaller }
blockquote, figure { margin-top: 1em; margin-bottom: 1em; margin-left: 1.5em; margin-right: 1.5em }
figure, h1, h2, h3, h4, h5, h6 { break-inside: avoid }
ul, ol, dl { margin-top: 1em; margin-bottom: 1em }
ul, ol { padding-inline-start: 1.5em }
ol { list-style-type: decimal }
li ul, li ol, li dl, ul ul, ol ol, ul ol, ol ul { margin-top: 0; margin-bottom: 0 }
dd { margin-inline-start: 1.5em }
)";

enum { ORIGIN_READER, ORIGIN_BOOK, ORIGIN_ATTRIBUTE };

static std::string withoutComments(const std::string &css)
{
    std::string out;
    out.reserve(css.size());
    for (size_t i = 0; i < css.size(); i++) {
        if (css[i] == '/' && i + 1 < css.size() && css[i + 1] == '*') {
            size_t end = css.find("*/", i + 2);
            if (end == std::string::npos) break;
            i = end + 1;
            continue;
        }
        out += css[i];
    }
    return out;
}

// This returns the end of the block opening at open, a '{'.
static size_t blockEnd(std::string_view css, size_t open)
{
    int depth = 0;
    for (size_t i = open; i < css.size(); i++) {
        if (css[i] == '{') depth++;
        else if (css[i] == '}' && --depth == 0) return i;
    }
    return std::string::npos;
}

static bool isFontSize(const std::string &token)
{
    static const char *const keywords[] = {"xx-small", "x-small", "small", "medium", "large", "x-large", "xx-large", "smaller", "larger"};
    for (const char *keyword : keywords)
        if (token == keyword) return true;
    return isdigit((unsigned char)token[0]) || (token[0] == '.' && token.size() > 1);
}

// Set property in styles, expanding the shorthands the reader uses into their properties.
static void declare(StyleMap &styles, const std::string &property, const std::string &value)
{
    if (property == "margin" || property == "padding") {
        std::string part[4];
        int n = 0;
        forEachWord(value, [&](std::string_view word) { if (n < 4) part[n++] = word; });
        if (n == 0) return;
        std::string top = part[0], right = n > 1 ? part[1] : part[0], bottom = n > 2 ? part[2] : part[0], left = n > 3 ? part[3] : right;
        styles[property + "-top"] = top;
        styles[property + "-right"] = right;
        styles[property + "-bottom"] = bottom;
        styles[property + "-left"] = left;
    } else if (property == "font") {
        // [style] [variant] [weight] size[/line-height] family
        std::string family;
        bool sized = false;
        forEachWord(lower(value), [&](std::string_view word) {
            std::string token(word);
            if (sized) family += (family.empty() ? "" : " ") + token;
            else if (token == "italic" || token == "oblique") styles["font-style"] = token;
            else if (token == "small-caps") styles["font-variant"] = token;
            else if (token == "bold" || token == "bolder" || token == "lighter" || (token.size() == 3 && isdigit((unsigned char)token[0]) && token[1] == '0'))
                styles["font-weight"] = token;
            else if (token == "normal") return;
            else if (isFontSize(token)) {
                styles["font-size"] = token.substr(0, token.find('/'));
                sized = true;
            }
        });
        if (!family.empty()) styles["font-family"] = family;
    } else if (property == "list-style") {
        styles["list-style-type"] = value;
    } else {
        styles[property] = value;
    }
}

StyleMap parse_declarations(std::string_view block)
{
    StyleMap styles;
    forEachField(block, ';', [&](std::string_view field) {
        std::string line(field);
        size_t colon = line.find(':');
        if (colon == std::string::npos) return;
        std::string key = lower(trim(line.substr(0, colon)));
        std::string value = trim(line.substr(colon + 1));
        if (!key.empty() && !value.empty()) declare(styles, key, value);
    });
    return styles;
}

StyleSheet::Data &StyleSheet::writable()
{
    if (!data) data = std::make_shared<Data>();
    else if (data->defaults) {
        // A book's first rule: a layer of its own over the defaults, shared, not copied.
        auto layer = std::make_shared<Data>();
        layer->base = data;
        layer->baseRules = data->baseRules + data->ordered;
        data = layer;
    } else if (data.use_count() > 1) data = std::make_shared<Data>(*data);
    Data &sheet = const_cast<Data &>(*data);
    sheet.identity.renew();   // the memo's entries for it as it was answer no more
    return sheet;
}

StyleSheet::StyleSheet(Defaults) { makeDefaults(); }

// A sheet starts as the reader's defaults, which every chapter of every book shares, so they
// are parsed once and copied.
const StyleSheet &StyleSheet::defaultSheet()
{
    static const StyleSheet defaults{Defaults()};
    return defaults;
}

StyleSheet::StyleSheet()
{
    *this = defaultSheet();
}

void StyleSheet::prepareDefaults()
{
    StyleSheet sheet;
    // The blocks the sheets kept on the card are read through (the stash's), made now with
    // the defaults.
    if (!BOARD_PSRAM) Stash::prepare();
}

void StyleSheet::parse(const std::string &css, const std::string &base)
{
    parse(css, ORIGIN_BOOK, base);
}

static std::string unquoted(std::string s)
{
    s = trim(s);
    if (s.size() >= 2 && (s[0] == '"' || s[0] == '\'') && s.back() == s[0]) s = s.substr(1, s.size() - 2);
    return s;
}

void StyleSheet::addFontFace(const StyleMap &declarations, const std::string &base)
{
    FontFace face;
    auto found = declarations.find("font-family");
    if (found == declarations.end()) return;
    face.family = lower(unquoted(found->second));
    found = declarations.find("src");
    if (found == declarations.end()) return;
    // Use the first url(...) in the list. local() fonts are the device's, which it does not have.
    size_t url = found->second.find("url(");
    if (url == std::string::npos) return;
    size_t end = found->second.find(')', url);
    if (end == std::string::npos) return;
    face.url = unquoted(found->second.substr(url + 4, end - url - 4));
    face.base = base;
    found = declarations.find("font-weight");
    if (found != declarations.end()) {
        // normal, bold, a weight, or a variable font's range of them.
        std::vector<int> weights;
        forEachWord(lower(trim(found->second)), [&](std::string_view w) {
            std::string word(w);
            if (word == "normal") weights.push_back(400);
            else if (word == "bold" || word == "bolder") weights.push_back(700);
            else if (word == "lighter") weights.push_back(100);
            else if (int n = atoi(word.c_str()); n >= 1 && n <= 1000) weights.push_back(n);
        });
        if (!weights.empty()) {
            face.weightLow = std::min(weights.front(), weights.back());
            face.weightHigh = std::max(weights.front(), weights.back());
        }
    }
    found = declarations.find("font-style");
    if (found != declarations.end()) face.italic = lower(trim(found->second)) != "normal";
    // Compiled for the card, the faces are written with it, and read from it as it is
    // attached.
    if (compiling) cardFace(face);
    else addFace(writable().fontFaces, std::move(face));
}

bool StyleSheet::addFace(FontFaces &faces, FontFace &&face)
{
    if (faces.size() >= FACES_MOST) {
        static bool said = false;
        if (!said) ESP_LOGW("css", "more than %u faces in a sheet: the rest are left out", (unsigned)FACES_MOST);
        said = true;
        return false;
    }
    for (const FontFace &f : faces)
        if (f == face) return false;
    faces.push_back(std::move(face));
    return true;
}

// A shape-outside url() is relative to the style sheet it is written in, which its
// declaration does not record, so it is made relative to the book here: marked with U+001F
// before the path within the book, which the layout reads as resolved.
static StyleMap withSheetUrls(StyleMap declarations, const std::string &base)
{
    for (const char *property : {"shape-outside", "-webkit-shape-outside"}) {
        auto found = declarations.find(property);
        if (found == declarations.end()) continue;
        std::string &value = found->second;
        size_t url = value.find("url(");
        size_t end = url == std::string::npos ? url : value.find(')', url);
        if (end == std::string::npos) continue;
        std::string path = unquoted(value.substr(url + 4, end - url - 4));
        bool scheme = !path.empty() && isalpha((unsigned char)path[0]) && path.find(':') != std::string::npos &&
                      path.find(':') < path.find('/');
        if (path.empty() || path[0] == '/' || scheme) continue;
        std::string dir = base.substr(0, base.find_last_of('/') + 1);
        value = value.substr(0, url) + "url(\x1f" + dir + path + ")" + value.substr(end + 1);
    }
    return declarations;
}

void StyleSheet::parseStream(const std::function<size_t(char *, size_t)> &read, const std::string &base,
                             const std::string &card, Memory::Pool *reading)
{
    // Without PSRAM, a sheet the caller names is kept on the card: compiled the first time,
    // from then on only opened. A sheet that cannot be is parsed into memory, within the
    // rules' budget.
    if (!BOARD_PSRAM && !card.empty() && cardBegin(card)) return;
    struct Done {
        StyleSheet &sheet;
        bool finished = false;
        ~Done()
        {
            if (!finished) sheet.cardEnd(false);   // left by an exception: the compiling dropped
        }
    } done{*this};
    // A piece ends where a block closes at the sheet's top level, outside comments and
    // quoted strings, once it holds a kilobyte or more; or, at the most, at PIECE_MOST, so a
    // block never closed (a malformed sheet) is not gathered whole, the rule it cuts left out
    // as malformed. Over both corpora the longest rule is 3.9 KB but for the Tey books' 10 KB
    // background picture, which nothing draws. The piece is made that size at once: grown by
    // doubling, a selector of 9 KB asked for 15 KB. Parsed into memory, without PSRAM, a
    // sheet is read only as far as IN_MEMORY_TEXT: its rules take about as much as their text.
    static const size_t PIECE_MOST = 4 * 1024, IN_MEMORY_TEXT = 8 * 1024;
    size_t parsedText = 0;
    bool bounded = !BOARD_PSRAM && !compiling;
    // In reading's pool: in the sheet's, kept, its 4 KB was refused beside what is kept,
    // cutting a chapter short (Peace Talks).
    std::string piece;
    {
        std::optional<Memory::Region::Use> region;
        if (reading) region.emplace(*reading);
        piece.reserve(PIECE_MOST);
    }
    char buffer[512];
    ParseState state;
    int depth = 0;
    bool comment = false;
    char quote = 0, previous = 0;
    for (size_t n; (n = read(buffer, sizeof buffer)) > 0;) {
        for (size_t i = 0; i < n; i++) {
            char c = buffer[i];
            // A comment is left out as it is read, so the piece is parsed where it is.
            if (comment) {
                if (previous == '*' && c == '/') {
                    comment = false;
                    c = 0;   // not the start of another comment
                }
                previous = c;
                continue;
            }
            piece += c;
            if (quote) {
                if (c == quote && previous != '\\') quote = 0;
                else if (c == '\\' && previous == '\\') c = 0;   // an escaped backslash escapes nothing after it
            } else if (previous == '/' && c == '*') {
                comment = true;
                // Its "/*" goes too (the slash, at a piece's start, ended the last piece).
                piece.resize(piece.size() >= 2 ? piece.size() - 2 : 0);
                c = 0;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '{') {
                depth++;
            } else if (c == '}' && depth > 0) {
                depth--;
            }
            // Parsed once a kilobyte is held, after a block's end, or at PIECE_MOST: what the
            // parse could not finish (a prelude or a rule cut) begins the next piece, so no
            // cut splits a rule, and the open blocks carry in state. A rule longer than a
            // piece is dropped whole, as malformed.
            if ((c == '}' && piece.size() >= 1024) || piece.size() >= PIECE_MOST) {
                parsedText += piece.size();
                size_t read = parseText(piece, ORIGIN_BOOK, base, state);
                piece.erase(0, read);
                if (piece.size() >= PIECE_MOST) {
                    piece.clear();
                    depth = 0;
                    comment = false;
                    quote = 0;
                }
            }
            previous = c;
        }
        if (bounded && parsedText >= IN_MEMORY_TEXT) {
            ESP_LOGW("css", "a style sheet parsed into memory is read only to its first %u bytes", (unsigned)IN_MEMORY_TEXT);
            piece.clear();
            break;
        }
    }
    if (!piece.empty()) parseText(piece, ORIGIN_BOOK, base, state);
    done.finished = true;
    cardEnd(true);
}

void StyleSheet::parse(const std::string &rawCss, int origin, const std::string &base)
{
    parseText(withoutComments(rawCss), origin, base);
}

// Each rule's prelude and block are read in place: a piece of a streamed sheet (4 KB) copied
// three times over, its prelude, block, and comments left out, asked kept for 4 KB blocks the
// caches at their cap could not give (Shitshow's selector lists).
//
// Without recursion: an @media block that applies is read on into, as if its rules stood
// where it does, and its "}" counted off (state.entered); one that does not is skipped,
// counting its braces (state.skipping). Both are counters, so @media nested to any depth costs
// no stack, and both carry from piece to piece, so a streamed sheet's pieces may begin and end
// inside such a block (parseStream), which gives the next piece what is returned as not yet
// read (a prelude or rule the piece cut). Nesting is a conjunction: a rule is read only when every
// block around it applies, as only applying blocks are entered.
void StyleSheet::parseText(std::string_view css, int origin, const std::string &base)
{
    ParseState state;
    parseText(css, origin, base, state);
}

size_t StyleSheet::parseText(std::string_view css, int origin, const std::string &base, ParseState &state)
{
    size_t pos = 0;
    while (pos < css.size()) {
        // Within a block being skipped, to its end.
        while (state.skipping > 0 && pos < css.size()) {
            if (css[pos] == '{') state.skipping++;
            else if (css[pos] == '}') state.skipping--;
            pos++;
        }
        if (pos >= css.size()) return pos;
        size_t open = css.find('{', pos);
        size_t semicolon = css.find(';', pos);
        size_t shut = css.find('}', pos);
        // The end of a block entered.
        if (state.entered > 0 && shut < open) {
            state.entered--;
            pos = shut + 1;
            continue;
        }
        // What is left (a prelude without its block yet) waits for the next piece.
        if (open == std::string_view::npos) return pos;
        std::string_view prelude = trimmed(css.substr(pos, open - pos));
        if (!prelude.empty() && prelude[0] == '@' && semicolon < open) {
            pos = semicolon + 1; // @import, @charset, @namespace
            continue;
        }
        if (!prelude.empty() && prelude[0] == '@') {
            // A screen's @media rules apply. Kindle, print, and other at-rules do not.
            std::string query = lower(std::string(prelude));
            if (query.compare(0, 6, "@media") == 0 && query.find("amzn") == std::string::npos &&
                query.find("print") == std::string::npos && query.find("kindle") == std::string::npos) {
                state.entered++;
                pos = open + 1;
                continue;
            }
            size_t close = blockEnd(css, open);
            bool fontFace = query.compare(0, 10, "@font-face") == 0;
            // An @font-face cut waits for its block's end in the next piece; another at-rule
            // is skipped on into it.
            if (close == std::string_view::npos && fontFace) return pos;
            if (close == std::string_view::npos) {
                state.skipping = 1;
                pos = open + 1;
                continue;
            }
            if (fontFace)
                addFontFace(parse_declarations(css.substr(open + 1, close - open - 1)), base);
            pos = close + 1;
            continue;
        }
        size_t close = blockEnd(css, open);
        if (close == std::string_view::npos) return pos;   // its block's end in the next piece
        addRule(prelude, withSheetUrls(parse_declarations(css.substr(open + 1, close - open - 1)), base), origin);
        pos = close + 1;
    }
    return pos;
}

uint32_t StyleSheet::NamePool::add(std::string_view text)
{
    std::string_view name = text.substr(0, 1000);
    uint32_t need = (uint32_t)name.size() + 1;
    if (blocks.empty() || used == UINT32_MAX || used + need > sizes.back()) {
        // From 128 bytes, each block twice the last, to a kilobyte: a sheet's names began with a
        // kilobyte, mostly empty, for each sheet linked and the probe, 2 to 3 KB of the kept
        // pool's 16 when the cascade ran out.
        uint32_t size = std::max<uint32_t>(blocks.empty() ? 128 : std::min<uint32_t>(1024, 2 * sizes.back()), need);
        blocks.push_back(std::shared_ptr<char[]>(new char[size]));
        sizes.push_back(size);
        used = 0;
    }
    uint32_t place = (uint32_t)((blocks.size() - 1) << 16) | used;
    memcpy(blocks.back().get() + used, name.data(), name.size());
    blocks.back()[used + name.size()] = 0;
    used += need;
    return place;
}

// The hash the index files a rule by (FNV-1a), of its last compound's key.
static uint32_t keyHash(const char *key, size_t length)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < length; i++) h = (h ^ (unsigned char)key[i]) * 16777619u;
    return h;
}

// A style sheet kept on the card (parseStream): compiled once, in the order its rules come,
// then read a rule at a time as the cascade asks. Little-endian:
//   header   the magic, the rules, where the chains' heads are, the first-letter rules'
//            chain, where the @font-face rules are and how many
//   records  rules, each chain's together (regrouped once the sheet is read): the next rule
//            in its chain, its key's hash, its declarations, its order in the sheet, its
//            priority, its flags (contextual, ::first-letter), and its compounds (combinator,
//            :first-child and :last-child, tag, id, classes), each followed by its declaration
//            block (a count, then each property and value)
//   heads    a rule chain for each of HEADS hashes, by keyHash as the index files them
//   faces    the @font-face rules (family, URL, base, weights, italic)
// Strings are a 16-bit length and the bytes. Offsets of 0 end a chain.
static const char *CARD_DIR = "/sdcard/book_data/styles";
static const uint64_t CARD_BUDGET = 4ull << 20;
static const char CARD_MAGIC[8] = {'D', 'X', 'C', 'S', 'S', ' ', '2', '\n'};   // 2: rules by chain
static const uint32_t CARD_HEADER = 32, HEADS = 256;
static CacheStats::Counter cardBlockStats("css blocks");

// The card's sheets' bytes are read through the stash's blocks (stash.h), a block at a time,
// the least recently used given up first.
namespace {
const uint32_t BLOCK = Stash::BLOCK;

}


struct StyleSheet::CardSheet {
    std::string path;
    Stash::File file;   // read alone: compiled once, it never changes
    // Or the sheet in flash (the reader's defaults, src/defaultSheet.h), read in place.
    const uint8_t *image = nullptr;
    uint32_t imageSize = 0;
    uint32_t rules = 0, headsAt = 0, firstLetterHead = 0, facesAt = 0, faceCount = 0, size = 0;
    // Its @font-face rules, read once as it opens, shared by every sheet that links it: copied
    // into each chapter's sheet, a book of many faces held them a chapter's worth at a time in
    // kept, which then refused the next (As You Wish: 4,497 chapters cut short).
    FontFaces faces;
    bool failed = false;   // a read failed: no more rules are read


    bool read(uint32_t at, void *buffer, uint32_t length)
    {
        uint8_t *out = static_cast<uint8_t *>(buffer);
        if (image) {
            if (at > imageSize || length > imageSize - at) return false;
            memcpy(out, image + at, length);
            return true;
        }
        while (length) {
            uint32_t number = at / BLOCK;
            uint32_t offset = at - number * BLOCK;
            // Through the stash's blocks.
            uint32_t n = std::min(length, BLOCK - offset);
            if (!file.read(at, out, n)) return false;
            out += n;
            at += n;
            length -= n;
        }
        return true;
    }
    uint32_t word(uint32_t at)
    {
        uint8_t b[4];
        if (!read(at, b, 4)) {
            failed = true;
            return 0;
        }
        return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
    }
    uint32_t half(uint32_t &at)
    {
        uint8_t b[2];
        if (!read(at, b, 2)) failed = true;
        at += 2;
        return failed ? 0 : b[0] | b[1] << 8;
    }
    uint8_t byte(uint32_t &at)
    {
        uint8_t b = 0;
        if (!read(at, &b, 1)) failed = true;
        at++;
        return b;
    }
    std::string string(uint32_t &at)
    {
        uint32_t length = half(at);
        std::string s(length, '\0');
        if (length && !read(at, &s[0], length)) failed = true;
        at += length;
        return s;
    }
    void string(uint32_t &at, std::string &into)
    {
        uint32_t length = half(at);
        into.resize(length);
        if (length && !read(at, &into[0], length)) failed = true;
        at += length;
    }
    // The declarations of the rule at at, each given in turn, read from the card, with its
    // order and priority: none is kept, so a lookup's rules cost no memory (their chunks,
    // places, and shared declarations took more than the cascade's page in the tight books).
    template <typename F> void declarations(uint32_t at, int &order, int &priority, F &&each)
    {
        uint32_t q = word(at + 8);
        order = (int)word(at + 12);
        priority = (int)word(at + 16);
        for (uint32_t n = half(q); n > 0 && !failed; n--) {
            string(q, property);
            string(q, value);
            if (!failed) each(property, value);
        }
    }
    std::string property, value;   // a declaration read (declarations), keeping their room

    bool open(const std::string &name, FontFaces &faces)
    {
        path = name;
        if (!file.open(path)) return false;
        return openHeader(faces, file.size());
    }
    // The sheet in flash at bytes, of size bytes.
    bool openImage(const char *name, const uint8_t *bytes, uint32_t size, FontFaces &faces)
    {
        path = name;
        image = bytes;
        imageSize = size;
        return openHeader(faces, size);
    }
    bool openHeader(FontFaces &faces, uint32_t fileSize)
    {
        uint8_t h[CARD_HEADER];
        if (!read(0, h, sizeof h) || memcmp(h, CARD_MAGIC, sizeof CARD_MAGIC) != 0) return false;
        auto get = [&](int i) { return h[i] | h[i + 1] << 8 | h[i + 2] << 16 | (uint32_t)h[i + 3] << 24; };
        rules = get(8);
        headsAt = get(12);
        firstLetterHead = get(16);
        facesAt = get(20);
        faceCount = get(24);
        size = get(28);
        // Whole: as long as its header says, as one cut short in its writing is not.
        if (fileSize != size || headsAt + HEADS * 4 > size) return false;
        uint32_t at = facesAt;
        for (uint32_t i = 0; i < faceCount && !failed; i++) {
            FontFace face;
            face.family = string(at);
            face.url = string(at);
            face.base = string(at);
            face.weightLow = half(at);
            face.weightHigh = half(at);
            face.italic = byte(at);
            addFace(faces, std::move(face));
        }
        return !failed;
    }

    // A rule's selector, read into the layer into; its declarations' place, and its bytes
    // there.
    void readSelector(uint32_t at, Data &into, Rule &rule, uint32_t &declarations, size_t &bytes)
    {
        uint32_t p = at + 8;   // past the chain's next and the hash
        declarations = word(p);
        rule.order = (int)word(p + 4);
        rule.priority = (int)word(p + 8);
        p += 12;
        uint8_t flags = byte(p);
        rule.contextual = flags & 1;
        rule.firstLetter = flags & 2;
        rule.compoundCount = byte(p);
        rule.compoundFirst = (uint32_t)into.compounds.size();
        bytes = 96;
        for (int i = 0; i < rule.compoundCount && !failed; i++) {
            Compound compound;
            compound.combinator = (char)byte(p);
            uint8_t position = byte(p);
            compound.firstChild = position & 1;
            compound.lastChild = position & 2;
            // Each name read into the scratch string, which keeps its room, and copied once,
            // into the names' block.
            string(p, property);
            if (!property.empty()) compound.tag = into.names.add(property);
            bytes += property.size();
            string(p, property);
            if (!property.empty()) compound.id = into.names.add(property);
            bytes += property.size();
            compound.classCount = (uint16_t)half(p);
            compound.classFirst = (uint32_t)into.classNames.size();
            for (int k = 0; k < compound.classCount && !failed; k++) {
                string(p, property);
                into.classNames.push_back(into.names.add(property));
                bytes += property.size() + 8;
            }
            into.compounds.push_back(compound);
            bytes += sizeof compound + 2;
        }
    }

    // Whether the rule at at matches element, its selector read alone into the probe layer,
    // which holds one rule's at a time; and whether it depends on where the element is. No
    // rule is kept: a match's declarations are folded from the card (declarations). One
    // probe serves every sheet, as lookups come one at a time (one a sheet held a kilobyte of
    // names each), its chunks and names' block kept from rule to rule; it gives way as memory
    // runs short between lookups (releaseProbe), and goes as the mode ends (endMode).
    // A pointer rather than a static: making a Data allocates, which can make memory short,
    // whose handler (releaseProbe) would wait on a static's own initialization.
    static Data *&probeLayer()
    {
        static Data *layer = nullptr;
        return layer;
    }
    bool probe(uint32_t at, const xml::XMLElement &element, bool &contextual)
    {
        // Kept between lookups, so made in the mode's pool rather than the lookup's region,
        // whose page it would hold.
        Memory::Region::Use region(Memory::modePool());
        Data *&layer = CardSheet::probeLayer();
        if (!layer) layer = new Data;
        Data &probeLayer = *layer;
        // Its chunks and names' block kept: cleared, they were made again for every rule read.
        probeLayer.compounds.reuse();
        probeLayer.classNames.reuse();
        probeLayer.names.reuse();
        Rule rule;
        uint32_t declarations;
        size_t bytes;
        readSelector(at, probeLayer, rule, declarations, bytes);
        contextual = rule.contextual;
        return !failed && matches(probeLayer, rule, rule.compoundCount - 1, &element);
    }

    // The place of each rule of the chain from head whose key's hash is hash (any, for
    // ::first-letter's) that matches element; contextual set if any rule of the key (matching or
    // not) depends on where an element is, as the memo must know.
    template <typename F>
    void matching(uint32_t head, uint32_t hash, bool any, const xml::XMLElement &element, bool &contextual, F &&each)
    {
        for (uint32_t at = head, steps = 0; at && !failed && steps < rules; steps++) {
            uint32_t next = word(at);
            if (any || word(at + 4) == hash) {
                // Its selector read into the probe alone; matching, its place given, for its
                // declarations to be folded from the card (declarations).
                bool depends = false;
                if (probe(at, element, depends)) each(at);
                contextual |= depends;
            }
            at = next;
        }
    }
    uint32_t head(uint32_t hash) { return word(headsAt + (hash % HEADS) * 4); }
};

// One CardSheet a file, shared by every sheet that links it while any does.
std::vector<std::weak_ptr<StyleSheet::CardSheet>> &StyleSheet::cardSheets()
{
    static std::vector<std::weak_ptr<CardSheet>> sheets;
    return sheets;
}

static void freeSharedMemo();   // the memo's block let go (SharedMemo, below)

void StyleSheet::endMode()
{
    freeSharedMemo();
    std::vector<std::weak_ptr<CardSheet>>().swap(cardSheets());
    if (Data *&probe = CardSheet::probeLayer()) {
        delete probe;
        probe = nullptr;
    }
}

// As memory runs short: every sheet's rules read let go, to be read again. The blocks stay,
// where they were made at the start.
// A lookup under way (computed, firstLetter): the rules it reads are not let go, and the
// other caches may give way meanwhile. (The whole of Memory held still, the glyphs could not
// give way to the cascade's own blocks in the caches' pool.)
static Memory::Hold cascading;

bool StyleSheet::releaseProbe()
{
    if (cascading.held()) return false;
    Data *&probe = CardSheet::probeLayer();
    if (!probe) return false;
    delete probe;
    probe = nullptr;
    return true;
}

// A sheet as it is compiled for the card: its records written as its rules are parsed, the
// chains' heads and @font-face rules kept until the end.
struct StyleSheet::Compiler {
    std::string path, part;
    FILE *file = nullptr;
    uint32_t at = 0, rules = 0, firstLetterHead = 0;
    uint32_t heads[HEADS] = {};
    FontFaces faces;
    bool ok = true;

    ~Compiler()
    {
        if (file) {
            fclose(file);
            remove(part.c_str());
        }
    }
    bool begin(const std::string &name)
    {
        path = name;
        part = name + ".part";
        mkdir("/sdcard/book_data", 0777);
        mkdir(CARD_DIR, 0777);
        file = fopen(part.c_str(), "wb");
        if (!file) return false;
        uint8_t zero[CARD_HEADER] = {};
        bytes(zero, sizeof zero);
        return ok;
    }
    void bytes(const void *data, size_t n)
    {
        ok = ok && fwrite(data, 1, n, file) == n;
        at += (uint32_t)n;
    }
    void byte(uint8_t v) { bytes(&v, 1); }
    void half(uint32_t v)
    {
        uint8_t b[2] = {(uint8_t)v, (uint8_t)(v >> 8)};
        bytes(b, 2);
    }
    void word(uint32_t v)
    {
        uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
        bytes(b, 4);
    }
    void string(const std::string &s)
    {
        size_t n = std::min<size_t>(s.size(), 0xFFFF);
        half((uint32_t)n);
        bytes(s.data(), n);
    }
    uint32_t declarations(const StyleMap &styles)
    {
        uint32_t where = at;
        half((uint32_t)styles.size());
        for (const auto &[property, value] : styles) {
            string(std::string(property));
            string(value);
        }
        return where;
    }
    // A rule's record, its compounds written by compounds, linked into its chain.
    template <typename F>
    void rule(uint32_t hash, bool firstLetter, uint32_t declarationsAt, int priority, bool contextual, int count, F &&compounds)
    {
        uint32_t &head = firstLetter ? firstLetterHead : heads[hash % HEADS];
        uint32_t where = at;
        word(head);
        word(hash);
        word(declarationsAt);
        word(rules++);
        word((uint32_t)priority);
        byte((contextual ? 1 : 0) | (firstLetter ? 2 : 0));
        byte((uint8_t)count);
        compounds();
        head = where;
    }
    // The rules again, chain by chain, each followed by its declarations, into the file at
    // path: a chain is walked for each element's keys, and through the rules in the order
    // they came it read a block of the card for nearly every rule, the eight kept giving
    // way to one another (compiling Programming Rust's chapters read 1.2 million). Laid out
    // so, it reads a block or two. Its heads are made the new places.
    bool regroup(const std::string &to)
    {
        FILE *in = fopen(part.c_str(), "rb");
        FILE *out = in ? fopen(to.c_str(), "wb") : nullptr;
        if (!out) {
            if (in) fclose(in);
            return false;
        }
        bool good = true;
        uint32_t written = 0;
        std::string record, block;
        auto put = [&](const void *p, size_t n) {
            good = good && fwrite(p, 1, n, out) == n;
            written += (uint32_t)n;
        };
        auto get = [&](uint32_t where, void *p, size_t n) {
            return fseek(in, (long)where, SEEK_SET) == 0 && fread(p, 1, n, in) == n;
        };
        auto put32 = [](std::string &s, size_t i, uint32_t v) {
            for (int k = 0; k < 4; k++) s[i + k] = (char)(v >> (8 * k));
        };
        // The bytes of a string (its 16-bit length and itself) at where, appended to s.
        auto take = [&](uint32_t &where, std::string &s) {
            uint8_t b[2];
            if (!get(where, b, 2)) return false;
            uint32_t n = b[0] | b[1] << 8;
            size_t was = s.size();
            s.resize(was + 2 + n);
            s[was] = (char)b[0];
            s[was + 1] = (char)b[1];
            where += 2;
            if (n && !get(where, &s[was + 2], n)) return false;
            where += n;
            return true;
        };
        uint8_t zero[CARD_HEADER] = {};
        put(zero, sizeof zero);
        auto chain = [&](uint32_t &head) {
            uint32_t from = head;
            head = from ? written : 0;
            while (from && good) {
                // The record: next, hash, declarations, order, priority, flags, count, compounds.
                record.assign(22, '\0');
                if (!get(from, &record[0], 22)) return false;
                auto word = [&](size_t i) { return (uint32_t)(uint8_t)record[i] | (uint32_t)(uint8_t)record[i + 1] << 8 |
                                                   (uint32_t)(uint8_t)record[i + 2] << 16 | (uint32_t)(uint8_t)record[i + 3] << 24; };
                uint32_t next = word(0), declarations = word(8), count = (uint8_t)record[21], where = from + 22;
                for (uint32_t c = 0; c < count; c++) {
                    char two[2];
                    if (!get(where, two, 2)) return false;
                    record.append(two, 2);
                    where += 2;
                    if (!take(where, record) || !take(where, record)) return false;   // tag, id
                    uint8_t b[2];
                    if (!get(where, b, 2)) return false;
                    record.append((const char *)b, 2);
                    where += 2;
                    for (uint32_t k = 0, n = b[0] | b[1] << 8; k < n; k++)
                        if (!take(where, record)) return false;
                }
                // Its declarations, right after it.
                block.clear();
                uint32_t q = declarations;
                uint8_t b[2];
                if (!get(q, b, 2)) return false;
                block.append((const char *)b, 2);
                q += 2;
                for (uint32_t n = b[0] | b[1] << 8; n > 0; n--)
                    if (!take(q, block) || !take(q, block)) return false;
                uint32_t here = written;
                put32(record, 0, next ? here + (uint32_t)(record.size() + block.size()) : 0);
                put32(record, 8, here + (uint32_t)record.size());
                put(record.data(), record.size());
                put(block.data(), block.size());
                from = next;
            }
            return good;
        };
        for (uint32_t &h : heads) good = good && chain(h);
        good = good && chain(firstLetterHead);
        fclose(in);
        at = written;
        // The rest (the heads, the faces, the header) written there, by finish.
        std::swap(file, out);
        if (out) fclose(out);
        if (good) remove(part.c_str());
        else {
            fclose(file);
            file = nullptr;
            remove(to.c_str());
        }
        part = to;
        return good;
    }
    bool finish()
    {
        // The rules regrouped by chain (a second file, the first removed).
        ok = ok && fflush(file) == 0;
        if (ok) {
            fclose(file);
            file = nullptr;
            ok = regroup(path + ".chains");
        }
        if (!ok) return false;
        uint32_t headsAt = at;
        for (uint32_t h : heads) word(h);
        uint32_t facesAt = at;
        for (const FontFace &face : faces) {
            string(face.family);
            string(face.url);
            string(face.base);
            half((uint32_t)face.weightLow);
            half((uint32_t)face.weightHigh);
            byte(face.italic);
        }
        uint8_t h[CARD_HEADER] = {};
        memcpy(h, CARD_MAGIC, sizeof CARD_MAGIC);
        uint32_t fields[] = {rules, headsAt, firstLetterHead, facesAt, (uint32_t)faces.size(), at};
        for (int i = 0; i < 6; i++)
            for (int k = 0; k < 4; k++) h[8 + 4 * i + k] = (uint8_t)(fields[i] >> (8 * k));
        ok = ok && fseek(file, 0, SEEK_SET) == 0 && fwrite(h, 1, sizeof h, file) == sizeof h;
        ok = fclose(file) == 0 && ok;
        file = nullptr;
        if (ok) {
            remove(path.c_str());
            ok = rename(part.c_str(), path.c_str()) == 0;
        }
        if (!ok) remove(part.c_str());
        else trimCardFolder(CARD_DIR, CARD_BUDGET);
        return ok;
    }
};

// The sheet at path, compiled before, opened (or found open) and its rules put after this
// sheet's own, its @font-face rules read. Whether it could be.
bool StyleSheet::attachCard(const std::string &path)
{
    std::shared_ptr<CardSheet> card;
    auto &sheets = cardSheets();
    sheets.erase(std::remove_if(sheets.begin(), sheets.end(), [](const auto &w) { return w.expired(); }), sheets.end());
    for (const auto &w : sheets)
        if (auto open = w.lock(); open && open->path == path) card = open;
    if (!card) {
        static bool registered = false;
        if (!registered) Memory::onShortage(releaseProbe);
        registered = true;
        card = std::make_shared<CardSheet>();
        if (!card->open(path, card->faces)) return false;
        sheets.push_back(card);
    }
    Data &sheet = writable();
    sheet.cards.push_back({card, (int)(sheet.baseRules + sheet.ordered)});
    sheet.ordered += card->rules;
    return true;
}

size_t StyleSheet::fontFaceCount() const
{
    size_t n = data->fontFaces.size();
    for (const Data::Card &card : data->cards) n += card.sheet->faces.size();
    return n;
}

const StyleSheet::FontFace &StyleSheet::fontFace(size_t i) const
{
    for (const Data::Card &card : data->cards) {
        if (i < card.sheet->faces.size()) return card.sheet->faces[i];
        i -= card.sheet->faces.size();
    }
    return data->fontFaces[i];
}

bool StyleSheet::cardBegin(const std::string &card)
{
    std::string path = std::string(CARD_DIR) + "/" + card;
    if (attachCard(path)) return true;
    auto compiler = std::make_unique<Compiler>();
    if (compiler->begin(path)) compiling = compiler.release();
    return false;
}

void StyleSheet::cardEnd(bool finish)
{
    if (!compiling) return;
    std::unique_ptr<Compiler> compiler(compiling);
    compiling = nullptr;
    if (!finish) return;
    // Written whole, it is attached as one compiled before would be. A sheet the card could
    // not keep (full, or failing) is lost to this chapter, as its stream has been read.
    if (!compiler->finish() || !attachCard(compiler->path))
        ESP_LOGE("css", "%s could not be kept on the card; its rules are left out", compiler->path.c_str());
    else
        ESP_LOGI("css", "%s compiled for the card, %u rules", compiler->path.c_str(), (unsigned)compiler->rules);
}

void StyleSheet::cardFace(const FontFace &face)
{
    addFace(compiling->faces, FontFace(face));
}

// The most compounds in a selector and classes in a compound; a rule past either is left out,
// so matching one holds a bounded selector (a selector of 1,000 compounds took 24 KB to
// test). Over both corpora the most are 8 and 4.
static const size_t COMPOUNDS_MOST = 32, CLASSES_MOST = 16;

void StyleSheet::addRule(std::string_view selectors, const StyleMap &declarations, int origin)
{
    // A selector's compound as it is read, before it is kept (Compound).
    struct Parsed {
        std::string tag, id;
        std::vector<std::string> classes;
        char combinator = ' ';
        bool firstChild = false, lastChild = false;
    };
    if (declarations.empty()) return;
    // !important declarations make a rule of their own, which outranks the others.
    StyleMap normal, important;
    for (const auto &[property, value] : declarations) {
        size_t bang = value.find("!important");
        if (bang == std::string::npos) normal[property] = value;
        else important[property] = trim(value.substr(0, bang));
    }
    // One copy of each, which every selector of the list shares.
    normal.shrink();
    important.shrink();
    std::shared_ptr<const StyleMap> shared[2];
    if (!normal.empty()) shared[0] = std::make_shared<const StyleMap>(std::move(normal));
    if (!important.empty()) shared[1] = std::make_shared<const StyleMap>(std::move(important));
    // Compiled for the card, each block is written once, before the rules of its list.
    uint32_t declarationsAt[2] = {};
    if (compiling)
        for (int pass = 0; pass < 2; pass++)
            if (shared[pass]) declarationsAt[pass] = compiling->declarations(*shared[pass]);

    // Each selector of the list, between commas, as forEachField takes them (split.h).
    std::string text;
    for (size_t from = 0; from < selectors.size();) {
        size_t comma = selectors.find(',', from);
        if (comma == std::string_view::npos) comma = selectors.size();
        text = trimmed(selectors.substr(from, comma - from));
        from = comma + 1;
        // ::first-letter (or CSS 2's :first-letter) styles the first letter of what the rest
        // of the selector matches.
        bool firstLetter = false;
        for (const char *pseudo : {"::first-letter", ":first-letter"}) {
            size_t n = strlen(pseudo);
            if (text.size() > n && lower(text.substr(text.size() - n)) == pseudo) {
                text = trim(text.substr(0, text.size() - n));
                firstLetter = true;
                break;
            }
        }
        // Attribute selectors and pseudo-classes but :first-child, :last-child, and
        // :only-child are not matched; their rules are left out.
        if (text.empty() || text.find('[') != std::string::npos) continue;
        std::vector<Parsed> selector;
        char combinator = ' ';
        size_t i = 0;
        bool valid = true;
        while (i < text.size() && valid) {
            if (isspace((unsigned char)text[i])) { i++; continue; }
            if (text[i] == '>' || text[i] == '+' || text[i] == '~') { combinator = text[i]; i++; continue; }
            Parsed compound;
            compound.combinator = combinator;
            combinator = ' ';
            size_t end = text.find_first_of(" \t\r\n>+~", i);
            if (end == std::string::npos) end = text.size();
            std::string part = text.substr(i, end - i);
            i = end;
            // Structural pseudo-classes, after the compound's tag, classes, and id.
            for (size_t colon = part.find(':'); colon != std::string::npos; colon = part.find(':')) {
                size_t next = part.find(':', colon + 1);
                std::string pseudo = lower(part.substr(colon + 1, next == std::string::npos ? std::string::npos : next - colon - 1));
                if (pseudo == "first-child") compound.firstChild = true;
                else if (pseudo == "last-child") compound.lastChild = true;
                else if (pseudo == "only-child") compound.firstChild = compound.lastChild = true;
                else valid = false;
                part.erase(colon, next == std::string::npos ? std::string::npos : next - colon);
            }
            // A compound is a tag, then .class and #id parts.
            size_t mark = part.find_first_of(".#");
            std::string tag = lower(part.substr(0, mark));
            compound.tag = tag == "*" ? "" : tag;
            while (mark != std::string::npos) {
                size_t next = part.find_first_of(".#", mark + 1);
                std::string name = part.substr(mark + 1, next == std::string::npos ? std::string::npos : next - mark - 1);
                if (name.empty() || (part[mark] == '.' && compound.classes.size() >= CLASSES_MOST)) valid = false;
                else if (part[mark] == '.') compound.classes.push_back(name);
                else compound.id = name;
                mark = next;
            }
            if (selector.size() >= COMPOUNDS_MOST) valid = false;
            else selector.push_back(compound);
        }
        if (!valid || selector.empty()) continue;

        int specificity = 0;
        for (const auto &compound : selector)
            specificity += (compound.id.empty() ? 0 : 10000) +
                           100 * (compound.classes.size() + (compound.firstChild || compound.lastChild) + (compound.firstChild && compound.lastChild)) +
                           !compound.tag.empty();
        const Parsed &last = selector.back();
        std::string key = !last.id.empty() ? "#" + last.id : !last.classes.empty() ? "." + last.classes[0] : last.tag.empty() ? "*" : last.tag;
        uint32_t hash = keyHash(key.data(), key.size());
        bool contextual = selector.size() > 1 || last.firstChild || last.lastChild;
        if (compiling) {
            if (selector.size() > 255) continue;
            for (int pass = 0; pass < 2; pass++) {
                if (!shared[pass]) continue;
                compiling->rule(hash, firstLetter, declarationsAt[pass], (pass ? 3 * 1000000 : origin * 1000000) + specificity,
                                contextual, (int)selector.size(), [&] {
                                    for (const Parsed &parsed : selector) {
                                        compiling->byte((uint8_t)parsed.combinator);
                                        compiling->byte((parsed.firstChild ? 1 : 0) | (parsed.lastChild ? 2 : 0));
                                        compiling->string(parsed.tag);
                                        compiling->string(parsed.id);
                                        compiling->half((uint32_t)parsed.classes.size());
                                        for (const std::string &name : parsed.classes) compiling->string(name);
                                    }
                                });
            }
            continue;
        }
        Data *kept = nullptr;   // the sheet its compounds are kept in, once
        uint32_t first = 0;
        for (int pass = 0; pass < 2; pass++) {
            if (!shared[pass]) continue;
            Data &sheet = writable();
            if (!kept) {
                kept = &sheet;
                first = (uint32_t)sheet.compounds.size();
                for (const Parsed &parsed : selector) {
                    Compound compound;
                    if (!parsed.tag.empty()) compound.tag = sheet.names.add(parsed.tag);
                    if (!parsed.id.empty()) compound.id = sheet.names.add(parsed.id);
                    compound.classFirst = (uint32_t)sheet.classNames.size();
                    compound.classCount = (uint16_t)parsed.classes.size();
                    for (const std::string &name : parsed.classes) sheet.classNames.push_back(sheet.names.add(name));
                    compound.combinator = parsed.combinator;
                    compound.firstChild = parsed.firstChild;
                    compound.lastChild = parsed.lastChild;
                    sheet.compounds.push_back(compound);
                }
            }
            Rule rule;
            rule.compoundFirst = first;
            rule.compoundCount = (uint16_t)selector.size();
            rule.contextual = contextual;
            rule.declarations = shared[pass];
            rule.priority = (pass ? 3 * 1000000 : origin * 1000000) + specificity;
            rule.firstLetter = firstLetter;
            rule.order = (int)(sheet.baseRules + sheet.ordered++);
            uint32_t number = (uint32_t)sheet.rules.size();
            if (firstLetter) sheet.firstLetterRules.push_back(number);
            else sheet.index.insert(std::upper_bound(sheet.index.begin(), sheet.index.end(), std::make_pair(hash, UINT32_MAX)),
                                    std::make_pair(hash, number));
            sheet.rules.push_back(std::move(rule));
        }
    }
}

// Whether the element's class attribute lists the name, among its words; read in place, as
// it is asked for every class of every rule an element is matched against.
static bool hasClass(const xml::XMLElement &element, const char *name)
{
    const char *classes = element.Attribute("class");
    if (!classes) return false;
    size_t length = strlen(name);
    for (const char *p = classes; *p;) {
        while (*p && isspace((unsigned char)*p)) p++;
        const char *start = p;
        while (*p && !isspace((unsigned char)*p)) p++;
        if ((size_t)(p - start) == length && memcmp(start, name, length) == 0) return true;
    }
    return false;
}

bool StyleSheet::matches(const Data &layer, const Rule &rule, int last, const xml::XMLElement *element)
{
    if (!element) return false;
    const Compound &compound = layer.compounds[rule.compoundFirst + last];
    if (compound.tag != NamePool::NONE && strcasecmp(layer.names.at(compound.tag), element->Name()) != 0) return false;
    if (compound.id != NamePool::NONE) {
        const char *elementId = element->Attribute("id");
        if (!elementId || strcmp(layer.names.at(compound.id), elementId) != 0) return false;
    }
    for (uint16_t k = 0; k < compound.classCount; k++)
        if (!hasClass(*element, layer.names.at(layer.classNames[compound.classFirst + k]))) return false;
    // By its index, as a chapter read as it is parsed keeps only a few earlier siblings.
    if (compound.firstChild && element->ElementIndex() > 0) return false;
    // An element's later siblings are known only once its parent is complete: in a chapter
    // laid out as it is parsed, inside an element parsed whole (a table, a block kept
    // together), so :last-child matches nothing elsewhere there.
    if (compound.lastChild && (!element->GetDocument()->SiblingsComplete() || element->NextSiblingElement())) return false;
    if (last == 0) return true;
    // A sibling combinator matches the element just before this one (+), or any before it (~).
    if (compound.combinator == '+') return matches(layer, rule, last - 1, element->PreviousSiblingElement());
    if (compound.combinator == '~') {
        for (const xml::XMLElement *sibling = element->PreviousSiblingElement(); sibling; sibling = sibling->PreviousSiblingElement())
            if (matches(layer, rule, last - 1, sibling)) return true;
        return false;
    }
    const xml::XMLNode *parent = element->Parent();
    const xml::XMLElement *ancestor = parent ? parent->ToElement() : nullptr;
    if (compound.combinator == '>') return matches(layer, rule, last - 1, ancestor);
    for (; ancestor; ancestor = ancestor->Parent() ? ancestor->Parent()->ToElement() : nullptr)
        if (matches(layer, rule, last - 1, ancestor)) return true;
    return false;
}

// Hits are elements whose style was remembered; misses, those matched against the rules,
// with "cascade unremembered" counting the misses whose result depends on where the element is.
static CacheStats::Counter memoStats("cascade"), contextStats("cascade unremembered");
// The memo of computed styles, one for every sheet: an element's declarations by its sheet's
// identity (Data::Identity) and its key (its name, id, classes, style attribute, and role),
// for elements no rule with a combinator could match, whose context then does not matter. Its
// entries are written one after another into one block of MEMO_BYTES, found through a table
// of slots at its start, and the whole is emptied to begin again when an entry would not fit,
// or the table fills; a hit is copied into the work's styles. Each sheet had a memo of its own,
// a hash map of strings and declaration maps, allocated an entry at a time: 5 KB of the kept
// pool's 16 when the cascade ran out in Turn on the Heat. Without PSRAM it is a cost the
// opening of a book bears at its lowest; the block gives way as memory runs short between
// lookups (SharedMemo::release), and is made again by the next entry.
static const size_t MEMO_BYTES = BOARD_PSRAM ? 256 * 1024 : 2 * 1024;
static const uint32_t MEMO_SLOTS = BOARD_PSRAM ? 4096 : 32;   // a power of two
// The longest key memoized, without PSRAM.
static const size_t MEMO_KEY_MOST = 256;

namespace {
// An entry: its hash and sheet, its key's length and its declarations' count, the key, then
// each declaration as its name's length (a byte), its value's length (two), name, and value.
struct SharedMemo {
    uint8_t *block = nullptr;   // its slots (offset + 1, or 0), then its entries
    size_t used = 0;            // bytes of entries
    uint32_t count = 0;
    uint32_t *slots() { return reinterpret_cast<uint32_t *>(block); }
    uint8_t *entries() { return block + MEMO_SLOTS * sizeof(uint32_t); }
    static constexpr size_t ROOM = MEMO_BYTES - MEMO_SLOTS * sizeof(uint32_t);
    static constexpr size_t HEADER = 12;

    static uint32_t hashOf(uint32_t sheet, const std::string &key)
    {
        uint32_t h = 2166136261u ^ sheet * 2654435761u;
        for (unsigned char c : key) h = (h ^ c) * 16777619u;
        return h;
    }
    void clear()
    {
        used = count = 0;
        if (block) memset(block, 0, MEMO_SLOTS * sizeof(uint32_t));
    }
    // The entry for sheet and key, or null.
    const uint8_t *find(uint32_t sheet, const std::string &key)
    {
        if (!block) return nullptr;
        uint32_t h = hashOf(sheet, key);
        for (uint32_t i = h & (MEMO_SLOTS - 1), n = 0; n < MEMO_SLOTS; n++, i = (i + 1) & (MEMO_SLOTS - 1)) {
            uint32_t at = slots()[i];
            if (!at) return nullptr;
            const uint8_t *e = entries() + at - 1;
            uint32_t eh, es;
            uint16_t length;
            memcpy(&eh, e, 4);
            memcpy(&es, e + 4, 4);
            memcpy(&length, e + 8, 2);
            if (eh == h && es == sheet && length == key.size() && memcmp(e + HEADER, key.data(), length) == 0) return e;
        }
        return nullptr;
    }
    // The entry's declarations into styles.
    static void read(const uint8_t *e, StyleMap &styles)
    {
        uint16_t length, count;
        memcpy(&length, e + 8, 2);
        memcpy(&count, e + 10, 2);
        const uint8_t *p = e + HEADER + length;
        styles.clear();
        for (uint16_t k = 0; k < count; k++) {
            uint8_t name = p[0];
            uint16_t value;
            memcpy(&value, p + 1, 2);
            p += 3;
            styles[std::string_view(reinterpret_cast<const char *>(p), name)].assign(reinterpret_cast<const char *>(p) + name, value);
            p += name + value;
        }
    }
    // Kept for sheet and key, if it fits; a memo that cannot take it changes nothing.
    void put(uint32_t sheet, const std::string &key, const StyleMap &styles)
    {
        size_t size = HEADER + key.size();
        for (const auto &[name, value] : styles) {
            if (name.size() > 255 || value.size() > 65535) return;
            size += 3 + name.size() + value.size();
        }
        if (size > ROOM || key.size() > 65535 || styles.size() > 65535) return;
        if (used + size > ROOM || count >= MEMO_SLOTS * 3 / 4) {
            if (count) memoStats.evicted(count);
            clear();
        }
        if (!block) {
            block = static_cast<uint8_t *>(memoryCacheAllocate(MEMO_BYTES));
            if (!block) return;
            clear();
        }
        uint8_t *e = entries() + used;
        uint32_t h = hashOf(sheet, key);
        uint16_t length = (uint16_t)key.size(), n = (uint16_t)styles.size();
        memcpy(e, &h, 4);
        memcpy(e + 4, &sheet, 4);
        memcpy(e + 8, &length, 2);
        memcpy(e + 10, &n, 2);
        memcpy(e + HEADER, key.data(), length);
        uint8_t *p = e + HEADER + length;
        for (const auto &[name, value] : styles) {
            uint16_t v = (uint16_t)value.size();
            p[0] = (uint8_t)name.size();
            memcpy(p + 1, &v, 2);
            memcpy(p + 3, name.data(), name.size());
            memcpy(p + 3 + name.size(), value.data(), v);
            p += 3 + name.size() + v;
        }
        uint32_t i = h & (MEMO_SLOTS - 1);
        while (slots()[i]) i = (i + 1) & (MEMO_SLOTS - 1);
        slots()[i] = (uint32_t)used + 1;
        used += size;
        count++;
        memoStats.holds(used, count);
    }
    void free()
    {
        if (block) memoryFree(block);
        block = nullptr;
        used = count = 0;
    }
};
SharedMemo sharedMemo;
} // namespace

static void freeSharedMemo()
{
    sharedMemo.free();
}

// As memory runs short, between lookups: the memo's block given up, made again by its next
// entry.
bool StyleSheet::releaseMemo()
{
    if (cascading.held() || !sharedMemo.block) return false;
    sharedMemo.free();
    return true;
}

// A pointer rather than a static, as the probe's (CardSheet::probeLayer): made as a lookup
// first needs it, which could run short, whose handler must not wait on a static's guard.
StyleSheet::Work &StyleSheet::sharedWork()
{
    static Work *work = nullptr;
    if (!work) {
        Memory::onShortage(releaseMemo);
        Memory::Region::Use region(Memory::lasting);
        std::unique_ptr<Work> made(new Work);
        made->styles.reserve(Work::ENTRIES);
        made->firstLetter.reserve(Work::ENTRIES);
        made->ranks.reserve(Work::ENTRIES);
        made->memoKey.reserve(64);
        made->key.reserve(64);
        work = made.release();
    }
    return *work;
}

const StyleMap &StyleSheet::computed(const xml::XMLElement &element) const
{
    Work &work = sharedWork();
    ProfileSpan span(PROFILE_STYLE);
    Memory::Hold::Guard busy(cascading);   // the card's rules read here stay while they are matched
    // The memo's entries, the rules read from the card, and the work buffers they are made
    // with are kept apart from the layout's blocks (Memory::kept).
    Memory::Region::Use region(Memory::kept);
    const char *id = element.Attribute("id");
    const char *classes = element.Attribute("class");
    const char *attribute = element.Attribute("style");
    const char *role = element.Attribute("role");
    // An element whose key is longer than MEMO_KEY_MOST (a style attribute of thousands of
    // declarations) is cascaded without the memo, which it would fill alone, its key a copy of
    // its attributes.
    size_t keyLength = strlen(element.Name());
    for (const char *part : {id, classes, attribute, role}) keyLength += 1 + (part ? strlen(part) : 0);
    bool memoize = BOARD_PSRAM || keyLength <= MEMO_KEY_MOST;
    std::string &memoKey = work.memoKey;
    if (memoize) {
        memoKey = element.Name();
        for (const char *part : {id, classes, attribute, role}) {
            memoKey += '\0';
            if (part) memoKey += part;
        }
        if (const uint8_t *hit = sharedMemo.find(data->identity.value, memoKey)) {
            memoStats.hit();
            SharedMemo::read(hit, work.styles);
            return work.styles;
        }
    }
    memoStats.miss();

    // The rules whose last compound could match: by id, by each class, by tag, and any. Each
    // layer's: the book's, and the defaults below them. Each that matches is folded into the
    // style as it is found (fold), by its rank, so none is kept.
    StyleMap &folding = work.styles;
    std::vector<uint64_t> &ranks = work.ranks;
    folding.clear();
    ranks.clear();
    // A figure by its ARIA role (Project Gutenberg's <div role="figure">, a picture and its
    // caption) is kept together as <figure> is, at the reader's origin, which the book's
    // rules override.
    if (role && strcasecmp(role, "figure") == 0) folding["break-inside"] = "avoid";
    // Whether the result depends on where the element is: a combinator, or a position among
    // siblings, in any rule of a key it has (matching or not), as the memo must know.
    bool contextual = false;
    auto take = [&](const Rule &rule, int orderBase) {
        fold(folding, ranks, *rule.declarations, rank(rule.priority, orderBase + rule.order));
    };
    auto gather = [&](const std::string &key) {
        uint32_t hash = keyHash(key.data(), key.size());
        for (const Data *layer = data.get(); layer; layer = layer->base.get()) {
            for (auto at = std::lower_bound(layer->index.begin(), layer->index.end(), std::make_pair(hash, 0u));
                 at != layer->index.end() && at->first == hash; ++at) {
                const Rule &rule = layer->rules[at->second];
                contextual |= rule.contextual;
                if (matches(*layer, rule, rule.compoundCount - 1, &element)) take(rule, 0);
            }
            for (const Data::Card &card : layer->cards) {
                CardSheet &sheet = *card.sheet;
                int base = card.orderBase;
                sheet.matching(sheet.head(hash), hash, false, element, contextual, [&](uint32_t at) {
                    int order, priority;
                    sheet.declarations(at, order, priority, [&](const std::string &property, const std::string &value) {
                        foldOne(folding, ranks, property, value, rank(priority, base + order));
                    });
                });
            }
        }
    };
    // Each key once: an element's class attribute may name a class twice. (A rule folded
    // twice ranks the same as itself, so it would change nothing; it is only the work.)
    auto lookup = [&](char prefix, const char *name, size_t length) {
        std::string &key = work.key;
        key.clear();
        if (prefix) key += prefix;
        key.append(name, length);
        gather(key);
    };
    lookup(0, "*", 1);
    {
        std::string &tag = work.key;
        tag = element.Name();
        for (char &c : tag) c = tolower((unsigned char)c);
        gather(tag);
    }
    if (id) lookup('#', id, strlen(id));
    if (classes) {
        for (const char *p = classes; *p;) {
            while (*p && isspace((unsigned char)*p)) p++;
            const char *start = p;
            while (*p && !isspace((unsigned char)*p)) p++;
            bool again = false;
            for (const char *q = classes; q < start && !again;) {
                while (q < start && isspace((unsigned char)*q)) q++;
                const char *other = q;
                while (q < start && !isspace((unsigned char)*q)) q++;
                again = q - other == p - start && memcmp(other, start, p - start) == 0;
            }
            if (p > start && !again) lookup('.', start, p - start);
        }
    }
    // The style attribute outranks the rules, other than !important ones.
    if (attribute)
        for (const auto &[property, value] : parse_declarations(attribute))
            if (value.find("!important") == std::string::npos) {
                size_t i = folding.slot(property);
                if (i >= ranks.size()) ranks.resize(i + 1, 0);
                if (attributeRank() >= ranks[i]) folding.at(i).second = value, ranks[i] = attributeRank();
            }

    bool contextFree = !contextual;
    if (!contextFree) contextStats.miss();
    if (memoize && contextFree) sharedMemo.put(data->identity.value, memoKey, folding);
    return folding;
}

void StyleSheet::foldOne(StyleMap &styles, std::vector<uint64_t> &ranks, std::string_view property,
                         const std::string &value, uint64_t rank)
{
    size_t i = styles.slot(property);
    if (i >= ranks.size()) ranks.resize(i + 1, 0);
    if (rank >= ranks[i]) {
        styles.at(i).second = value;
        ranks[i] = rank;
    }
}

void StyleSheet::fold(StyleMap &styles, std::vector<uint64_t> &ranks, const StyleMap &declarations, uint64_t rank)
{
    for (const auto &[property, value] : declarations) foldOne(styles, ranks, property, value, rank);
}

const StyleMap &StyleSheet::firstLetter(const xml::XMLElement &element) const
{
    Memory::Hold::Guard busy(cascading);   // as computed's
    Work &work = sharedWork();
    Memory::Region::Use region(Memory::kept);
    StyleMap &styles = work.firstLetter;
    std::vector<uint64_t> &ranks = work.ranks;
    styles.clear();
    ranks.clear();
    // Folded as computed's are.
    for (const Data *layer = data.get(); layer; layer = layer->base.get()) {
        for (int index : layer->firstLetterRules) {
            const Rule &rule = layer->rules[index];
            if (matches(*layer, rule, rule.compoundCount - 1, &element))
                fold(styles, ranks, *rule.declarations, rank(rule.priority, rule.order));
        }
        for (const Data::Card &card : layer->cards) {
            CardSheet &sheet = *card.sheet;
            bool contextual = false;
            int base = card.orderBase;
            sheet.matching(sheet.firstLetterHead, 0, true, element, contextual, [&](uint32_t at) {
                int order, priority;
                sheet.declarations(at, order, priority, [&](const std::string &property, const std::string &value) {
                    foldOne(styles, ranks, property, value, rank(priority, base + order));
                });
            });
        }
    }
    return styles;
}

// The reader's defaults: parsed into memory with PSRAM, else read from flash (below CardSheet
// and Compiler, which they need).
#if !BOARD_PSRAM
#include "defaultSheet.h"
#endif

void StyleSheet::makeDefaults()
{
#if BOARD_PSRAM
    parse(USER_AGENT_CSS, ORIGIN_READER, "");
#else
    // Without PSRAM, read from flash as a sheet on the card is read, a rule at a time as the
    // cascade asks, the rules read kept within the card sheets' budget: parsed into memory,
    // the defaults held 9 KB of what lasts for as long as the firmware ran.
    auto card = std::make_shared<CardSheet>();
    if (card->openImage("builtin:defaults", DEFAULT_SHEET, sizeof DEFAULT_SHEET, card->faces)) {
        Data &sheet = writable();
        sheet.cards.push_back({card, 0});
        sheet.ordered += card->rules;
    } else {
        ESP_LOGE("css", "the built-in defaults could not be read; parsed instead");
        parse(USER_AGENT_CSS, ORIGIN_READER, "");
    }
#endif
    writable().defaults = true;
}

bool StyleSheet::compileDefaults(const std::string &path)
{
    auto compiler = std::make_unique<Compiler>();
    if (!compiler->begin(path)) return false;
    StyleSheet sheet{Bare()};
    sheet.compiling = compiler.release();
    sheet.parse(USER_AGENT_CSS, ORIGIN_READER, "");
    std::unique_ptr<Compiler> done(sheet.compiling);
    sheet.compiling = nullptr;
    return done->finish();
}

bool StyleSheet::defaultsCurrent()
{
#if BOARD_PSRAM
    return true;
#else
    const char *path = "/sdcard/book_data/defaults-check.css";
    if (!compileDefaults(path)) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    bool same = true;
    size_t at = 0;
    for (int c; same && (c = fgetc(f)) != EOF; at++) same = at < sizeof DEFAULT_SHEET && DEFAULT_SHEET[at] == (uint8_t)c;
    fclose(f);
    remove(path);
    return same && at == sizeof DEFAULT_SHEET;
#endif
}

