#pragma once

#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xml { class XMLElement; }

// A StyleMap holds a declaration block's properties, with shorthands expanded into the
// properties they set: a short array of each property and its value, in the order they were
// first set. A property's name is interned (cssProperty), so the many declarations of a book's
// style sheet share one copy of each, the common ones in a constant table in flash; as a hash
// map of strings, each declaration cost a node and its name besides, and a book's sheet came
// to tens of KB.
std::string_view cssProperty(std::string_view name);
class StyleMap {
public:
    using Entry = std::pair<std::string_view, std::string>;
    using iterator = std::vector<Entry>::iterator;
    using const_iterator = std::vector<Entry>::const_iterator;
    std::string &operator[](std::string_view property)
    {
        for (Entry &entry : entries)
            if (entry.first == property) return entry.second;
        entries.emplace_back(cssProperty(property), std::string());
        return entries.back().second;
    }
    iterator find(std::string_view property)
    {
        for (auto it = entries.begin(); it != entries.end(); ++it)
            if (it->first == property) return it;
        return entries.end();
    }
    const_iterator find(std::string_view property) const
    {
        for (auto it = entries.begin(); it != entries.end(); ++it)
            if (it->first == property) return it;
        return entries.end();
    }
    iterator begin() { return entries.begin(); }
    iterator end() { return entries.end(); }
    const_iterator begin() const { return entries.begin(); }
    const_iterator end() const { return entries.end(); }
    bool empty() const { return entries.empty(); }
    size_t size() const { return entries.size(); }
    void clear() { entries.clear(); }
    void shrink() { entries.shrink_to_fit(); }

private:
    std::vector<Entry> entries;
};

std::string trim(const std::string& str);
// This parses the declarations of a block or a style attribute.
StyleMap parse_declarations(const std::string &block);

// A book's style sheets, plus the reader's own defaults for HTML elements. Selectors may
// be element names, classes, and ids (*, p, p.note, .a.b, #id), joined by descendant,
// child, and sibling combinators, in comma-separated lists, and ::first-letter after them.
// Selectors with pseudo-classes, other pseudo-elements, or attribute tests are ignored. @media blocks for screens and @font-face rules are read,
// and other at-rules are skipped.
class StyleSheet {
public:
    StyleSheet();
    // Parse the reader's defaults, kept as long as the firmware runs and copied into every
    // sheet, now: at startup, so they lie at the heap's bottom rather than wherever the heap
    // had room when the first book was laid out.
    static void prepareDefaults();
    // Read css, whose @font-face URLs are relative to the file at base.
    void parse(const std::string &css, const std::string &base = "");
    // A book's sheet read as it streams in, read filling a buffer and returning how much it
    // filled (0 at the end): in pieces that each end where a rule closes, so the sheet is
    // never held whole, nor copied without its comments.
    void parseStream(const std::function<size_t(char *, size_t)> &read, const std::string &base = "");
private:
    size_t parseStartFree = 0;   // the heap's free bytes as a streamed sheet's parse began
public:
    // A FontFace is a font the book supplies (@font-face). It records the family as CSS
    // names it, lowercased, the face's style, and its file, a URL relative to base. Its
    // weight is a range, for a variable font, or one weight (low and high the same).
    struct FontFace {
        std::string family, url, base;
        int weightLow = 400, weightHigh = 400;
        bool italic = false;
    };
    const std::vector<FontFace> &fontFaces() const { return data->fontFaces; }
    // This returns the declarations applying to an element, resolved in cascade order: the
    // reader's defaults, then the book's rules by specificity and order, then the element's
    // style attribute, with !important declarations last.
    // The result lasts until the next call.
    const StyleMap &computed(const xml::XMLElement &element) const;
    // The declarations of the ::first-letter rules matching an element, or nothing.
    const StyleMap &firstLetter(const xml::XMLElement &element) const;

private:
    // The reader's defaults, parsed once; every other sheet starts as a copy of them.
    struct Defaults {};
    explicit StyleSheet(Defaults);
    struct Compound {
        std::string tag;                  // empty for any element
        std::string id;
        std::vector<std::string> classes;
        char combinator = ' ';            // how the compound before it relates: ' ', '>', '+', or '~'
        bool firstChild = false;          // :first-child (and :only-child)
        bool lastChild = false;           // :last-child (and :only-child)
    };
    struct Rule {
        std::vector<Compound> selector;
        // Shared by the rules of one selector list ("h1, h2, h3 { ... }"), each a rule of its own.
        std::shared_ptr<const StyleMap> declarations;
        int priority;                     // origin and importance, then specificity
        int order;
        bool firstLetter = false;         // it styles the element's first letter (::first-letter)
    };
    void parse(const std::string &css, int origin, const std::string &base);
    void addFontFace(const StyleMap &declarations, const std::string &base);
    void addRule(const std::string &selectors, const StyleMap &declarations, int origin);
    static bool matches(const std::vector<Compound> &selector, int last, const xml::XMLElement *element);
    // A sheet's rules are shared by its copies (each chapter starts from the reader's defaults
    // or a sheet kept from an earlier chapter) until one of them parses more.
    struct Data {
        // The reader's defaults, a layer below a book's rules that every sheet shares rather
        // than copies (writable); and how many rules it holds, which a book's rules' orders
        // follow.
        std::shared_ptr<const Data> base;
        size_t baseRules = 0;
        bool defaults = false;   // this is the reader's defaults
        bool full = false;   // its rules reached their budget (StyleSheet::addRule)
        std::vector<FontFace> fontFaces;
        std::deque<Rule> rules;   // in blocks of a few, not one that doubles as it grows
        std::unordered_map<std::string, std::vector<int>> index; // rules by their last compound's key
        std::vector<int> firstLetterRules;
        // Computed declarations by an element's name, id, classes, and style attribute, for
        // elements no rule with a combinator could match, whose context then does not matter.
        // An entry with contextFree false marks elements whose rules must be matched each time.
        struct Computed {
            bool contextFree;
            StyleMap styles;
        };
        mutable std::unordered_map<std::string, Computed> memo;
    };
    std::shared_ptr<const Data> data;
    Data &writable();
    // computed's working buffers, kept so it rarely allocates. Copies of a sheet start without
    // them, since they hold nothing between calls.
    struct Work {
        StyleMap styles; // the result for an element not memoized
        StyleMap firstLetter;
        std::string memoKey, key;
        std::vector<const Rule *> candidates;
        std::vector<const Rule *> matching;
        Work() = default;
        Work(const Work &) {}
        Work &operator=(const Work &) { return *this; }
    };
    mutable Work work;
};
