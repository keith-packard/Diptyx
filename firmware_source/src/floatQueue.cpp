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


// The page floats waiting for a page (contentParser.h's FloatQueue): without PSRAM, those past
// the first few kept on the card.
#include "contentParser.h"
#include "htmlParser.h"
#include <algorithm>

#if !BOARD_PSRAM
namespace {
// A string in the text array: where it begins, and how long.
struct Text {
    uint32_t at = 0, length = 0;
};
// A style: its values as bytes, its strings in the text array.
struct StoredStyle {
    StyleValues values;
    Text floatOffset, snapLength, shapeOutside, shapeMargin;
};
// A page float, as bytes.
struct Record {
    StoredStyle style;
    Text imagePath, basePath;
    ZipFile *zip;
    int defer;
    bool byDefer, box, boxRight;
    int boxWidth, boxHeight, containerLeft, containerRight;
    int pixels;   // its place in the list of pixels drawn ahead, or -1
    int pixelsX, pixelsY;
    // Its box's source, when it has one.
    bool hasSource, hasFirstLetter;
    long long offset, bodyOffset;
    Text reopen;
    int width, elementIndex, textNodeIndex;
    StoredStyle parent, firstLetter;
};
}

struct ContentParser::FloatQueue::Stored {
    // A record is about 1.2 KB (three styles' values): its block keeps one, the queue's first
    // KEPT being held whole beside it.
    BookArray<Record, 1> records{BookArrays::floats};
    BookArray<char, 256> text{BookArrays::floats};
    std::vector<std::shared_ptr<std::vector<unsigned char>>> pixels;

    Text put(const std::string &s)
    {
        Text t{(uint32_t)text.size(), (uint32_t)s.size()};
        for (char c : s) text.push_back(c);
        return t;
    }
    std::string get(Text t) const
    {
        std::string s;
        s.reserve(t.length);
        for (uint32_t i = 0; i < t.length; i++) s += text[t.at + i];
        return s;
    }
    StoredStyle putStyle(const Style &style)
    {
        StoredStyle stored;
        stored.values = style;
        stored.floatOffset = put(style.floatOffset);
        stored.snapLength = put(style.snapLength);
        stored.shapeOutside = put(style.shapeOutside);
        stored.shapeMargin = put(style.shapeMargin);
        return stored;
    }
    void getStyle(const StoredStyle &stored, Style &style) const
    {
        static_cast<StyleValues &>(style) = stored.values;
        style.floatOffset = get(stored.floatOffset);
        style.snapLength = get(stored.snapLength);
        style.shapeOutside = get(stored.shapeOutside);
        style.shapeMargin = get(stored.shapeMargin);
    }
    void push(const PageFloat &f)
    {
        Record r{};
        r.style = putStyle(f.style);
        r.imagePath = put(f.imagePath);
        r.basePath = put(f.basePath);
        r.zip = f.zip;
        r.defer = f.defer;
        r.byDefer = f.byDefer;
        r.box = f.box;
        r.boxRight = f.boxRight;
        r.boxWidth = f.boxWidth;
        r.boxHeight = f.boxHeight;
        r.containerLeft = f.containerLeft;
        r.containerRight = f.containerRight;
        r.pixels = -1;
        if (f.pixels) {
            r.pixels = (int)pixels.size();
            pixels.push_back(f.pixels);
        }
        r.pixelsX = f.pixelsX;
        r.pixelsY = f.pixelsY;
        r.hasSource = f.boxSource != nullptr;
        r.hasFirstLetter = false;
        if (const BoxSource *source = f.boxSource.get()) {
            r.offset = source->offset;
            r.bodyOffset = source->bodyOffset;
            r.reopen = put(source->reopen);
            r.width = source->width;
            r.elementIndex = source->elementIndex;
            r.textNodeIndex = source->textNodeIndex;
            r.parent = putStyle(source->parent);
            if (source->firstLetter) {
                r.hasFirstLetter = true;
                r.firstLetter = putStyle(*source->firstLetter);
            }
        }
        records.push_back(r);
    }
    PageFloat at(size_t i) const
    {
        Record r = records[i];
        PageFloat f{get(r.imagePath), get(r.basePath), r.zip, Style()};
        getStyle(r.style, f.style);
        f.defer = r.defer;
        f.byDefer = r.byDefer;
        f.box = r.box;
        f.boxRight = r.boxRight;
        f.boxWidth = r.boxWidth;
        f.boxHeight = r.boxHeight;
        f.containerLeft = r.containerLeft;
        f.containerRight = r.containerRight;
        if (r.pixels >= 0) f.pixels = pixels[r.pixels];
        f.pixelsX = r.pixelsX;
        f.pixelsY = r.pixelsY;
        if (r.hasSource) {
            auto source = std::make_shared<BoxSource>();
            source->offset = r.offset;
            source->bodyOffset = r.bodyOffset;
            source->reopen = get(r.reopen);
            source->width = r.width;
            source->elementIndex = r.elementIndex;
            source->textNodeIndex = r.textNodeIndex;
            getStyle(r.parent, source->parent);
            if (r.hasFirstLetter) {
                auto letter = std::make_shared<Style>();
                getStyle(r.firstLetter, *letter);
                source->firstLetter = letter;
            }
            f.boxSource = source;
        }
        return f;
    }
};
#endif

ContentParser::FloatQueue::FloatQueue() = default;
ContentParser::FloatQueue::~FloatQueue() = default;
ContentParser::FloatQueue::FloatQueue(FloatQueue &&other) noexcept { swap(other); }
ContentParser::FloatQueue &ContentParser::FloatQueue::operator=(FloatQueue &&other) noexcept
{
    swap(other);
    return *this;
}

ContentParser::FloatQueue::FloatQueue(const FloatQueue &other) { *this = other; }

ContentParser::FloatQueue &ContentParser::FloatQueue::operator=(const FloatQueue &other)
{
    if (this == &other) return *this;
    clear();
    for (size_t i = 0; i < other.size(); i++) push_back(other.get(i));
    return *this;
}

size_t ContentParser::FloatQueue::size() const
{
#if !BOARD_PSRAM
    if (stored) return kept.size() + stored->records.size();
#endif
    return kept.size();
}

void ContentParser::FloatQueue::push_back(const PageFloat &f)
{
    if (!f.byDefer) forRoom++;
#if !BOARD_PSRAM
    if (kept.size() >= KEPT || (stored && stored->records.size())) {
        if (!stored) stored = std::make_unique<Stored>();
        stored->push(f);
        return;
    }
#endif
    kept.push_back(f);
}

ContentParser::PageFloat ContentParser::FloatQueue::get(size_t i) const
{
#if !BOARD_PSRAM
    if (i >= kept.size()) return stored->at(i - kept.size());
#endif
    return kept[i];
}

void ContentParser::FloatQueue::swap(FloatQueue &other) noexcept
{
    kept.swap(other.kept);
    std::swap(forRoom, other.forRoom);
#if !BOARD_PSRAM
    stored.swap(other.stored);
#endif
}

void ContentParser::FloatQueue::clear()
{
    kept.clear();
    forRoom = 0;
#if !BOARD_PSRAM
    stored.reset();
#endif
}

#if !BOARD_PSRAM
namespace {
// A float beside the lines, as bytes: its shape's points are count of the array's from at.
struct Point {
    int x, y;
};
struct SideRecord {
    bool right;
    int x, top, width, bottom, shapeMargin;
    uint32_t at, count;
};
}

struct ContentParser::SideFloats::Stored {
    BookArray<SideRecord, 8> records{BookArrays::floats};
    BookArray<Point, 32> points{BookArrays::floats};

    SideRecord record(const FloatBox &box)
    {
        SideRecord r{box.right, box.x, box.top, box.width, box.bottom, box.shapeMargin, (uint32_t)points.size(),
                     (uint32_t)box.shape.size()};
        for (const auto &point : box.shape) points.push_back({point.first, point.second});
        return r;
    }
    void box(const SideRecord &r, FloatBox &box) const
    {
        box.right = r.right;
        box.x = r.x;
        box.top = r.top;
        box.width = r.width;
        box.bottom = r.bottom;
        box.shapeMargin = r.shapeMargin;
        box.shape.clear();
        for (uint32_t i = 0; i < r.count; i++) {
            Point point = points[r.at + i];
            box.shape.push_back({point.x, point.y});
        }
    }
};

void ContentParser::SideFloats::eachStored(const std::function<bool(FloatBox &)> &f) const
{
    FloatBox box;
    for (size_t i = 0; i < stored->records.size(); i++) {
        SideRecord r = stored->records[i];
        stored->box(r, box);
        FloatBox before = box;
        if (!f(box)) continue;
        // Written back as changed: its points in place when as many, else after the rest.
        SideRecord changed{box.right, box.x, box.top, box.width, box.bottom, box.shapeMargin, r.at, r.count};
        if (box.shape.size() == r.count) {
            for (uint32_t k = 0; k < r.count; k++)
                if (box.shape[k] != before.shape[k]) stored->points.set(r.at + k, {box.shape[k].first, box.shape[k].second});
        } else {
            changed = stored->record(box);
        }
        stored->records.set(i, changed);
    }
}
#endif

ContentParser::SideFloats::SideFloats() = default;
ContentParser::SideFloats::~SideFloats() = default;
ContentParser::SideFloats::SideFloats(SideFloats &&other) noexcept
{
    kept.swap(other.kept);
    std::swap(set, other.set);
#if !BOARD_PSRAM
    stored.swap(other.stored);
#endif
}

ContentParser::SideFloats &ContentParser::SideFloats::operator=(SideFloats &&other) noexcept
{
    kept.swap(other.kept);
    std::swap(set, other.set);
#if !BOARD_PSRAM
    stored.swap(other.stored);
#endif
    return *this;
}

ContentParser::SideFloats::SideFloats(const SideFloats &other) { *this = other; }

ContentParser::SideFloats &ContentParser::SideFloats::operator=(const SideFloats &other)
{
    if (this == &other) return *this;
    clear();
    other.each([&](const FloatBox &box) { push_back(box); });
    set = other.set;
    return *this;
}

size_t ContentParser::SideFloats::size() const
{
#if !BOARD_PSRAM
    if (stored) return kept.size() + stored->records.size();
#endif
    return kept.size();
}

void ContentParser::SideFloats::push_back(const FloatBox &box)
{
    set++;
#if !BOARD_PSRAM
    if (kept.size() >= KEPT || (stored && stored->records.size())) {
        if (!stored) stored = std::make_unique<Stored>();
        stored->records.push_back(stored->record(box));
        return;
    }
#endif
    kept.push_back(box);
}

ContentParser::FloatBox ContentParser::SideFloats::get(size_t i) const
{
#if !BOARD_PSRAM
    if (i >= kept.size()) {
        FloatBox box;
        stored->box(stored->records[i - kept.size()], box);
        return box;
    }
#endif
    return kept[i];
}

void ContentParser::SideFloats::put(size_t i, const FloatBox &box)
{
#if !BOARD_PSRAM
    if (i >= kept.size()) {
        SideRecord r = stored->records[i - kept.size()];
        if (box.shape.size() == r.count) {
            for (uint32_t k = 0; k < r.count; k++) stored->points.set(r.at + k, {box.shape[k].first, box.shape[k].second});
            stored->records.set(i - kept.size(), {box.right, box.x, box.top, box.width, box.bottom, box.shapeMargin, r.at, r.count});
        } else {
            stored->records.set(i - kept.size(), stored->record(box));
        }
        return;
    }
#endif
    kept[i] = box;
}

void ContentParser::SideFloats::passed(int top)
{
    // Dropped in place: done as each line begins, it allocates nothing unless one stored is
    // let go.
    kept.erase(std::remove_if(kept.begin(), kept.end(), [top](const FloatBox &box) { return box.bottom <= top; }),
               kept.end());
#if !BOARD_PSRAM
    if (!stored) return;
    bool any = false;
    for (size_t i = 0; i < stored->records.size() && !any; i++) any = SideRecord(stored->records[i]).bottom <= top;
    if (!any && kept.size() == KEPT) return;
    // The stored ones still beside or below the lines fill the memory first, in order, the
    // rest kept on the card in fresh arrays.
    std::unique_ptr<Stored> from;
    from.swap(stored);
    for (size_t i = 0; i < from->records.size(); i++) {
        SideRecord r = from->records[i];
        if (r.bottom <= top) continue;
        FloatBox box;
        from->box(r, box);
        if (kept.size() < KEPT && !stored) kept.push_back(std::move(box));
        else {
            if (!stored) stored = std::make_unique<Stored>();
            stored->records.push_back(stored->record(box));
        }
    }
#endif
}

void ContentParser::SideFloats::clear()
{
    kept.clear();
    set = 0;
#if !BOARD_PSRAM
    stored.reset();
#endif
}
