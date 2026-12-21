#include "profile.h"
#include "cacheStats.h"
#include "miniCSS.h"
#include "board.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include <cstdint>
#include "xmlTree.h"
#include "split.h"
#include <algorithm>
#include <strings.h>
#include <string.h>

// The properties books' sheets and the reader's give most, and those the layout reads, sorted,
// kept in flash; a name not among them is kept once, in others.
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
    // Others are kept once, for as long as the firmware runs; a book names only a few.
    static std::vector<std::unique_ptr<char[]>> others;
    for (const auto &other : others)
        if (name == other.get()) return other.get();
    std::unique_ptr<char[]> copy(new char[name.size() + 1]);
    memcpy(copy.get(), name.data(), name.size());
    copy[name.size()] = 0;
    others.push_back(std::move(copy));
    return others.back().get();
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
static size_t blockEnd(const std::string &css, size_t open)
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

StyleMap parse_declarations(const std::string &block)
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
        layer->baseRules = data->rules.size();
        data = layer;
    } else if (data.use_count() > 1) data = std::make_shared<Data>(*data);
    Data &sheet = const_cast<Data &>(*data);
    sheet.memo.clear();
    sheet.memoBytes = 0;
    return sheet;
}

StyleSheet::StyleSheet(Defaults)
{
    parse(USER_AGENT_CSS, ORIGIN_READER, "");
    writable().defaults = true;
}

// A sheet starts as the reader's defaults, which every chapter of every book shares, so they
// are parsed once and copied.
StyleSheet::StyleSheet()
{
    static const StyleSheet defaults{Defaults()};
    *this = defaults;
}

void StyleSheet::prepareDefaults()
{
    StyleSheet sheet;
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
    writable().fontFaces.push_back(face);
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

void StyleSheet::parseStream(const std::function<size_t(char *, size_t)> &read, const std::string &base)
{
    // A piece ends where a block closes at the sheet's top level, outside comments and
    // quoted strings, once it holds a kilobyte or more.
    parseStartFree = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    auto unset = [this] { parseStartFree = 0; };
    struct Unset { decltype(unset) f; ~Unset() { f(); } } unsetAtEnd{unset};
    std::string piece;
    char buffer[512];
    int depth = 0;
    bool comment = false;
    char quote = 0, previous = 0;
    for (size_t n; (n = read(buffer, sizeof buffer)) > 0;) {
        for (size_t i = 0; i < n; i++) {
            char c = buffer[i];
            piece += c;
            if (comment) {
                if (previous == '*' && c == '/') {
                    comment = false;
                    c = 0;   // not the start of another comment
                }
            } else if (quote) {
                if (c == quote && previous != '\\') quote = 0;
                else if (c == '\\' && previous == '\\') c = 0;   // an escaped backslash escapes nothing after it
            } else if (previous == '/' && c == '*') {
                comment = true;
                c = 0;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '{') {
                depth++;
            } else if (c == '}' && depth > 0 && --depth == 0 && piece.size() >= 1024) {
                parse(piece, ORIGIN_BOOK, base);
                piece.clear();
            }
            previous = c;
        }
    }
    if (!piece.empty()) parse(piece, ORIGIN_BOOK, base);
}

void StyleSheet::parse(const std::string &rawCss, int origin, const std::string &base)
{
    std::string css = withoutComments(rawCss);
    size_t pos = 0;
    while (pos < css.size()) {
        size_t open = css.find('{', pos);
        size_t semicolon = css.find(';', pos);
        if (open == std::string::npos) break;
        std::string prelude = trim(css.substr(pos, open - pos));
        if (!prelude.empty() && prelude[0] == '@' && semicolon < open) {
            pos = semicolon + 1; // @import, @charset, @namespace
            continue;
        }
        size_t close = blockEnd(css, open);
        if (close == std::string::npos) break;
        std::string body = css.substr(open + 1, close - open - 1);
        if (!prelude.empty() && prelude[0] == '@') {
            // A screen's @media rules apply. Kindle, print, and other at-rules do not.
            std::string query = lower(prelude);
            if (query.compare(0, 6, "@media") == 0 && query.find("amzn") == std::string::npos &&
                query.find("print") == std::string::npos && query.find("kindle") == std::string::npos)
                parse(body, origin, base);
            else if (query.compare(0, 10, "@font-face") == 0)
                addFontFace(parse_declarations(body), base);
        } else {
            addRule(prelude, withSheetUrls(parse_declarations(body), base), origin);
        }
        pos = close + 1;
    }
}

// Without PSRAM, a book's sheet's rules stop once they hold this many bytes of the heap, and
// the rest of it is left out: a long sheet of a publisher's (Penguin Random House's standard
// sheet, 11 KB of text) held more than the whole heap. TEMPORARY, until rules are kept on the
// card.
static const size_t RULE_BUDGET = 4 * 1024;

uint32_t StyleSheet::NamePool::add(const std::string &text)
{
    std::string name = text.size() < 1000 ? text : text.substr(0, 1000);
    uint32_t need = (uint32_t)name.size() + 1;
    if (blocks.empty() || used == UINT32_MAX || used + need > sizes.back()) {
        uint32_t size = std::max<uint32_t>(1024, need);
        blocks.push_back(std::shared_ptr<char[]>(new char[size]));
        sizes.push_back(size);
        used = 0;
    }
    uint32_t place = (uint32_t)((blocks.size() - 1) << 16) | used;
    memcpy(blocks.back().get() + used, name.c_str(), need);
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

void StyleSheet::addRule(const std::string &selectors, const StyleMap &declarations, int origin)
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

    // Each selector of the list, between commas, as forEachField takes them (split.h).
    std::string text;
    for (size_t from = 0; from < selectors.size();) {
        size_t comma = selectors.find(',', from);
        if (comma == std::string::npos) comma = selectors.size();
        text = trim(selectors.substr(from, comma - from));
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
                if (name.empty()) valid = false;
                else if (part[mark] == '.') compound.classes.push_back(name);
                else compound.id = name;
                mark = next;
            }
            selector.push_back(compound);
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
        Data *kept = nullptr;   // the sheet its compounds are kept in, once
        uint32_t first = 0;
        for (int pass = 0; pass < 2; pass++) {
            if (!shared[pass]) continue;
            if (!BOARD_PSRAM && parseStartFree && parseStartFree > heap_caps_get_free_size(MALLOC_CAP_8BIT) + RULE_BUDGET) {
                Data &held = writable();
                if (!held.full) ESP_LOGW("css", "a style sheet's rules past %u bytes are left out", (unsigned)RULE_BUDGET);
                held.full = true;
                return;
            }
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
            rule.order = sheet.baseRules + sheet.rules.size();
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
// The most the memo holds, emptied to begin again when an entry would pass it, and at most
// 512 entries. Without PSRAM it is a cost the opening of a book bears at its lowest: in the
// X3's simulator, Programming Rust's memo held 53 KB, its keys an element's id among them.
static const size_t MEMO_BUDGET = BOARD_PSRAM ? SIZE_MAX : 16 * 1024;
// An entry's own share: its node, key, and computed styles' vector.
static const size_t MEMO_ENTRY = 64;

const StyleMap &StyleSheet::computed(const xml::XMLElement &element) const
{
    ProfileSpan span(PROFILE_STYLE);
    const char *id = element.Attribute("id");
    const char *classes = element.Attribute("class");
    const char *attribute = element.Attribute("style");
    const char *role = element.Attribute("role");
    std::string &memoKey = work.memoKey;
    memoKey = element.Name();
    for (const char *part : {id, classes, attribute, role}) {
        memoKey += '\0';
        if (part) memoKey += part;
    }
    auto memoized = data->memo.find(memoKey);
    if (memoized != data->memo.end() && memoized->second.contextFree) {
        memoStats.hit();
        return memoized->second.styles;
    }
    memoStats.miss();

    // Find the rules whose last compound could match: by id, by each class, by tag, and any.
    // Each layer's: the book's, and the defaults below them.
    std::vector<Found> &candidates = work.candidates;
    candidates.clear();
    auto gather = [&](const std::string &key) {
        uint32_t hash = keyHash(key.data(), key.size());
        for (const Data *layer = data.get(); layer; layer = layer->base.get())
            for (auto at = std::lower_bound(layer->index.begin(), layer->index.end(), std::make_pair(hash, 0u));
                 at != layer->index.end() && at->first == hash; ++at)
                candidates.push_back({layer, &layer->rules[at->second]});
    };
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
            if (p > start) lookup('.', start, p - start);
        }
    }
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());

    std::vector<const Rule *> &matching = work.matching;
    matching.clear();
    for (const Found &candidate : candidates)
        if (matches(*candidate.layer, *candidate.rule, candidate.rule->compoundCount - 1, &element)) matching.push_back(candidate.rule);
    // Rules' orders differ, so this orders them fully, as a stable sort would.
    std::sort(matching.begin(), matching.end(), [](const Rule *a, const Rule *b) {
        return a->priority != b->priority ? a->priority < b->priority : a->order < b->order;
    });

    bool contextFree = true;
    for (const Found &candidate : candidates)
    {
        // A combinator, or a position among siblings, makes the match depend on where the
        // element is.
        if (candidate.rule->contextual) contextFree = false;
    }
    if (!contextFree) contextStats.miss();
    if (memoized == data->memo.end()) {
        if (data->memo.size() >= 512 || data->memoBytes >= MEMO_BUDGET) {
            memoStats.evicted(data->memo.size());
            data->memo.clear();
            data->memoBytes = 0;
        }
        data->memo[memoKey].contextFree = contextFree;
        data->memoBytes += MEMO_ENTRY + memoKey.size();
    }
    StyleMap &styles = contextFree ? data->memo[memoKey].styles : work.styles;
    styles.clear();
    // A figure by its ARIA role (Project Gutenberg's <div role="figure">, a picture and its
    // caption) is kept together as <figure> is, at the reader's origin, which the book's
    // rules override.
    if (role && strcasecmp(role, "figure") == 0) styles["break-inside"] = "avoid";
    for (const Rule *rule : matching)
        for (const auto &[property, value] : *rule->declarations) styles[property] = value;
    // The style attribute outranks the rules, other than !important ones.
    if (attribute) {
        for (const auto &[property, value] : parse_declarations(attribute))
            if (value.find("!important") == std::string::npos) styles[property] = value;
        for (const Rule *rule : matching)
            if (rule->priority >= 3 * 1000000)
                for (const auto &[property, value] : *rule->declarations) styles[property] = value;
    }
    if (contextFree) data->memoBytes += styles.bytes();
    memoStats.holds(data->memoBytes, data->memo.size());
    return styles;
}

const StyleMap &StyleSheet::firstLetter(const xml::XMLElement &element) const
{
    StyleMap &styles = work.firstLetter;
    styles.clear();
    std::vector<const Rule *> &matching = work.matching;
    matching.clear();
    for (const Data *layer = data.get(); layer; layer = layer->base.get())
        for (int index : layer->firstLetterRules)
            if (matches(*layer, layer->rules[index], layer->rules[index].compoundCount - 1, &element))
                matching.push_back(&layer->rules[index]);
    if (matching.empty()) return styles;
    std::sort(matching.begin(), matching.end(), [](const Rule *a, const Rule *b) {
        return a->priority != b->priority ? a->priority < b->priority : a->order < b->order;
    });
    for (const Rule *rule : matching)
        for (const auto &[property, value] : *rule->declarations) styles[property] = value;
    return styles;
}
