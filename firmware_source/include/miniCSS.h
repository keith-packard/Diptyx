#pragma once

#include <string>
#include <unordered_map>
#include <vector>

namespace tinyxml2 { class XMLElement; }

// A StyleMap holds a declaration block's properties, with shorthands expanded into the
// properties they set.
using StyleMap = std::unordered_map<std::string, std::string>;

std::string trim(const std::string& str);
// This parses the declarations of a block or a style attribute.
StyleMap parse_declarations(const std::string &block);

// A book's style sheets, plus the reader's own defaults for HTML elements. Selectors may
// be element names, classes, and ids (*, p, p.note, .a.b, #id), joined by descendant,
// child, and sibling combinators, in comma-separated lists. Selectors with pseudo-classes
// or attribute tests are ignored. @media blocks for screens and @font-face rules are read,
// and other at-rules are skipped.
class StyleSheet {
public:
    StyleSheet();
    // Read css, whose @font-face URLs are relative to the file at base.
    void parse(const std::string &css, const std::string &base = "");
    // A FontFace is a font the book supplies (@font-face). It records the family as CSS
    // names it, lowercased, the face's style, and its file, a URL relative to base.
    struct FontFace {
        std::string family, url, base;
        bool bold = false, italic = false;
    };
    std::vector<FontFace> fontFaces;
    // This returns the declarations applying to an element, resolved in cascade order: the
    // reader's defaults, then the book's rules by specificity and order, then the element's
    // style attribute, with !important declarations last.
    StyleMap computed(const tinyxml2::XMLElement &element) const;

private:
    struct Compound {
        std::string tag;                  // empty for any element
        std::string id;
        std::vector<std::string> classes;
        char combinator = ' ';            // how the compound before it relates: ' ', '>', '+', or '~'
    };
    struct Rule {
        std::vector<Compound> selector;
        StyleMap declarations;
        int priority;                     // origin and importance, then specificity
        int order;
    };
    void parse(const std::string &css, int origin, const std::string &base);
    void addFontFace(const StyleMap &declarations, const std::string &base);
    void addRule(const std::string &selectors, const StyleMap &declarations, int origin);
    static bool matches(const std::vector<Compound> &selector, int last, const tinyxml2::XMLElement *element);
    std::vector<Rule> rules;
    std::unordered_map<std::string, std::vector<int>> index; // rules by their last compound's key
};
