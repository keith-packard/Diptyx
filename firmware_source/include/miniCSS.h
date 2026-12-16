#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace xml { class XMLElement; }

// A StyleMap holds a declaration block's properties, with shorthands expanded into the
// properties they set.
using StyleMap = std::unordered_map<std::string, std::string>;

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
        StyleMap declarations;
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
        std::vector<FontFace> fontFaces;
        std::vector<Rule> rules;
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
        std::vector<int> candidates;
        std::vector<const Rule *> matching;
        Work() = default;
        Work(const Work &) {}
        Work &operator=(const Work &) { return *this; }
    };
    mutable Work work;
};
