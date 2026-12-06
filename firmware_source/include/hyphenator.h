#pragma once
#include <stdint.h>
#include <string>
#include <vector>

// Hyphenation by Liang's patterns, as TeX hyphenates, from TeX's hyph-utf8 converted to one
// .hyph file a language (font-collections' tools/hyphenation.py): its minimum lengths, its
// patterns, and its exception words. US and British English are built in; the other languages
// are read from the card's hyphenation folder, whose index.txt maps the language tags books
// give to files ("de de-1996"). A copy on the card takes the place of a built-in one.
class Hyphenator {
public:
    // A number standing for a language tag ("en-US", "de"), for a Style to carry; -1 for none.
    static int languageId(const std::string &tag);
    // The hyphenator for a language, loaded when first asked for, or nullptr if there are no
    // patterns for it.
    static const Hyphenator *forLanguage(int id);
    // Release the languages loaded so far, as a new book is opened.
    static void forget();

    // Where a word may break: for a word of n letters (lowercase code points), sets breaks[p]
    // for each p from 1 to n-1 at which a hyphen may come before letter p.
    void breaks(const int *word, int n, std::vector<bool> &breaks) const;

    int left = 2;   // the fewest letters a break may leave before it
    int right = 3;  // and after it

private:
    struct Source;
    bool parse(Source &source);
    // The packed digits of the pattern with these letters, or nullptr.
    const uint8_t *find(const char *key, size_t length) const;
    // The patterns, sorted by their letters' bytes as the file lists them: each a length byte,
    // its letters (UTF-8), and a digit a nibble for each gap, low nibble first. Every 16th
    // pattern's offset is kept, and a search finds its block, then reads along it.
    std::string table;
    std::vector<uint32_t> blocks;
    size_t count = 0;
    std::vector<std::string> exceptions; // each word as its letters, a 0, then 1 where it breaks
    int longest = 0;                     // the most letters in a pattern
};

// Whether a code point is a letter, for finding the word to hyphenate; and its lowercase,
// for the Latin, Greek, and Cyrillic letters patterns are written in.
bool hyphenLetter(int c);
int hyphenLower(int c);
