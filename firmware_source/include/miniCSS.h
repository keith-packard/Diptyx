#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xml { class XMLElement; }

// A sequence kept in chunks of N, as a deque keeps it, so it never asks for one block that
// doubles as it grows; but which, unlike libstdc++'s deque (a 512-byte node and its map made
// with it), takes nothing until its first element: a style sheet's layer of rules, empty or
// nearly, cost 1.5 KB for its four.
template <typename T, size_t N = 16>
class Chunks {
public:
    Chunks() = default;
    Chunks(const Chunks &other) { *this = other; }
    Chunks(Chunks &&other) noexcept : chunks(std::move(other.chunks)), count(other.count) { other.count = 0; }
    Chunks &operator=(const Chunks &other)
    {
        if (this == &other) return *this;
        clear();
        for (size_t i = 0; i < other.count; i++) push_back(other[i]);
        return *this;
    }
    Chunks &operator=(Chunks &&other) noexcept
    {
        chunks = std::move(other.chunks);
        count = other.count;
        other.count = 0;
        return *this;
    }
    size_t size() const { return count; }
    bool empty() const { return count == 0; }
    T &operator[](size_t i) { return (*chunks[i / N])[i % N]; }
    const T &operator[](size_t i) const { return (*chunks[i / N])[i % N]; }
    T &back() { return (*this)[count - 1]; }
    const T &back() const { return (*this)[count - 1]; }
    void push_back(const T &v)
    {
        if (count == chunks.size() * N) chunks.push_back(std::make_unique<std::array<T, N>>());
        (*this)[count++] = v;
    }
    void push_back(T &&v)
    {
        if (count == chunks.size() * N) chunks.push_back(std::make_unique<std::array<T, N>>());
        (*this)[count++] = std::move(v);
    }
    void pop_back()
    {
        (*this)[--count] = T();
        if (count % N == 0) chunks.pop_back();
    }
    void clear()
    {
        chunks.clear();
        count = 0;
    }
    // Emptied to be filled again, its chunks kept (the probe's, read anew for every rule).
    void reuse() { count = 0; }
    template <typename Self, typename V>
    struct Iterator {
        Self *of;
        size_t i;
        V &operator*() const { return (*of)[i]; }
        V *operator->() const { return &(*of)[i]; }
        Iterator &operator++()
        {
            ++i;
            return *this;
        }
        bool operator==(const Iterator &o) const { return i == o.i; }
        bool operator!=(const Iterator &o) const { return i != o.i; }
    };
    using iterator = Iterator<Chunks, T>;
    using const_iterator = Iterator<const Chunks, const T>;
    iterator begin() { return {this, 0}; }
    iterator end() { return {this, count}; }
    const_iterator begin() const { return {this, 0}; }
    const_iterator end() const { return {this, count}; }

private:
    std::vector<std::unique_ptr<std::array<T, N>>> chunks;
    size_t count = 0;
};

// A StyleMap holds a declaration block's properties, with shorthands expanded into the
// properties they set: a short array of each property and its value, in the order they were
// first set. A property's name is interned (cssProperty), so the many declarations of a book's
// style sheet share one copy of each, the common ones in a constant table in flash; as a hash
// map of strings, each declaration cost a node and its name besides, and a book's sheet came
// to tens of KB. A property the firmware does not read is named UNKNOWN_PROPERTY.
inline constexpr std::string_view UNKNOWN_PROPERTY = "-unknown";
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
        std::string_view name = cssProperty(property);
        // An unknown property's, the one entry all such share.
        if (name != property)
            for (Entry &entry : entries)
                if (entry.first == name) return entry.second;
        entries.emplace_back(name, std::string());
        return entries.back().second;
    }
    // The place of property's entry, made empty if it has none.
    size_t slot(std::string_view property)
    {
        for (size_t i = 0; i < entries.size(); i++)
            if (entries[i].first == property) return i;
        std::string_view name = cssProperty(property);
        if (name != property)
            for (size_t i = 0; i < entries.size(); i++)
                if (entries[i].first == name) return i;
        entries.emplace_back(name, std::string());
        return entries.size() - 1;
    }
    Entry &at(size_t i) { return entries[i]; }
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
    void reserve(size_t n) { entries.reserve(n); }
    void shrink() { entries.shrink_to_fit(); }
    // About what it holds of the heap: its array, and the values too long to keep inside
    // their strings.
    size_t bytes() const
    {
        size_t n = entries.capacity() * sizeof(Entry);
        for (const Entry &entry : entries)
            if (entry.second.capacity() > sizeof(std::string) - 1) n += entry.second.capacity() + 1;
        return n;
    }

private:
    std::vector<Entry> entries;
};

std::string trim(const std::string& str);
// This parses the declarations of a block or a style attribute, read where it is.
StyleMap parse_declarations(std::string_view block);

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
    // What the sheets keep between books let go, as a mode ends (Memory::enterMode): the
    // defaults' memo of computed styles (a chapter with no rules of its own looks up in the
    // defaults themselves), the card sheets' list, whose entries hold each sheet's block past
    // its last user, and the cascade's probe.
    static void endMode();
    // Compile the reader's defaults as a sheet for the card is compiled, at the reader's
    // origin, into the file at path (under /sdcard): src/defaultSheet.h is made from it at
    // build time (tools/default-sheet), so that without PSRAM the defaults are read from
    // flash rather than parsed into memory. Whether it was written.
    static bool compileDefaults(const std::string &path);
    // Whether the defaults built in (src/defaultSheet.h) are those compileDefaults makes now:
    // the simulator's check at startup that the header was made again after the defaults
    // changed.
    static bool defaultsCurrent();
    // Read css, whose @font-face URLs are relative to the file at base.
    void parse(const std::string &css, const std::string &base = "");
    // A book's sheet read as it streams in, read filling a buffer and returning how much it
    // filled (0 at the end): in pieces that each end where a rule closes, so the sheet is
    // never held whole, nor copied without its comments.
    // Given card, a name for the sheet (its bytes and base), and without PSRAM, its rules are
    // kept in a file on the card, compiled once (the first time any book's chapter links it)
    // and read as the cascade asks for them, so a sheet of any length costs a few KB of
    // memory (CardSheet); its @font-face rules are read into memory.
    void parseStream(const std::function<size_t(char *, size_t)> &read, const std::string &base = "",
                     const std::string &card = "");
private:
    struct CardSheet;
    struct Compiler;
    Compiler *compiling = nullptr;   // while a sheet is compiled for the card
    static std::vector<std::weak_ptr<CardSheet>> &cardSheets();
    static bool releaseProbe();
    bool attachCard(const std::string &path);
    // The sheet named card attached if it was compiled before (true), else its compiling
    // begun, if the card can take it; ended, the compiled sheet attached (finish) or dropped.
    bool cardBegin(const std::string &card);
    void cardEnd(bool finish);
public:
    struct FontFace;
private:
    void cardFace(const FontFace &face);
public:
    // A FontFace is a font the book supplies (@font-face). It records the family as CSS
    // names it, lowercased, the face's style, and its file, a URL relative to base. Its
    // weight is a range, for a variable font, or one weight (low and high the same).
    struct FontFace {
        std::string family, url, base;
        int weightLow = 400, weightHigh = 400;
        bool italic = false;
        bool operator==(const FontFace &o) const
        {
            return family == o.family && url == o.url && base == o.base && weightLow == o.weightLow &&
                   weightHigh == o.weightHigh && italic == o.italic;
        }
    };
    // A sheet's faces: a deque, so a few are an allocation (What If?'s 26, kept as one array,
    // asked for 2.7 KB in one piece that the X3 lacked), and at most FACES_MOST of them, the
    // same face twice kept once. Over 960 books the most a sheet has is 26 (16 families).
    using FontFaces = Chunks<FontFace, 4>;
    static constexpr size_t FACES_MOST = 64;
    // Adds face to faces unless it is there already or they are full; whether it did.
    static bool addFace(FontFaces &faces, FontFace &&face);
    // Its @font-face rules: those of the sheets on the card it links, in the order linked, then
    // its own.
    size_t fontFaceCount() const;
    const FontFace &fontFace(size_t i) const;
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
    // A sheet of nothing, not even the defaults (compileDefaults').
    struct Bare {};
    explicit StyleSheet(Bare) {}
    void makeDefaults();
    // The reader's defaults, parsed once, which every sheet starts as.
    static const StyleSheet &defaultSheet();
    // A sheet's names (tags, classes, ids), each kept once in blocks (from 128 bytes, growing to
    // a kilobyte, or as long as a name) and named by its place: a selector's compounds hold
    // places, not strings of their own, as a publisher's sheet of hundreds of rules held each
    // name in a string, and its classes in a vector, of every rule. A copy shares the blocks
    // written so far, and writes into new ones.
    struct NamePool {
        static constexpr uint32_t NONE = UINT32_MAX;
        std::vector<std::shared_ptr<char[]>> blocks;
        std::vector<uint32_t> sizes;
        uint32_t used = 0;   // of the last block
        NamePool() = default;
        NamePool(const NamePool &other) : blocks(other.blocks), sizes(other.sizes), used(UINT32_MAX) {}
        NamePool &operator=(const NamePool &other)
        {
            blocks = other.blocks;
            sizes = other.sizes;
            used = UINT32_MAX;
            return *this;
        }
        uint32_t add(std::string_view name);
        const char *at(uint32_t place) const { return blocks[place >> 16].get() + (place & 0xFFFF); }
        // Emptied for names anew, its first block kept (a pool no copy shares).
        // Emptied to be written again, keeping its last block, the largest: kept to the first, a
        // probe whose names passed it made new blocks for every rule it read.
        void reuse()
        {
            if (blocks.size() > 1) {
                blocks.erase(blocks.begin(), blocks.end() - 1);
                sizes.erase(sizes.begin(), sizes.end() - 1);
            }
            used = 0;
        }
    };
    // A compound of a selector: its tag, id, and classes as places in the sheet's names.
    struct Compound {
        uint32_t tag = NamePool::NONE;    // none for any element
        uint32_t id = NamePool::NONE;
        uint32_t classFirst = 0;          // its classes' places, in the sheet's classNames
        uint16_t classCount = 0;
        char combinator = ' ';            // how the compound before it relates: ' ', '>', '+', or '~'
        bool firstChild = false;          // :first-child (and :only-child)
        bool lastChild = false;           // :last-child (and :only-child)
    };
    struct Rule {
        uint32_t compoundFirst = 0;       // its selector's compounds, in the sheet's compounds
        uint16_t compoundCount = 0;
        bool contextual = false;          // a combinator, or a position among siblings
        bool firstLetter = false;         // it styles the element's first letter (::first-letter)
        // Shared by the rules of one selector list ("h1, h2, h3 { ... }"), each a rule of its own.
        std::shared_ptr<const StyleMap> declarations;
        int priority;                     // origin and importance, then specificity
        int order;
    };
    struct Data;
    // A rule found for an element, and the sheet's layer it is in, which holds its compounds;
    // and, for a rule read from a sheet on the card, where that sheet's rules begin in its
    // layer's order (a card's rules are numbered from 0).
    struct Found {
        const Data *layer;
        const Rule *rule;
        int orderBase = 0;
        int order() const { return orderBase + rule->order; }
        bool operator<(const Found &other) const { return rule < other.rule; }
        bool operator==(const Found &other) const { return rule == other.rule; }
    };
    void parse(const std::string &css, int origin, const std::string &base);
    // The same, of text without comments, read where it is.
    // What parseText leaves open at a piece's end: the @media blocks entered, and the depth
    // of a block being skipped.
    struct ParseState {
        uint32_t entered = 0;
        uint32_t skipping = 0;
    };
    void parseText(std::string_view css, int origin, const std::string &base);
    // How much of css was read: what follows waits for more (a prelude or rule cut short).
    size_t parseText(std::string_view css, int origin, const std::string &base, ParseState &state);
    void addFontFace(const StyleMap &declarations, const std::string &base);
    void addRule(std::string_view selectors, const StyleMap &declarations, int origin);
    static bool matches(const Data &layer, const Rule &rule, int last, const xml::XMLElement *element);
    // Fold a rule's declarations into styles, each taking its property's place where its rank
    // is at least the one there (ranks beside, by place): the cascade's result, the rules
    // taken in any order.
    static void fold(StyleMap &styles, std::vector<uint64_t> &ranks, const StyleMap &declarations, uint64_t rank);
    static void foldOne(StyleMap &styles, std::vector<uint64_t> &ranks, std::string_view property, const std::string &value,
                        uint64_t rank);
    // A rule's rank: its priority (origin, importance, and specificity), then its order; the
    // style attribute ranks just below the !important rules.
    static uint64_t rank(int priority, int order) { return (uint64_t)(2 * (int64_t)priority) << 32 | (uint32_t)order; }
    static uint64_t attributeRank() { return (uint64_t)(2 * (int64_t)3 * 1000000 - 1) << 32; }
    // A sheet's rules are shared by its copies (each chapter starts from the reader's defaults
    // or a sheet kept from an earlier chapter) until one of them parses more.
    struct Data {
        // The reader's defaults, a layer below a book's rules that every sheet shares rather
        // than copies (writable); and how many rules it holds, which a book's rules' orders
        // follow.
        std::shared_ptr<const Data> base;
        size_t baseRules = 0;
        // Rules numbered in this layer, its own and its sheets' on the card, which number
        // the next one (a rule's order is baseRules and this).
        uint32_t ordered = 0;
        // Its sheets kept on the card, each with where its rules begin in the order.
        struct Card {
            std::shared_ptr<CardSheet> sheet;
            int orderBase;
        };
        std::vector<Card> cards;
        bool defaults = false;   // this is the reader's defaults
        FontFaces fontFaces;
        Chunks<Rule> rules;   // in blocks of a few, not one that doubles as it grows
        Chunks<Compound> compounds;
        Chunks<uint32_t, 64> classNames;
        NamePool names;
        // Rules by a hash of their last compound's key (its id, first class, or tag): sorted
        // pairs of the hash and the rule's index. A hash that two keys share only adds
        // candidates, which matching then sets aside.
        std::vector<std::pair<uint32_t, uint32_t>> index;
        std::vector<int> firstLetterRules;
        // Computed declarations by an element's name, id, classes, and style attribute, for
        // elements no rule with a combinator could match, whose context then does not matter.
        // An entry with contextFree false marks elements whose rules must be matched each time.
        struct Computed {
            bool contextFree;
            StyleMap styles;
        };
        // The memo, listed with every sheet's so that as memory runs short each gives up its
        // entries but those in use (releaseMemos): the one a lookup is making, and the one
        // computed returned last, which its caller reads until it asks again. A copy of a
        // sheet starts with an empty memo.
        struct Memo {
            std::unordered_map<std::string, Computed> entries;
            size_t bytes = 0;                    // about what its entries hold (MEMO_BUDGET)
            const Computed *filling = nullptr;   // the entry a lookup is making
            const Computed *answer = nullptr;    // the entry computed returned last
            Memo *prev = nullptr, *next = nullptr;
            Memo();
            Memo(const Memo &);
            Memo &operator=(const Memo &);
            ~Memo();
            void clear();
            // Its entries but those in use given up; whether any were.
            bool release();
            // Every memo's, as memory runs short (Memory::onShortage).
            static bool releaseAll();
            static Memo *live;   // every memo, listed as it is made (no allocation)
        };
        mutable Memo memo;
    };
    std::shared_ptr<const Data> data;
    Data &writable();
    // The cascade's working buffers, one set for every sheet, as lookups come one at a time:
    // made, and their arrays reserved, once, in the lasting pool (sharedWork). One a sheet,
    // reserved at its first lookup in kept, was refused as kept filled, and tried again at every
    // lookup after (Children of Anguish and Anarchy: 2,866 chapters cut short).
    struct Work {
        StyleMap styles; // the result for an element not memoized
        StyleMap firstLetter;
        std::string memoKey, key;
        // Each entry's rank in the style being folded (StyleSheet::fold): the declaration of
        // the highest kept, so the matching rules are never gathered, however many there are.
        std::vector<uint64_t> ranks;
        // styles' and ranks' arrays are made for ENTRIES at once, rather than grown, where each
        // larger copy left a hole too small for the next.
        static constexpr size_t ENTRIES = 24;
    };
    static Work &sharedWork();
};
