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
#include "bidi.h"
#include "bidiTables.h"

#include <algorithm>

namespace Bidi {

// BD2: the deepest embedding level.
static const int MAX_DEPTH = 125;
// BD16: the deepest nesting of brackets paired.
static const size_t BRACKET_DEPTH = 63;

Class classOf(uint32_t c)
{
    if (c >= 0x110000) return L;
    return (Class)bidiClassBlocks[bidiClassIndex[c / BIDI_CLASS_BLOCK]][c % BIDI_CLASS_BLOCK];
}

uint32_t bracketPair(uint32_t c, bool &opening)
{
    size_t low = 0, high = sizeof bidiBrackets / sizeof bidiBrackets[0];
    while (low < high) {
        size_t middle = (low + high) / 2;
        if (bidiBrackets[middle].code < c) low = middle + 1;
        else high = middle;
    }
    if (low == sizeof bidiBrackets / sizeof bidiBrackets[0] || bidiBrackets[low].code != c) return 0;
    opening = bidiBrackets[low].opening;
    return bidiBrackets[low].pair;
}

// Brackets pair with their canonical equivalents (BD16): U+2329 and U+232A decompose to
// U+3008 and U+3009, the only paired brackets with decompositions.
static uint32_t canonicalBracket(uint32_t c)
{
    return c == 0x2329 ? 0x3008 : c == 0x232A ? 0x3009 : c;
}

bool removed(Class c)
{
    return c == LRE || c == RLE || c == LRO || c == RLO || c == PDF || c == BN;
}

static bool isolateInitiator(Class c)
{
    return c == LRI || c == RLI || c == FSI;
}

int firstStrongLevel(const Class *classes, size_t from, size_t to, int otherwise)
{
    int isolates = 0;
    for (size_t i = from; i < to; i++) {
        Class c = classes[i];
        if (isolateInitiator(c)) isolates++;
        else if (c == PDI) {
            if (isolates > 0) isolates--;
        }
        else if (c == B) break;
        else if (isolates == 0) {
            if (c == L) return 0;
            if (c == R || c == AL) return 1;
        }
    }
    return otherwise;
}

// The least odd or even level above level (X2 to X5c).
static int nextLevel(int level, bool odd)
{
    return odd ? (level + 1) | 1 : (level + 2) & ~1;
}

// A strong type for rules N0 and N1, where numbers count as R: L, R, or -1 for neither.
static int strongDirection(Class c)
{
    if (c == L) return L;
    if (c == R || c == AL || c == EN || c == AN) return R;
    return -1;
}

// The rules applied to one isolating run sequence, the indexes seq of characters all at one
// level, between sos and eos: W1 to W7, N0 to N2, and I1 and I2.
static void resolveSequence(const std::vector<uint32_t> &seq, Class sos, Class eos, const Class *original,
                            const uint32_t *text, std::vector<Class> &types, uint8_t *levels)
{
    size_t m = seq.size();
    auto T = [&](size_t k) -> Class & { return types[seq[k]]; };
    int level = levels[seq[0]];
    Class e = level & 1 ? R : L; // the embedding direction

    // W1: a nonspacing mark takes the type of the character before it, or of sos; after an
    // isolate initiator or PDI, ON.
    for (size_t k = 0; k < m; k++)
        if (T(k) == NSM) T(k) = k == 0 ? sos : isolateInitiator(T(k - 1)) || T(k - 1) == PDI ? ON : T(k - 1);
    // W2: a European number after Arabic letters (the last strong type before it, or sos) is
    // an Arabic number.
    Class strong = sos;
    for (size_t k = 0; k < m; k++) {
        if (T(k) == L || T(k) == R || T(k) == AL) strong = T(k);
        else if (T(k) == EN && strong == AL) T(k) = AN;
    }
    // W3: Arabic letters are R.
    for (size_t k = 0; k < m; k++)
        if (T(k) == AL) T(k) = R;
    // W4: a single European separator between European numbers joins them, and a single
    // common separator between two numbers of one type.
    for (size_t k = 1; k + 1 < m; k++) {
        if (T(k) == ES && T(k - 1) == EN && T(k + 1) == EN) T(k) = EN;
        else if (T(k) == CS && (T(k - 1) == EN || T(k - 1) == AN) && T(k + 1) == T(k - 1)) T(k) = T(k - 1);
    }
    // W5: European terminators next to a European number are European numbers.
    for (size_t k = 0; k < m;) {
        if (T(k) != ET) {
            k++;
            continue;
        }
        size_t end = k;
        while (end < m && T(end) == ET) end++;
        if ((k > 0 && T(k - 1) == EN) || (end < m && T(end) == EN))
            for (size_t j = k; j < end; j++) T(j) = EN;
        k = end;
    }
    // W6: other separators and terminators are neutral.
    for (size_t k = 0; k < m; k++)
        if (T(k) == ES || T(k) == ET || T(k) == CS) T(k) = ON;
    // W7: a European number after L (the last strong type before it, or sos) is L.
    strong = sos;
    for (size_t k = 0; k < m; k++) {
        if (T(k) == L || T(k) == R) strong = T(k);
        else if (T(k) == EN && strong == L) T(k) = L;
    }

    // N0: paired brackets (BD16), found among the characters still ON, in logical order of
    // their opening brackets.
    if (text) {
        struct Pair {
            size_t open, close;
        };
        std::vector<Pair> pairs;
        struct Opened {
            uint32_t closing;
            size_t at;
        };
        std::vector<Opened> opened;
        for (size_t k = 0; k < m; k++) {
            if (T(k) != ON) continue;
            bool opening;
            uint32_t pair = bracketPair(text[seq[k]], opening);
            if (!pair) continue;
            if (opening) {
                if (opened.size() == BRACKET_DEPTH) break; // no more pairs are sought
                opened.push_back({canonicalBracket(pair), k});
                continue;
            }
            uint32_t closing = canonicalBracket(text[seq[k]]);
            for (size_t s = opened.size(); s-- > 0;)
                if (opened[s].closing == closing) {
                    pairs.push_back({opened[s].at, k});
                    opened.resize(s);
                    break;
                }
        }
        std::sort(pairs.begin(), pairs.end(), [](const Pair &a, const Pair &b) { return a.open < b.open; });
        Class opposite = e == L ? R : L;
        for (const Pair &p : pairs) {
            bool embedding = false, other = false;
            for (size_t k = p.open + 1; k < p.close; k++) {
                int d = strongDirection(T(k));
                if (d == e) embedding = true;
                else if (d >= 0) other = true;
            }
            int set = -1;
            // N0 b: a strong type of the embedding direction within.
            if (embedding) set = e;
            // N0 c: only the other direction within: the other direction if the context
            // before the opening bracket (the last strong type, or sos) has it too.
            else if (other) {
                int before = sos;
                for (size_t k = p.open; k-- > 0;) {
                    int d = strongDirection(T(k));
                    if (d >= 0) {
                        before = d;
                        break;
                    }
                }
                set = before == opposite ? opposite : e;
            }
            // N0 d: no strong type within leaves the pair as it is.
            if (set < 0) continue;
            for (size_t bracket : {p.open, p.close}) {
                T(bracket) = (Class)set;
                // Nonspacing marks after a bracket (ON since W1) take its new type.
                for (size_t k = bracket + 1; k < m && original[seq[k]] == NSM; k++) T(k) = (Class)set;
            }
        }
    }

    // N1 and N2: a run of neutrals and isolate formatting characters takes the direction of
    // the text on both sides when they agree, numbers counting as R, and the embedding
    // direction otherwise.
    auto neutral = [](Class c) {
        return c == B || c == S || c == WS || c == ON || c == LRI || c == RLI || c == FSI || c == PDI;
    };
    for (size_t k = 0; k < m;) {
        if (!neutral(T(k))) {
            k++;
            continue;
        }
        size_t end = k;
        while (end < m && neutral(T(end))) end++;
        int before = k == 0 ? sos : strongDirection(T(k - 1));
        int after = end == m ? eos : strongDirection(T(end));
        Class set = before == after && before >= 0 ? (Class)before : e;
        for (size_t j = k; j < end; j++) T(j) = set;
        k = end;
    }

    // I1 and I2: levels rise for text of the other direction, and numbers.
    for (size_t k = 0; k < m; k++) {
        uint8_t &l = levels[seq[k]];
        Class t = T(k);
        if (!(l & 1)) {
            if (t == R) l += 1;
            else if (t == AN || t == EN) l += 2;
        }
        else if (t == L || t == EN || t == AN) l += 1;
    }
}

int resolve(const Class *classes, const uint32_t *text, size_t n, int paragraph, uint8_t *levels)
{
    if (n == 0) return paragraph < 0 ? 0 : paragraph;
    if (paragraph < 0) paragraph = firstStrongLevel(classes, 0, n, 0);
    std::vector<Class> types(classes, classes + n);

    // BD9: each isolate initiator's matching PDI, and each PDI's initiator, as pairs of
    // indexes in order of the first, kept only for the isolates a paragraph has, which are
    // few or none; match finds a character's, or -1.
    std::vector<std::pair<uint32_t, uint32_t>> matches;
    {
        std::vector<uint32_t> open;
        for (size_t i = 0; i < n; i++) {
            if (isolateInitiator(classes[i])) open.push_back((uint32_t)i);
            else if (classes[i] == PDI && !open.empty()) {
                matches.push_back({open.back(), (uint32_t)i});
                matches.push_back({(uint32_t)i, open.back()});
                open.pop_back();
            }
            else if (classes[i] == B) open.clear();
        }
        std::sort(matches.begin(), matches.end());
    }
    auto match = [&](size_t i) -> long {
        auto it = std::lower_bound(matches.begin(), matches.end(), std::make_pair((uint32_t)i, (uint32_t)0));
        return it != matches.end() && it->first == i ? (long)it->second : -1;
    };

    // X1 to X8: explicit levels and directions, through the directional status stack.
    struct Status {
        uint8_t level;
        int8_t override; // L, R, or -1 for neutral
        bool isolate;
    };
    std::vector<Status> stack;
    stack.reserve(MAX_DEPTH + 2);
    stack.push_back({(uint8_t)paragraph, -1, false});
    int overflowIsolates = 0, overflowEmbeddings = 0, validIsolates = 0;
    for (size_t i = 0; i < n; i++) {
        Class c = classes[i];
        Status top = stack.back();
        switch (c) {
        case RLE: case LRE: case RLO: case LRO: { // X2 to X5
            levels[i] = top.level;
            int level = nextLevel(top.level, c == RLE || c == RLO);
            if (level <= MAX_DEPTH && overflowIsolates == 0 && overflowEmbeddings == 0)
                stack.push_back({(uint8_t)level, (int8_t)(c == RLO ? R : c == LRO ? L : -1), false});
            else if (overflowIsolates == 0) overflowEmbeddings++;
            break;
        }
        case RLI: case LRI: case FSI: { // X5a to X5c
            levels[i] = top.level;
            if (top.override >= 0) types[i] = (Class)top.override;
            bool rtl = c == RLI;
            if (c == FSI) {
                long end = match(i);
                rtl = firstStrongLevel(classes, i + 1, end >= 0 ? (size_t)end : n, 0) == 1;
            }
            int level = nextLevel(top.level, rtl);
            if (level <= MAX_DEPTH && overflowIsolates == 0 && overflowEmbeddings == 0) {
                validIsolates++;
                stack.push_back({(uint8_t)level, -1, true});
            }
            else overflowIsolates++;
            break;
        }
        case PDI: // X6a
            if (overflowIsolates > 0) overflowIsolates--;
            else if (validIsolates > 0) {
                overflowEmbeddings = 0;
                while (!stack.back().isolate) stack.pop_back();
                stack.pop_back();
                validIsolates--;
            }
            levels[i] = stack.back().level;
            if (stack.back().override >= 0) types[i] = (Class)stack.back().override;
            break;
        case PDF: // X7
            levels[i] = top.level;
            if (overflowIsolates > 0) {}
            else if (overflowEmbeddings > 0) overflowEmbeddings--;
            else if (!top.isolate && stack.size() >= 2) stack.pop_back();
            break;
        case B: // X8
            levels[i] = paragraph;
            break;
        case BN:
            levels[i] = top.level;
            break;
        default: // X6
            levels[i] = top.level;
            if (top.override >= 0) types[i] = (Class)top.override;
        }
    }

    // X9: the characters left, and X10: their level runs (BD7), chained into isolating run
    // sequences (BD13) through each isolate initiator ending a run and its matching PDI. Runs,
    // sos, and eos are found from the explicit levels, which resolving a sequence changes. A
    // run is its first and last characters left; the characters X9 removes among them are
    // passed over. The runs are in order, so the characters left before and after a run are
    // the last of the run before and the first of the run after.
    const std::vector<uint8_t> explicitLevels(levels, levels + n);
    struct Run {
        uint32_t first, last;
    };
    std::vector<Run> runs;
    for (size_t i = 0; i < n; i++) {
        if (removed(classes[i])) continue;
        if (runs.empty() || explicitLevels[i] != explicitLevels[runs.back().last]) runs.push_back({(uint32_t)i, (uint32_t)i});
        else runs.back().last = (uint32_t)i;
    }
    // The run a character left begins, or -1.
    auto runStarting = [&](size_t i) -> long {
        auto it = std::lower_bound(runs.begin(), runs.end(), i, [](const Run &r, size_t at) { return r.first < at; });
        return it != runs.end() && it->first == i ? (long)(it - runs.begin()) : -1;
    };
    std::vector<uint32_t> seq;
    for (size_t r = 0; r < runs.size(); r++) {
        size_t first = runs[r].first;
        if (classes[first] == PDI && match(first) >= 0) continue; // in its initiator's sequence
        seq.clear();
        size_t lastRun = r;
        for (long run = (long)r; run >= 0;) {
            lastRun = (size_t)run;
            for (size_t i = runs[run].first; i <= runs[run].last; i++)
                if (!removed(classes[i])) seq.push_back((uint32_t)i);
            size_t last = runs[run].last;
            long partner = isolateInitiator(classes[last]) ? match(last) : -1;
            run = partner >= 0 ? runStarting((size_t)partner) : -1;
        }
        // sos and eos: the higher of the sequence's level and the level beside it (the
        // paragraph's at the paragraph's ends, and after an isolate initiator ending it).
        int level = explicitLevels[seq.front()];
        int before = r == 0 ? paragraph : explicitLevels[runs[r - 1].last];
        size_t last = seq.back();
        int after = paragraph;
        if (!isolateInitiator(classes[last]) && lastRun + 1 < runs.size()) after = explicitLevels[runs[lastRun + 1].first];
        Class sos = std::max(before, level) & 1 ? R : L;
        Class eos = std::max(after, level) & 1 ? R : L;
        resolveSequence(seq, sos, eos, classes, text, types, levels);
    }

    // The characters X9 removed take the level of the character before them.
    for (size_t i = 0; i < n; i++)
        if (removed(classes[i])) levels[i] = i > 0 ? levels[i - 1] : paragraph;
    return paragraph;
}

void lineLevels(const Class *classes, size_t from, size_t to, int paragraph, uint8_t *levels)
{
    // Whitespace, isolate formatting characters, and characters X9 removed among them.
    auto trailing = [&](size_t i) {
        Class c = classes[i];
        return c == WS || isolateInitiator(c) || c == PDI || removed(c);
    };
    for (size_t i = from; i < to; i++)
        if (classes[i] == S || classes[i] == B) {
            levels[i] = paragraph;
            for (size_t j = i; j-- > from && trailing(j);) levels[j] = paragraph;
        }
    for (size_t j = to; j-- > from && trailing(j);) levels[j] = paragraph;
}

void visualOrder(const uint8_t *levels, size_t from, size_t to, std::vector<uint32_t> &order)
{
    order.clear();
    if (from >= to) return;
    uint8_t highest = 0, lowest = 255;
    for (size_t i = from; i < to; i++) {
        order.push_back((uint32_t)i);
        highest = std::max(highest, levels[i]);
        lowest = std::min(lowest, levels[i]);
    }
    int lowestOdd = lowest | 1;
    // From the highest level to the lowest odd one, each run at that level or higher reverses.
    for (int level = highest; level >= lowestOdd; level--)
        for (size_t k = 0; k < order.size();) {
            if (levels[order[k]] < level) {
                k++;
                continue;
            }
            size_t end = k;
            while (end < order.size() && levels[order[end]] >= level) end++;
            std::reverse(order.begin() + k, order.begin() + end);
            k = end;
        }
}

} // namespace Bidi
