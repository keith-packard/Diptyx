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

// The bidirectional algorithm's resolving (bidi.h), written once over the containers it is
// given, so that a paragraph can be resolved in arrays held in memory or in arrays kept on the
// card (bidiStored.cpp, without PSRAM), whatever its length. A container is indexed with [],
// read through a cast and assigned through; one that grows also has push_back, size, clear,
// resize, back, and pop_back. Nothing here is sized by the paragraph but what those containers
// hold: the directional status stack and the brackets open are fixed, as the standard bounds
// them (BD2, BD16).
#pragma once
#include "bidi.h"
#include <stddef.h>
#include <stdint.h>

namespace Bidi {
namespace Resolving {

// BD2: the deepest embedding level.
constexpr int MAX_DEPTH = 125;
// BD16: the deepest nesting of brackets paired.
constexpr size_t BRACKET_DEPTH = 63;
constexpr uint32_t NONE = UINT32_MAX;

uint32_t canonicalBracket(uint32_t c);

inline bool isolateInitiator(Class c) { return c == LRI || c == RLI || c == FSI; }

// The least odd or even level above level (X2 to X5c).
inline int nextLevel(int level, bool odd) { return odd ? (level + 1) | 1 : (level + 2) & ~1; }

// A strong type for rules N0 and N1, where numbers count as R: L, R, or -1 for neither.
inline int strongDirection(Class c)
{
    if (c == L) return L;
    if (c == R || c == AL || c == EN || c == AN) return R;
    return -1;
}

template <typename C>
inline Class classAt(const C &classes, size_t i)
{
    return (Class)(uint8_t)classes[i];
}

template <typename C>
int firstStrong(const C &classes, size_t from, size_t to, int otherwise)
{
    int isolates = 0;
    for (size_t i = from; i < to; i++) {
        Class c = classAt(classes, i);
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

// What resolving works in, besides its input and its levels: arrays as long as the
// paragraph, or as its runs and isolating run sequences.
template <typename Bytes, typename Words>
struct Work {
    Bytes types, explicitLevels;
    Words partner;            // BD9: each isolate initiator's matching PDI and each PDI's initiator
    Words open;               // the isolate initiators open, as they are matched
    Words runFirst, runLast;  // the level runs (BD7) of the characters left (X9)
    Words seq;                // an isolating run sequence's characters (BD13)
    Words closeOf;            // each of its opening brackets' closing bracket, by place in it
    Work() = default;
    // Arrays made in where (BookArray's arenas).
    template <typename Where>
    explicit Work(Where &where)
        : types(where), explicitLevels(where), partner(where), open(where), runFirst(where), runLast(where),
          seq(where), closeOf(where)
    {
    }
};

// The rules applied to one isolating run sequence (work.seq), its characters all at one
// level, between sos and eos: W1 to W7, N0 to N2, and I1 and I2.
template <typename Bytes, typename Words, typename C, typename Text, typename Levels>
void resolveSequence(Work<Bytes, Words> &work, Class sos, Class eos, const C &original, const Text *text, Levels &levels)
{
    const Words &seq = work.seq;
    Bytes &types = work.types;
    size_t m = seq.size();
    auto at = [&](size_t k) -> uint32_t { return (uint32_t)seq[k]; };
    auto T = [&](size_t k) -> Class { return (Class)(uint8_t)types[at(k)]; };
    auto set = [&](size_t k, Class c) { types[at(k)] = (uint8_t)c; };
    int level = (uint8_t)levels[at(0)];
    Class e = level & 1 ? R : L; // the embedding direction

    // W1: a nonspacing mark takes the type of the character before it, or of sos; after an
    // isolate initiator or PDI, ON.
    for (size_t k = 0; k < m; k++)
        if (T(k) == NSM) set(k, k == 0 ? sos : isolateInitiator(T(k - 1)) || T(k - 1) == PDI ? ON : T(k - 1));
    // W2: a European number after Arabic letters (the last strong type before it, or sos) is
    // an Arabic number.
    Class strong = sos;
    for (size_t k = 0; k < m; k++) {
        Class t = T(k);
        if (t == L || t == R || t == AL) strong = t;
        else if (t == EN && strong == AL) set(k, AN);
    }
    // W3: Arabic letters are R.
    for (size_t k = 0; k < m; k++)
        if (T(k) == AL) set(k, R);
    // W4: a single European separator between European numbers joins them, and a single
    // common separator between two numbers of one type.
    for (size_t k = 1; k + 1 < m; k++) {
        Class t = T(k), before = T(k - 1), after = T(k + 1);
        if (t == ES && before == EN && after == EN) set(k, EN);
        else if (t == CS && (before == EN || before == AN) && after == before) set(k, before);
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
            for (size_t j = k; j < end; j++) set(j, EN);
        k = end;
    }
    // W6: other separators and terminators are neutral.
    for (size_t k = 0; k < m; k++) {
        Class t = T(k);
        if (t == ES || t == ET || t == CS) set(k, ON);
    }
    // W7: a European number after L (the last strong type before it, or sos) is L.
    strong = sos;
    for (size_t k = 0; k < m; k++) {
        Class t = T(k);
        if (t == L || t == R) strong = t;
        else if (t == EN && strong == L) set(k, L);
    }

    // N0: paired brackets (BD16), found among the characters still ON, and taken in logical
    // order of their opening brackets: each opening bracket's closing one is kept at its place
    // in the sequence (closeOf), so they are taken as the sequence is walked.
    if (text) {
        Words &closeOf = work.closeOf;
        closeOf.clear();
        closeOf.resize(m, NONE);
        struct Opened {
            uint32_t closing;
            uint32_t at;
        } opened[BRACKET_DEPTH];
        size_t open = 0;
        bool any = false;
        for (size_t k = 0; k < m; k++) {
            if (T(k) != ON) continue;
            bool opening;
            uint32_t c = (uint32_t)(*text)[at(k)];
            uint32_t pair = bracketPair(c, opening);
            if (!pair) continue;
            if (opening) {
                if (open == BRACKET_DEPTH) break; // no more pairs are sought
                opened[open++] = {canonicalBracket(pair), (uint32_t)k};
                continue;
            }
            uint32_t closing = canonicalBracket(c);
            for (size_t s = open; s-- > 0;)
                if (opened[s].closing == closing) {
                    closeOf[opened[s].at] = (uint32_t)k;
                    any = true;
                    open = s;
                    break;
                }
        }
        Class opposite = e == L ? R : L;
        // The last strong type before the opening bracket taken (or sos), carried forward
        // through the sequence as the brackets are taken: what taking a pair sets lies at or
        // after its opening bracket, so the types passed are those a look back would find.
        int before = sos;
        size_t passed = 0;
        for (size_t o = 0; any && o < m; o++) {
            uint32_t close = (uint32_t)closeOf[o];
            if (close == NONE) continue;
            for (; passed < o; passed++) {
                int d = strongDirection(T(passed));
                if (d >= 0) before = d;
            }
            bool embedding = false, other = false;
            for (size_t k = o + 1; k < close; k++) {
                int d = strongDirection(T(k));
                if (d == e) embedding = true;
                else if (d >= 0) other = true;
            }
            int to = -1;
            // N0 b: a strong type of the embedding direction within.
            if (embedding) to = e;
            // N0 c: only the other direction within: the other direction if the context
            // before the opening bracket (the last strong type, or sos) has it too.
            else if (other) to = before == opposite ? opposite : e;
            // N0 d: no strong type within leaves the pair as it is.
            if (to < 0) continue;
            for (size_t bracket : {(size_t)o, (size_t)close}) {
                set(bracket, (Class)to);
                // Nonspacing marks after a bracket (ON since W1) take its new type.
                for (size_t k = bracket + 1; k < m && classAt(original, at(k)) == NSM; k++) set(k, (Class)to);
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
        Class to = before == after && before >= 0 ? (Class)before : e;
        for (size_t j = k; j < end; j++) set(j, to);
        k = end;
    }

    // I1 and I2: levels rise for text of the other direction, and numbers.
    for (size_t k = 0; k < m; k++) {
        uint8_t l = (uint8_t)levels[at(k)];
        Class t = T(k);
        if (!(l & 1)) {
            if (t == R) l += 1;
            else if (t == AN || t == EN) l += 2;
        }
        else if (t == L || t == EN || t == AN) l += 1;
        levels[at(k)] = l;
    }
}

// Resolve the embedding levels of one paragraph of n characters (bidi.h's resolve), its
// classes and code points (text, or null to pair no brackets) in the containers given.
template <typename Bytes, typename Words, typename C, typename Text, typename Levels>
int resolve(Work<Bytes, Words> &work, const C &classes, const Text *text, size_t n, int paragraph, Levels &levels)
{
    if (n == 0) return paragraph < 0 ? 0 : paragraph;
    if (paragraph < 0) paragraph = firstStrong(classes, 0, n, 0);
    Bytes &types = work.types;
    types.clear();
    bool isolates = false;
    for (size_t i = 0; i < n; i++) {
        Class c = classAt(classes, i);
        types.push_back((uint8_t)c);
        isolates |= isolateInitiator(c);
    }

    // BD9: each isolate initiator's matching PDI, and each PDI's initiator, kept only for a
    // paragraph with isolates; match finds a character's, or -1.
    Words &partner = work.partner;
    partner.clear();
    if (isolates) {
        partner.resize(n, NONE);
        Words &open = work.open;
        open.clear();
        for (size_t i = 0; i < n; i++) {
            Class c = classAt(classes, i);
            if (isolateInitiator(c)) open.push_back((uint32_t)i);
            else if (c == PDI && open.size()) {
                uint32_t initiator = (uint32_t)open.back();
                partner[initiator] = (uint32_t)i;
                partner[i] = initiator;
                open.pop_back();
            }
            else if (c == B) open.clear();
        }
    }
    auto match = [&](size_t i) -> long {
        if (!isolates) return -1;
        uint32_t p = (uint32_t)partner[i];
        return p == NONE ? -1 : (long)p;
    };

    // X1 to X8: explicit levels and directions, through the directional status stack.
    struct Status {
        uint8_t level;
        int8_t override; // L, R, or -1 for neutral
        bool isolate;
    };
    Status stack[MAX_DEPTH + 2];
    size_t depth = 0;
    stack[depth++] = {(uint8_t)paragraph, -1, false};
    int overflowIsolates = 0, overflowEmbeddings = 0, validIsolates = 0;
    for (size_t i = 0; i < n; i++) {
        Class c = classAt(classes, i);
        Status top = stack[depth - 1];
        switch (c) {
        case RLE: case LRE: case RLO: case LRO: { // X2 to X5
            levels[i] = top.level;
            int level = nextLevel(top.level, c == RLE || c == RLO);
            if (level <= MAX_DEPTH && overflowIsolates == 0 && overflowEmbeddings == 0)
                stack[depth++] = {(uint8_t)level, (int8_t)(c == RLO ? R : c == LRO ? L : -1), false};
            else if (overflowIsolates == 0) overflowEmbeddings++;
            break;
        }
        case RLI: case LRI: case FSI: { // X5a to X5c
            levels[i] = top.level;
            if (top.override >= 0) types[i] = (uint8_t)top.override;
            bool rtl = c == RLI;
            if (c == FSI) {
                long end = match(i);
                rtl = firstStrong(classes, i + 1, end >= 0 ? (size_t)end : n, 0) == 1;
            }
            int level = nextLevel(top.level, rtl);
            if (level <= MAX_DEPTH && overflowIsolates == 0 && overflowEmbeddings == 0) {
                validIsolates++;
                stack[depth++] = {(uint8_t)level, -1, true};
            }
            else overflowIsolates++;
            break;
        }
        case PDI: // X6a
            if (overflowIsolates > 0) overflowIsolates--;
            else if (validIsolates > 0) {
                overflowEmbeddings = 0;
                while (!stack[depth - 1].isolate) depth--;
                depth--;
                validIsolates--;
            }
            levels[i] = stack[depth - 1].level;
            if (stack[depth - 1].override >= 0) types[i] = (uint8_t)stack[depth - 1].override;
            break;
        case PDF: // X7
            levels[i] = top.level;
            if (overflowIsolates > 0) {}
            else if (overflowEmbeddings > 0) overflowEmbeddings--;
            else if (!top.isolate && depth >= 2) depth--;
            break;
        case B: // X8
            levels[i] = (uint8_t)paragraph;
            break;
        case BN:
            levels[i] = top.level;
            break;
        default: // X6
            levels[i] = top.level;
            if (top.override >= 0) types[i] = (uint8_t)top.override;
        }
    }

    // X9: the characters left, and X10: their level runs (BD7), chained into isolating run
    // sequences (BD13) through each isolate initiator ending a run and its matching PDI. Runs,
    // sos, and eos are found from the explicit levels, which resolving a sequence changes. A
    // run is its first and last characters left; the characters X9 removes among them are
    // passed over. The runs are in order, so the characters left before and after a run are
    // the last of the run before and the first of the run after.
    Bytes &explicitLevels = work.explicitLevels;
    explicitLevels.clear();
    for (size_t i = 0; i < n; i++) explicitLevels.push_back((uint8_t)levels[i]);
    auto explicitAt = [&](size_t i) -> int { return (uint8_t)explicitLevels[i]; };
    Words &runFirst = work.runFirst, &runLast = work.runLast;
    runFirst.clear();
    runLast.clear();
    for (size_t i = 0; i < n; i++) {
        if (removed(classAt(classes, i))) continue;
        size_t runs = runFirst.size();
        if (!runs || explicitAt(i) != explicitAt((uint32_t)runLast[runs - 1])) {
            runFirst.push_back((uint32_t)i);
            runLast.push_back((uint32_t)i);
        }
        else runLast[runs - 1] = (uint32_t)i;
    }
    size_t runs = runFirst.size();
    // The run a character left begins, or -1.
    auto runStarting = [&](size_t i) -> long {
        size_t low = 0, high = runs;
        while (low < high) {
            size_t middle = (low + high) / 2;
            if ((uint32_t)runFirst[middle] < i) low = middle + 1;
            else high = middle;
        }
        return low < runs && (uint32_t)runFirst[low] == i ? (long)low : -1;
    };
    Words &seq = work.seq;
    for (size_t r = 0; r < runs; r++) {
        size_t first = (uint32_t)runFirst[r];
        if (classAt(classes, first) == PDI && match(first) >= 0) continue; // in its initiator's sequence
        seq.clear();
        size_t lastRun = r;
        for (long run = (long)r; run >= 0;) {
            lastRun = (size_t)run;
            size_t from = (uint32_t)runFirst[run], to = (uint32_t)runLast[run];
            for (size_t i = from; i <= to; i++)
                if (!removed(classAt(classes, i))) seq.push_back((uint32_t)i);
            long partnerOf = isolateInitiator(classAt(classes, to)) ? match(to) : -1;
            run = partnerOf >= 0 ? runStarting((size_t)partnerOf) : -1;
        }
        // sos and eos: the higher of the sequence's level and the level beside it (the
        // paragraph's at the paragraph's ends, and after an isolate initiator ending it).
        int level = explicitAt((uint32_t)seq[0]);
        int before = r == 0 ? paragraph : explicitAt((uint32_t)runLast[r - 1]);
        size_t last = (uint32_t)seq.back();
        int after = paragraph;
        if (!isolateInitiator(classAt(classes, last)) && lastRun + 1 < runs) after = explicitAt((uint32_t)runFirst[lastRun + 1]);
        Class sos = (before > level ? before : level) & 1 ? R : L;
        Class eos = (after > level ? after : level) & 1 ? R : L;
        resolveSequence(work, sos, eos, classes, text, levels);
    }

    // The characters X9 removed take the level of the character before them.
    for (size_t i = 0; i < n; i++)
        if (removed(classAt(classes, i))) levels[i] = i > 0 ? (uint8_t)levels[i - 1] : (uint8_t)paragraph;
    return paragraph;
}

} // namespace Resolving
} // namespace Bidi
