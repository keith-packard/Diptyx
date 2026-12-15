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


#include "cardCheck.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <deque>

namespace CardCheck {

static uint32_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }
static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) p[i] = v >> (8 * i);
}

// FAT16's special values are widened to FAT32's, so one set of tests serves both.
static constexpr uint32_t BAD = 0x0FFFFFF7, END = 0x0FFFFFF8;

bool readLayout(Disk &disk, Layout &l, std::string &why)
{
    uint8_t bs[512];
    if (!disk.read(0, 1, bs)) {
        why = "cannot read the boot sector";
        return false;
    }
    uint32_t bps = le16(bs + 11), spc = bs[13], reserved = le16(bs + 14), fats = bs[16];
    uint32_t rootEntries = le16(bs + 17), total = le16(bs + 19), fatSize = le16(bs + 22);
    if (!total) total = le32(bs + 32);
    bool fat16Size = fatSize != 0;
    if (!fatSize) fatSize = le32(bs + 36);
    if (bs[510] != 0x55 || bs[511] != 0xAA || bps != 512 || !spc || (spc & (spc - 1)) ||
        !reserved || fats < 1 || fats > 2 || !fatSize || !total) {
        why = "no FAT boot sector";
        return false;
    }
    l.sectorSize = bps;
    l.clusterSectors = spc;
    l.fatStart = reserved;
    l.fatSectors = fatSize;
    l.fats = fats;
    l.rootStart = reserved + fats * fatSize;
    l.rootSectors = (rootEntries * 32 + bps - 1) / bps;
    l.dataStart = l.rootStart + l.rootSectors;
    if (l.dataStart >= total) {
        why = "no room for data";
        return false;
    }
    uint32_t clusters = (total - l.dataStart) / spc;
    if (clusters < 4085) {
        why = "FAT12 is not checked";
        return false;
    }
    l.fat32 = clusters >= 65525;
    if (l.fat32 && (rootEntries || fat16Size)) {
        why = "FAT32 with a FAT16 root";
        return false;
    }
    l.entries = clusters + 2;
    if ((uint64_t)fatSize * bps / (l.fat32 ? 4 : 2) < l.entries) {
        why = "the FAT is too small for the clusters";
        return false;
    }
    l.rootCluster = l.fat32 ? le32(bs + 44) : 0;
    l.fsInfo = l.fat32 ? le16(bs + 48) : 0;
    if (l.fat32 && (l.rootCluster < 2 || l.rootCluster >= l.entries)) {
        why = "the root folder is outside the volume";
        return false;
    }
    return true;
}

namespace {

// The FAT, read and written through a few blocks of sectors; written to every copy.
class Fat {
public:
    Fat(Disk &disk, const Layout &l) : disk(disk), l(l)
    {
        for (Slot &s : slots) s.data.resize(BLOCK * l.sectorSize);
    }
    bool ok = true;

    uint32_t get(uint32_t cluster)
    {
        uint8_t *p = entry(cluster);
        if (!p) return BAD;
        if (l.fat32) return le32(p) & 0x0FFFFFFF;
        uint32_t v = le16(p);
        return v >= 0xFFF7 ? v | 0x0FFF0000 : v;
    }
    void set(uint32_t cluster, uint32_t value)
    {
        uint8_t *p = entry(cluster, true);
        if (!p) return;
        if (l.fat32) {
            put32(p, (le32(p) & 0xF0000000) | (value & 0x0FFFFFFF));
        } else {
            p[0] = value;
            p[1] = value >> 8;
        }
    }
    bool flush()
    {
        for (Slot &s : slots) {
            if (!s.dirty) continue;
            uint32_t count = std::min(BLOCK, l.fatSectors - s.block * BLOCK);
            for (uint32_t copy = 0; copy < l.fats; copy++)
                if (!disk.write(l.fatStart + copy * l.fatSectors + s.block * BLOCK, count, s.data.data()))
                    ok = false;
            s.dirty = false;
        }
        return ok;
    }

private:
    static constexpr uint32_t BLOCK = 32, SLOTS = 8;
    struct Slot {
        uint32_t block = UINT32_MAX, used = 0;
        bool dirty = false;
        std::vector<uint8_t> data;
    };
    Disk &disk;
    const Layout &l;
    Slot slots[SLOTS];
    uint32_t clock = 0;

    uint8_t *entry(uint32_t cluster, bool write = false)
    {
        uint32_t offset = cluster * (l.fat32 ? 4 : 2);
        uint32_t block = offset / l.sectorSize / BLOCK;
        Slot *slot = nullptr;
        for (Slot &s : slots)
            if (s.block == block) slot = &s;
        if (!slot) {
            slot = &slots[0];
            for (Slot &s : slots)
                if (s.used < slot->used) slot = &s;
            if (slot->dirty) flush();
            slot->block = UINT32_MAX;
            uint32_t count = std::min(BLOCK, l.fatSectors - block * BLOCK);
            if (!disk.read(l.fatStart + block * BLOCK, count, slot->data.data())) {
                ok = false;
                return nullptr;
            }
            slot->block = block;
        }
        slot->used = ++clock;
        if (write) slot->dirty = true;
        return slot->data.data() + offset % (BLOCK * l.sectorSize);
    }
};

class Checker {
public:
    Checker(Disk &disk, const Layout &l, const Options &o)
        : disk(disk), l(l), o(o), fat(disk, l), reached((l.entries + 7) / 8)
    {
    }
    Report run();

private:
    Disk &disk;
    const Layout &l;
    const Options &o;
    Fat fat;
    std::vector<uint8_t> reached;
    Report r;
    uint32_t steps = 0;

    struct Folder {
        std::string path;
        std::vector<uint32_t> clusters;   // empty for FAT16's root
    };
    std::deque<Folder> folders;

    bool isReached(uint32_t c) const { return reached[c / 8] & (1 << c % 8); }
    void reach(uint32_t c)
    {
        reached[c / 8] |= 1 << c % 8;
        r.used++;
    }
    void problem(const std::string &path, const char *what)
    {
        if (r.problems.size() < o.maxProblems) r.problems.push_back(path + ": " + what);
    }
    bool going()
    {
        if (r.aborted) return false;
        if (o.keepGoing && !o.keepGoing(o.context)) r.aborted = true;
        return !r.aborted;
    }

    enum Ending { WHOLE, SHARED, BROKEN, TOO_LONG };
    Ending follow(uint32_t start, uint32_t &count, std::vector<uint32_t> *clusters, uint32_t limit);
    void folder(const Folder &f);
    void entry(const Folder &f, const uint8_t *e, const std::string &name);
};

// Mark a chain's clusters from start, counting them, up to limit clusters.
Checker::Ending Checker::follow(uint32_t start, uint32_t &count, std::vector<uint32_t> *clusters, uint32_t limit)
{
    count = 0;
    for (uint32_t c = start;;) {
        if (c < 2 || c >= l.entries) return BROKEN;
        if (isReached(c)) return SHARED;
        if (count == limit) return TOO_LONG;
        reach(c);
        count++;
        if (clusters) clusters->push_back(c);
        if (++steps % 4096 == 0 && !going()) return WHOLE;
        uint32_t next = fat.get(c);
        if (!fat.ok) return WHOLE;
        if (next >= END) return WHOLE;
        if (next < 2 || next >= l.entries) return BROKEN;   // free, reserved, bad, or past the end
        c = next;
    }
}

static void utf8(std::string &out, uint32_t c)
{
    if (c < 0x80) {
        out += (char)c;
    } else if (c < 0x800) {
        out += (char)(0xC0 | c >> 6);
        out += (char)(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += (char)(0xE0 | c >> 12);
        out += (char)(0x80 | (c >> 6 & 0x3F));
        out += (char)(0x80 | (c & 0x3F));
    } else {
        out += (char)(0xF0 | c >> 18);
        out += (char)(0x80 | (c >> 12 & 0x3F));
        out += (char)(0x80 | (c >> 6 & 0x3F));
        out += (char)(0x80 | (c & 0x3F));
    }
}

static std::string shortName(const uint8_t *e)
{
    std::string name;
    auto part = [&](int from, int length, bool lower) {
        int end = from + length;
        while (end > from && e[end - 1] == ' ') end--;
        for (int i = from; i < end; i++) {
            uint8_t c = i == 0 && e[0] == 0x05 ? 0xE5 : e[i];
            if (c >= 0x80) c = '?';
            name += (char)(lower ? tolower(c) : c);
        }
    };
    part(0, 8, e[12] & 0x08);
    if (e[8] != ' ') {
        name += '.';
        part(8, 3, e[12] & 0x10);
    }
    return name;
}

void Checker::folder(const Folder &f)
{
    std::vector<uint8_t> data;
    if (f.clusters.empty()) {
        data.resize(l.rootSectors * l.sectorSize);
        if (!disk.read(l.rootStart, l.rootSectors, data.data())) r.ioError = true;
    } else {
        uint32_t size = l.clusterSectors * l.sectorSize;
        data.resize(f.clusters.size() * size);
        for (size_t i = 0; i < f.clusters.size() && !r.ioError; i++)
            if (!disk.read(l.dataStart + (f.clusters[i] - 2) * l.clusterSectors, l.clusterSectors, data.data() + i * size))
                r.ioError = true;
    }
    if (r.ioError) {
        problem(f.path.empty() ? "/" : f.path, "folder unreadable");
        return;
    }
    std::vector<uint16_t> lfn;
    uint8_t lfnSum = 0;
    for (size_t at = 0; at + 32 <= data.size(); at += 32) {
        const uint8_t *e = data.data() + at;
        if (e[0] == 0) break;
        if (e[0] == 0xE5) {
            lfn.clear();
            continue;
        }
        if ((e[11] & 0x3F) == 0x0F) {
            unsigned seq = e[0] & 0x1F;
            if (!seq) {
                lfn.clear();
                continue;
            }
            if (e[0] & 0x40) {
                lfn.assign(seq * 13, 0xFFFF);
                lfnSum = e[13];
            }
            if (seq * 13 > lfn.size() || e[13] != lfnSum) {
                lfn.clear();
                continue;
            }
            static const int at16[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
            for (int i = 0; i < 13; i++) lfn[(seq - 1) * 13 + i] = le16(e + at16[i]);
            continue;
        }
        if (e[11] & 0x08) {   // the volume label
            lfn.clear();
            continue;
        }
        uint8_t sum = 0;
        for (int i = 0; i < 11; i++) sum = ((sum & 1) << 7) + (sum >> 1) + e[i];
        std::string name;
        if (!lfn.empty() && sum == lfnSum) {
            for (size_t i = 0; i < lfn.size() && lfn[i] && lfn[i] != 0xFFFF; i++) {
                uint32_t c = lfn[i];
                if (c >= 0xD800 && c < 0xDC00 && i + 1 < lfn.size() && lfn[i + 1] >= 0xDC00 && lfn[i + 1] < 0xE000)
                    c = 0x10000 + ((c - 0xD800) << 10) + (lfn[++i] - 0xDC00);
                utf8(name, c);
            }
        }
        lfn.clear();
        if (name.empty()) name = shortName(e);
        if (name == "." || name == "..") continue;
        entry(f, e, name);
        if (r.aborted || r.ioError) return;
    }
}

void Checker::entry(const Folder &f, const uint8_t *e, const std::string &name)
{
    std::string path = f.path + "/" + name;
    uint32_t start = le16(e + 26) | (l.fat32 ? le16(e + 20) << 16 : 0);
    uint32_t size = le32(e + 28);
    uint32_t clusterBytes = l.clusterSectors * l.sectorSize, count;
    if (e[11] & 0x10) {
        r.folders++;
        if (start < 2 || start >= l.entries) {
            r.badEntries++;
            problem(path, "folder outside the card");
            return;
        }
        if (isReached(start)) {
            r.badEntries++;
            problem(path, "folder inside another (a loop)");
            return;
        }
        Folder sub{ path, {} };
        // A folder holds at most 65536 entries.
        Ending end = follow(start, count, &sub.clusters, 65536 * 32 / clusterBytes);
        if (end == SHARED) {
            r.shared++;
            problem(path, "folder shares space with another file");
        } else if (end == BROKEN) {
            r.broken++;
            problem(path, "folder's chain is broken");
        } else if (end == TOO_LONG) {
            r.broken++;
            problem(path, "folder is too long");
        }
        folders.push_back(std::move(sub));
        return;
    }
    r.files++;
    uint32_t want = (uint32_t)(((uint64_t)size + clusterBytes - 1) / clusterBytes);
    if (start == 0) {
        if (size) {
            r.mismatched++;
            problem(path, "file has a size and no space");
        }
        return;
    }
    if (start >= l.entries || start < 2) {
        r.badEntries++;
        problem(path, "file starts outside the card");
        return;
    }
    Ending end = follow(start, count, nullptr, l.entries);
    if (end == SHARED) {
        r.shared++;
        problem(path, "file shares space with another file");
    } else if (end == BROKEN) {
        r.broken++;
        problem(path, "file's chain is broken");
    } else if (fat.ok && !r.aborted && count != want) {
        r.mismatched++;
        problem(path, count < want ? "file is shorter than its size" : "file has space past its size");
    }
}

Report Checker::run()
{
    r.clusterBytes = l.clusterSectors * l.sectorSize;
    Folder root{ "", {} };
    if (l.fat32) {
        uint32_t count;
        Ending end = follow(l.rootCluster, count, &root.clusters, 65536 * 32 / (l.clusterSectors * l.sectorSize));
        if (end != WHOLE) {
            r.broken++;
            problem("/", "root folder's chain is broken");
        }
    }
    folders.push_back(std::move(root));
    while (!folders.empty() && fat.ok && !r.ioError && going()) {
        Folder f = std::move(folders.front());
        folders.pop_front();
        folder(f);
    }
    if (!fat.ok) r.ioError = true;
    if (r.aborted || r.ioError) return r;

    // Every allocated cluster nothing reached is lost; freed only when nothing else is wrong.
    bool repair = o.repair && !r.damaged();
    for (uint32_t c = 2; c < l.entries; c++) {
        if (c % 4096 == 0 && !going()) return r;
        uint32_t v = fat.get(c);
        if (!fat.ok) break;
        if (v == 0) {
            r.free++;
        } else if (v != BAD && !isReached(c)) {
            r.lost++;
            if (repair) {
                fat.set(c, 0);
                r.freed++;
                r.free++;
            }
        }
    }
    if (r.lost) {
        char what[80];
        snprintf(what, sizeof what, "%u clusters (%llu KB) lost", (unsigned)r.lost,
                 (unsigned long long)r.lost * l.clusterSectors * l.sectorSize / 1024);
        problem("/", what);
    }
    if (!fat.flush()) r.ioError = true;
    if (r.freed && l.fsInfo && !r.ioError) {
        uint8_t info[512];
        if (disk.read(l.fsInfo, 1, info) && le32(info) == 0x41615252 && le32(info + 484) == 0x61417272) {
            put32(info + 488, r.free);
            if (!disk.write(l.fsInfo, 1, info)) r.ioError = true;
        }
    }
    if (!fat.ok) r.ioError = true;
    return r;
}

}

Report check(Disk &disk, const Layout &layout, const Options &options)
{
    Checker checker(disk, layout, options);
    return checker.run();
}

}
