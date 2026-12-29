#include <climits>
#include "cacheStats.h"
#include "cachePool.h"
#include "allocation.h"
#include "byteSource.h"
#include "bookFolder.h"
#include "profile.h"
#include "imageHandler.h"
#include <list>
#include "renderer.h"
#include "device.h"
#include "esp_heap_caps.h"  // for heap_caps_get_free_size
#include "esp_timer.h"
#include "frame.h"
#include "ZipFile.h"
#include "cardFolder.h"
#include "pictureSizes.h"
#include <array>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

// The light and dark grays' reflectance, in thousandths of white's, as dithering takes them:
// measured on the panels against black-and-white dither (the console's "graytest"), light
// gray matching 67% white pixels and dark 33%, as the gray frames (Epd::GrayTiming) were
// tuned to give. As fine dither, which is what a picture is,
// black pixels spread less than solid black, so these are the grays' worth in a picture
// rather than their reflectance as large areas. The console's "grayreflect" changes them.
// The grays' reflectances, in thousandths, that pictures are dithered to (the panel tuning's
// ditherLight and ditherDark).
extern const int GRAY_REFLECTANCE_DEFAULT[2] = {670, 330};
int grayReflectance[2] = {670, 330};
// How a picture's values become light (the panel tuning's pictureExponent): 0 takes them as
// sRGB, as a screen shows them; otherwise they are raised to this power, in tenths, as the
// engravings are (make_splash.py's 1.5, chosen by eye on the panels, which show sRGB's
// midtones and shadows darker than a screen does). And how near, in thousandths of white, a
// pixel and the error it carries must both be to a level for it to take that level and carry
// nothing on (pictureDeadZone), so a flat area, a screenshot's window say, is one clean level
// rather than a scatter of two; 0 for none.
// 1.8 and 15 were chosen by eye on the panels (2026-12-11): sRGB's curve (about 2.2) left a
// dark painting murky, and 1.5 blew it out; a dead zone of 4% flattened gradients into bands,
// and none left light specks in dark areas.
extern const int PICTURE_EXPONENT_DEFAULT = 18, PICTURE_DEAD_ZONE_DEFAULT = 15;
int pictureExponent = PICTURE_EXPONENT_DEFAULT;
int pictureDeadZone = PICTURE_DEAD_ZONE_DEFAULT;
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <new>
#include "stb_image.h"
#include "inflater.h"

static const char *TAG = "Image";

// Resampling. Images are resized by a Lanczos filter of three lobes, widened by the
// reduction when shrinking so that every source pixel contributes (as Pillow and
// ImageMagick resize), in linear light, where averaging light is what the eye sees from
// afar; averaging sRGB values darkens fine light detail and lightens fine dark lines. It
// is separable, done a row at a time and then a column at a time, and each output pixel
// keeps its taps' weights, worked out once per axis in 14-bit fixed point.
namespace {

constexpr int WEIGHT_BITS = 14;
constexpr int LINEAR_MAX = 32767;

// The filter's own small buffers (its weights, a source line, a row of sums) in internal
// RAM while there is some to spare, else PSRAM: they are read for every tap, and from PSRAM
// a resize of 600 by 479 pixels to 464 by 370 took 400 ms on the device.
// Without PSRAM, there is only internal RAM: they come from the frame while it is lent to a
// picture's conversion (FrameLoan), else the current pool (allocation.h). A cover shrunk to
// the X3's page holds about 30 KB of them (eight rows of sums, the weights across), which the
// heap beside a book's layout seldom had, so its pictures were left out.
constexpr size_t INTERNAL_SPARE = 64 * 1024;
void *fastAlloc(size_t bytes)
{
    if (!BOARD_PSRAM) {
        if (void *lent = FrameLoan::take(bytes)) return lent;
        return memoryAllocate(bytes);
    }
    void *p = nullptr;
    if (heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) > bytes + INTERNAL_SPARE)
        p = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
}

template <typename T> struct FastAllocator {
    using value_type = T;
    FastAllocator() = default;
    template <typename U> FastAllocator(const FastAllocator<U> &) {}
    T *allocate(size_t n)
    {
        T *p = (T *)fastAlloc(n * sizeof(T));
        if (!p && Memory::release()) p = (T *)fastAlloc(n * sizeof(T));
        if (!p) throw std::bad_alloc();   // as operator new does once nothing more gives way
        return p;
    }
    void deallocate(T *p, size_t)
    {
        if (!FrameLoan::give(p)) memoryFree(p);
    }
    bool operator==(const FastAllocator &) const { return true; }
    bool operator!=(const FastAllocator &) const { return false; }
};
template <typename T> using FastVector = std::vector<T, FastAllocator<T>>;

// The weights are kept in pieces of at most 4 KB, a run of output pixels each: a cover's
// were a single block of 20 to 30 KB for each axis, which a board without PSRAM may not have.
constexpr size_t WEIGHT_PIECE = 4096;

struct Taps {
    int span = 0;              // taps per output pixel, the most any needs
    FastVector<int> first;     // the first source pixel of each output pixel's taps
    FastVector<int> count;     // and how many it has, fewer at the edges
    int perPiece = 1;          // output pixels a piece of weights holds
    std::vector<FastVector<int16_t>> pieces;   // span weights per output pixel, summing to 1 << WEIGHT_BITS
    int16_t *weights(int i) { return &pieces[i / perPiece][(size_t)(i % perPiece) * span]; }
    const int16_t *weights(int i) const { return &pieces[i / perPiece][(size_t)(i % perPiece) * span]; }
};

// In single precision, which the ESP32-S3 has in hardware: its double-precision sin, in
// software, made working out the weights most of a resize's time.
float lanczos3(float x)
{
    x = fabsf(x);
    if (x < 1e-6f) return 1;
    if (x >= 3) return 0;
    float px = (float)M_PI * x;
    return 3 * sinf(px) * sinf(px / 3) / (px * px);
}

// Output pixel i's taps, of a resize from source pixels to target: the first source pixel and
// how many, and, given out (span of them, with w a scratch of as many), their weights.
void lanczosTap(int source, int target, int span, int i, int &first, int &count, int16_t *out, float *w)
{
    float scale = (float)source / target, widen = std::max(scale, 1.0f), support = 3 * widen;
    float center = (i + 0.5f) * scale;
    int lo = std::max(0, (int)floorf(center - support));
    int hi = std::min(source, (int)ceilf(center + support));
    if (hi - lo > span) {
        // Keep the span centered on the pixel when rounding gives one tap too many.
        lo = std::max(0, std::min(lo + (hi - lo - span + 1) / 2, source - span));
        hi = lo + span;
    }
    first = lo;
    count = hi - lo;
    if (!out) return;
    float total = 0;
    for (int j = lo; j < hi; j++) total += w[j - lo] = lanczos3((j + 0.5f - center) / widen);
    int sum = 0, largest = 0;
    for (int j = lo; j < hi; j++) {
        out[j - lo] = (int16_t)lroundf(w[j - lo] / total * (1 << WEIGHT_BITS));
        sum += out[j - lo];
        if (out[j - lo] > out[largest]) largest = j - lo;
    }
    // Rounding must not change the sum, or a flat area would shift gray.
    out[largest] += (1 << WEIGHT_BITS) - sum;
}

int lanczosSpan(int source, int target)
{
    float scale = (float)source / target, support = 3 * std::max(scale, 1.0f);
    return std::min(source, (int)ceilf(support) * 2 + 1);
}

// Every output pixel's taps, with their weights, or (weighted false) only where they lie, the
// weights to be worked out as each is wanted (lanczosTap).
Taps lanczosTaps(int source, int target, bool weighted = true)
{
    Taps taps;
    taps.span = lanczosSpan(source, target);
    taps.first.resize(target);
    taps.count.resize(target);
    if (weighted) {
        taps.perPiece = std::max(1, (int)(WEIGHT_PIECE / (sizeof(int16_t) * taps.span)));
        for (int i = 0; i < target; i += taps.perPiece)
            taps.pieces.emplace_back((size_t)std::min(taps.perPiece, target - i) * taps.span, 0);
    }
    std::vector<float> w(taps.span);
    for (int i = 0; i < target; i++)
        lanczosTap(source, target, taps.span, i, taps.first[i], taps.count[i], weighted ? taps.weights(i) : nullptr, w.data());
    return taps;
}

// sRGB to linear light, and back through a table made by searching the same one, so a gray
// that is not resized comes back unchanged.
// The table is made as the firmware is compiled (GCC evaluates its pow in a constant
// expression), so it is in flash, not built in RAM at the first picture.
constexpr std::array<uint16_t, 256> LINEAR_TABLE = [] {
    std::array<uint16_t, 256> table{};
    for (int v = 0; v < 256; v++) {
        double c = v / 255.0;
        c = c <= 0.04045 ? c / 12.92 : __builtin_pow((c + 0.055) / 1.055, 2.4);
        table[v] = (uint16_t)(c * LINEAR_MAX + 0.5);   // lround, for c not below 0
    }
    return table;
}();
static_assert(LINEAR_TABLE[255] == LINEAR_MAX && LINEAR_TABLE[0] == 0);

const uint16_t *toLinear()
{
    return LINEAR_TABLE.data();
}

uint8_t searchSRGB(int linear)
{
    const uint16_t *table = toLinear();
    int lo = 0, hi = 255;
    while (hi - lo > 1) {
        int mid = (lo + hi) / 2;
        (table[mid] <= linear ? lo : hi) = mid;
    }
    return linear - table[lo] <= table[hi] - linear ? lo : hi;
}

// Every linear value's sRGB value, 32 KB in PSRAM, made once: the search took eight steps
// for each pixel a resize wrote. Null if it cannot be allocated, when each is searched, and
// without PSRAM, where 32 KB is an eighth of the memory.
const uint8_t *srgbValues()
{
    static uint8_t *table;
    static bool tried = !BOARD_PSRAM;
    if (!tried) {
        tried = true;
        table = (uint8_t *)heap_caps_malloc(LINEAR_MAX + 1, MALLOC_CAP_CONTENT);
        if (table) {
            // Walking up the linear table: the nearest of the two values each lies between,
            // as the search finds it.
            const uint16_t *linear = toLinear();
            int lo = 0;
            for (int v = 0; v <= LINEAR_MAX; v++) {
                while (lo < 254 && linear[lo + 1] <= v) lo++;
                table[v] = v - linear[lo] <= linear[lo + 1] - v ? lo : lo + 1;
            }
        }
    }
    return table;
}

uint8_t toSRGB(int linear)
{
    if (linear <= 0) return 0;
    if (linear >= LINEAR_MAX) return 255;
    const uint8_t *table = srgbValues();
    return table ? table[linear] : searchSRGB(linear);
}

void linearizeRow(const uint8_t *source, int width, uint16_t *target)
{
    const uint16_t *linear = toLinear();
    for (int x = 0; x < width; x++) target[x] = linear[source[x]];
}

// Filter a row of linear values to the taps' width. The image stays in linear light, 16 bits
// a pixel, between the two passes: converting each pixel to sRGB and back, as it did, cost a
// search and a lookup for every tap.
void filterRow(const uint16_t *source, uint16_t *target, const Taps &taps)
{
    int count = taps.first.size();
    for (int i = 0; i < count; i++) {
        const int16_t *w = taps.weights(i);
        const uint16_t *s = source + taps.first[i];
        int32_t sum = 0;
        for (int k = 0; k < taps.count[i]; k++) sum += s[k] * w[k];
        sum = (sum + (1 << (WEIGHT_BITS - 1))) >> WEIGHT_BITS;
        target[i] = (uint16_t)std::min(std::max(sum, (int32_t)0), (int32_t)LINEAR_MAX);
    }
}

class RowResampler {
public:
    // Into target, targetW by targetH bytes, or, with target null, each row to output as it is
    // finished; for a survey output, each source row as it is added, not resized.
    RowResampler(int sourceW, int sourceH, int targetW, int targetH, uint8_t *target, RowOutput *output = nullptr);
    ~RowResampler();
    // The next source row: sourceW bytes of sRGB gray.
    void add(const uint8_t *row);
    // Complete the picture should its source have ended early.
    void finish();
    int rows() const { return in; }
    // Whether its output asks the decoder to stop (RowOutput::stopped).
    bool stopped() const { return output && output->stopped(); }
private:
    // Output row i's pixels, made: written to the target, or given to the output.
    void made(int i, uint8_t *pixels);
    uint8_t *rowFor(int i) { return target ? target + (size_t)i * targetW : outRow.get(); }
    int sourceW, sourceH, targetW, targetH;
    uint8_t *target;
    RowOutput *output;
    std::unique_ptr<Taps> across;   // none where the width does not change
    // Down, where the height changes: each output row's taps worked out as they are wanted,
    // not kept for every row (5.9 KB for a cover at the X3's page).
    int downSpan = 0;
    void downTap(int i, int &first, int &count) const
    {
        lanczosTap(sourceH, targetH, downSpan, i, first, count, nullptr, nullptr);
    }
    std::unique_ptr<uint16_t[]> line, filtered;
    std::unique_ptr<uint8_t[]> outRow;    // a row for the output, with no target
    std::vector<FastVector<int32_t>> sums;   // slots rows of targetW, one block each
    // The vertical weights of the rows the slots hold, worked out as each row begins rather
    // than kept for every row (a table of 27 KB for a cover at the X3's page).
    std::vector<FastVector<int16_t>> slotWeights;
    std::vector<float> scratch;
    int slots = 0;
    int in = 0;     // source rows added
    int next = 0;   // the first output row not finished
};

} // namespace

const uint8_t *srgbTable()
{
    return srgbValues();
}

// Resizes a gray picture as its rows arrive, in order, into target, targetW by targetH bytes
// of sRGB gray, without holding the source: each row is filtered to the target's width, then
// added into the few output rows whose vertical taps take it, an output row finished when its
// last tap's row arrives. So a picture of any height costs a few rows of sums (about eight,
// as each output row's taps overlap its neighbors') at the target's width, rather than the
// whole source at that width, which a tall PNG (4000 rows into a 648-pixel column, 5 MB)
// could not have. The sums are the same products the whole-image filter added, so the
// result is the same to the bit. Given an output in place of the target, each row goes there
// once it is finished, so not even the target is held; the rows finish in order, as each
// output row's taps end no earlier than the row's before.
RowResampler::RowResampler(int sourceW, int sourceH, int targetW, int targetH, uint8_t *target, RowOutput *output)
    : sourceW(sourceW), sourceH(sourceH), targetW(targetW), targetH(targetH), target(target), output(output)
{
    if (output && output->survey()) return;   // the source's rows alone
    if (!target) outRow.reset(new uint8_t[targetW]);
    if (targetW != sourceW) {
        across = std::make_unique<Taps>(lanczosTaps(sourceW, targetW));
        line.reset(new uint16_t[sourceW]);
    }
    filtered.reset(new uint16_t[targetW]);
    if (targetH != sourceH) {
        downSpan = lanczosSpan(sourceH, targetH);
        // The output rows taking a source row are consecutive, so a ring of as many slots as
        // the most that take any one holds their sums.
        for (int i = 0, j = 0; i < targetH; i++) {
            int first, count, next, nextCount;
            downTap(i, first, count);
            int end = first + count;
            if (j < i) j = i;
            while (j + 1 < targetH && (downTap(j + 1, next, nextCount), next < end)) j++;
            slots = std::max(slots, j - i + 1);
        }
        sums.resize(slots);
        for (auto &slot : sums) slot.resize(targetW);
        slotWeights.resize(slots);
        for (auto &slot : slotWeights) slot.resize(downSpan);
        scratch.resize(downSpan);
    }
}

RowResampler::~RowResampler() = default;

void RowResampler::made(int i, uint8_t *pixels)
{
    if (!target && output) output->row(i, pixels, targetW);
}

void RowResampler::add(const uint8_t *row)
{
    if (in >= sourceH) return;
    int y = in++;
    if (output && output->survey()) {
        output->source(y, sourceH, row, sourceW);
        return;
    }
    linearizeRow(row, sourceW, across ? line.get() : filtered.get());
    if (across) filterRow(line.get(), filtered.get(), *across);
    if (!downSpan) {
        uint8_t *out = rowFor(y);
        for (int x = 0; x < targetW; x++) out[x] = toSRGB(filtered[x]);
        made(y, out);
        return;
    }
    for (int i = next; i < targetH; i++) {
        int first, count;
        downTap(i, first, count);
        if (first > y) break;
        int k = y - first;
        if (k >= count) continue;
        int32_t *sum = sums[i % slots].data();
        int16_t *weights = slotWeights[i % slots].data();
        if (k == 0) {
            memset(sum, 0, targetW * sizeof(int32_t));
            lanczosTap(sourceH, targetH, downSpan, i, first, count, weights, scratch.data());
        }
        int32_t weight = weights[k];
        for (int x = 0; x < targetW; x++) sum[x] += filtered[x] * weight;
        if (k == count - 1) {
            uint8_t *out = rowFor(i);
            for (int x = 0; x < targetW; x++) out[x] = toSRGB((sum[x] + (1 << (WEIGHT_BITS - 1))) >> WEIGHT_BITS);
            made(i, out);
            if (i == next) next++;
        }
    }
}

void RowResampler::finish()
{
    // A picture that ended early (a damaged file) is black below, as its decoder left it.
    if (in < sourceH) {
        std::unique_ptr<uint8_t[]> black(new uint8_t[sourceW]());
        while (in < sourceH) add(black.get());
    }
}

namespace {

// Resize a whole gray image; null when the result cannot be allocated, even once the caches
// have given way.
uint8_t *resample(const uint8_t *source, int sourceW, int sourceH, int targetW, int targetH)
{
    uint8_t *out = (uint8_t *)memoryAllocate((size_t)targetW * targetH);   // freed with memoryFree
    if (!out) return nullptr;
    auto freeOut = Memory::onUnwind([&] { memoryFree(out); });
    RowResampler resampler(sourceW, sourceH, targetW, targetH, out);
    for (int y = 0; y < sourceH; y++) resampler.add(source + (size_t)y * sourceW);
    return out;
}

} // namespace

struct PNGContext {
    // Takes each row as it is decoded, made as the first row comes: after PNGdec's own rows,
    // its one large block (10 KB for a cover 1,200 pixels wide), are allocated while the heap
    // has a block that large, as the resampler's many small ones would otherwise break it up
    // first. Made by make; null until then, and if it could not be made.
    std::function<std::unique_ptr<RowResampler>()> make;
    std::unique_ptr<RowResampler> resampler;
    int srcW;
    int srcH;

    int hasAlpha;         // a tRNS chunk was read
    uint32_t transparent; // its transparent gray or RGB value, for images without a palette

    uint8_t* row;         // a row at the source's width
    int paletteSize;      // entries of paletteGray made, from the first row, or 0
    uint8_t paletteGray[256]; // each palette entry's pixel as pngPixel gives it
    bool alphaOnly = false;   // each pixel's alpha rather than its gray over white
    bool failed = false;      // a row ran out of memory; the rest are refused (pngLineCallback)
};

static PNGContext* s_pngCtx = nullptr;

static ImageFormat detectFormat(const std::string& path)
{
    auto dot = path.find_last_of('.');
    if (dot == std::string::npos) return ImageFormat::UNKNOWN;

    std::string ext = path.substr(dot + 1);
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);

    if (ext == "jpg" || ext == "jpeg") return ImageFormat::JPEG;
    if (ext == "png")                 return ImageFormat::PNG;

    return ImageFormat::UNKNOWN;
}

// One sample of a row: a field of bits wide at sample index i, most significant bits
// first, as PNG packs samples smaller than a byte; 16-bit samples are big-endian, and give
// their high byte.
static unsigned pngSample(const uint8_t* row, int i, int bits)
{
    switch (bits) {
    case 16: return row[i * 2];
    case 8: return row[i];
    default: {
        int bit = i * bits;
        return (row[bit >> 3] >> (8 - bits - (bit & 7))) & ((1 << bits) - 1);
    }
    }
}

// A pixel's gray level as it shows over white paper: palette entries and their tRNS
// alphas, gray and color samples scaled to 8 bits, alpha channels, and the single
// transparent value tRNS gives gray and color images, as a browser composites them over a
// white page. Line art is often drawn this way, in one color whose alpha is the drawing.
static uint8_t pngPixel(const PNGDRAW* d, const PNGContext* ctx, int x, bool wantAlpha = false)
{
    const uint8_t* row = d->pPixels;
    int bits = d->iBpp;
    auto luma = [](unsigned r, unsigned g, unsigned b) { return (r * 299 + g * 587 + b * 114) / 1000; };
    auto level = [bits](unsigned v) { return bits >= 8 ? v : v * 255 / ((1u << bits) - 1); };
    unsigned gray, alpha = 255;
    switch (d->iPixelType) {
    case PNG_PIXEL_INDEXED: {
        unsigned index = pngSample(row, x, bits);
        const uint8_t* rgb = &d->pPalette[index * 3];
        gray = luma(rgb[0], rgb[1], rgb[2]);
        alpha = d->pPalette[768 + index];
        break;
    }
    case PNG_PIXEL_GRAYSCALE: {
        unsigned v = pngSample(row, x, bits);
        gray = level(v);
        // tRNS gives a 16-bit image's value as its low byte, which is all PNGdec keeps.
        unsigned raw = bits == 16 ? row[x * 2 + 1] : v;
        if (ctx->hasAlpha && raw == (ctx->transparent & 0xff)) alpha = 0;
        break;
    }
    case PNG_PIXEL_TRUECOLOR: {
        unsigned r = pngSample(row, x * 3, bits), g = pngSample(row, x * 3 + 1, bits), b = pngSample(row, x * 3 + 2, bits);
        gray = luma(r, g, b);
        if (ctx->hasAlpha) {
            unsigned key = bits == 16 ? (row[x * 6 + 1] << 16) | (row[x * 6 + 3] << 8) | row[x * 6 + 5] : (r << 16) | (g << 8) | b;
            if (key == ctx->transparent) alpha = 0;
        }
        break;
    }
    case PNG_PIXEL_GRAY_ALPHA:
        gray = pngSample(row, x * 2, bits);
        alpha = pngSample(row, x * 2 + 1, bits);
        break;
    case PNG_PIXEL_TRUECOLOR_ALPHA:
        gray = luma(pngSample(row, x * 4, bits), pngSample(row, x * 4 + 1, bits), pngSample(row, x * 4 + 2, bits));
        alpha = pngSample(row, x * 4 + 3, bits);
        break;
    default:
        return 255;
    }
    if (wantAlpha) return alpha;
    return (gray * alpha + 255 * (255 - alpha) + 127) / 255;
}

// Each row goes to the resampler as it is decoded, so the picture is never held whole.
void pngLineCallbackBody(PNGDRAW* pDraw);
// Called from C, so nothing may be thrown back into it. Nonzero tells PNGdec to go on: every
// row is taken, unless something failed (the resampler could not be made), when it stops.
int pngLineCallback(PNGDRAW* pDraw) noexcept
{
    // Once a row has failed, the rest are refused at once: PNGdec, told to stop, still gives
    // the rows it has inflated, and each tried again (the resampler made anew, failing anew,
    // unwound at about 90 ms on the C3) until the task watchdog fired, 1,339 rows on the X3.
    if (s_pngCtx && s_pngCtx->failed) return 0;
    bool stop = false;   // asked to stop (a press, while a master is made)
    int go = Memory::guarded("pngLineCallback", 0, [&] {
        pngLineCallbackBody(pDraw);
        stop = s_pngCtx && s_pngCtx->resampler && s_pngCtx->resampler->stopped();
        return 1;
    });
    if (!go && s_pngCtx) s_pngCtx->failed = true;   // it threw: out of memory
    return go && !stop;
}

void pngLineCallbackBody(PNGDRAW* pDraw)
{
    PNGContext* ctx = s_pngCtx;
    if (!ctx || pDraw->y >= ctx->srcH) return;
    if (!ctx->resampler) ctx->resampler = ctx->make();
    // The common kinds without the general case's work for each pixel: a palette's entries
    // looked up (a pixel of each made once, through pngPixel), and 8-bit gray or color
    // without transparency.
    const uint8_t* pixels = pDraw->pPixels;
    if (ctx->alphaOnly)
        for (int x = 0; x < ctx->srcW; x++) ctx->row[x] = pngPixel(pDraw, ctx, x, true);
    else if (pDraw->iPixelType == PNG_PIXEL_INDEXED) {
        int entries = 1 << std::min(pDraw->iBpp, 8);
        if (ctx->paletteSize != entries) {
            PNGDRAW one = *pDraw;
            uint8_t sample[1];
            one.pPixels = sample;
            for (int i = 0; i < entries; i++) {
                sample[0] = pDraw->iBpp >= 8 ? i : i << (8 - pDraw->iBpp);
                ctx->paletteGray[i] = pngPixel(&one, ctx, 0);
            }
            ctx->paletteSize = entries;
        }
        if (pDraw->iBpp == 8)
            for (int x = 0; x < ctx->srcW; x++) ctx->row[x] = ctx->paletteGray[pixels[x]];
        else
            for (int x = 0; x < ctx->srcW; x++) ctx->row[x] = ctx->paletteGray[pngSample(pixels, x, pDraw->iBpp)];
    } else if (pDraw->iPixelType == PNG_PIXEL_GRAYSCALE && pDraw->iBpp == 8 && !ctx->hasAlpha)
        memcpy(ctx->row, pixels, ctx->srcW);
    else if (pDraw->iPixelType == PNG_PIXEL_TRUECOLOR && pDraw->iBpp == 8 && !ctx->hasAlpha)
        for (int x = 0; x < ctx->srcW; x++, pixels += 3)
            ctx->row[x] = (pixels[0] * 299 + pixels[1] * 587 + pixels[2] * 114) / 1000;
    else
        for (int x = 0; x < ctx->srcW; x++) ctx->row[x] = pngPixel(pDraw, ctx, x);
    ctx->resampler->add(ctx->row);
}


struct MemJpeg {
    const uint8_t* data;
    size_t size;
    size_t offset;
};

struct OutCtx {
    std::vector<uint8_t>* out;  // grayscale 0–255
    int img_w;
    int img_h;
};

struct JpegContext {
    MemJpeg src;
    OutCtx out;
};

// JPEGDEC draws a strip of blocks at a time, left to right; each strip is gathered at the
// decoded width and its rows given to the resampler once its last block arrives, so the
// decoded picture is never held whole. Each of the strip's rows is a block of its own, as a
// whole strip of a cover (16 rows of 1500) was 24 KB in one.
struct JpegDecodeContext {
    RowResampler* resampler;
    std::vector<std::vector<uint8_t>> strip;   // rows of width, as many as a strip has
    int width;
    int height;
};

static int jpegDrawCallbackBody(JPEGDRAW* pDraw);
// Called from C, so nothing may be thrown back into it.
static int jpegDrawCallback(JPEGDRAW* pDraw) noexcept
{
    return Memory::guarded("jpegDrawCallback", (int)(0), [&] { return jpegDrawCallbackBody(pDraw); });
}

static int jpegDrawCallbackBody(JPEGDRAW* pDraw)
{
    if (!pDraw || !pDraw->pPixels || !pDraw->pUser || pDraw->iBpp != 8) {
        return 0; // Abort decoding
    }
    auto* ctx = static_cast<JpegDecodeContext*>(pDraw->pUser);
    auto* src = reinterpret_cast<const uint8_t*>(pDraw->pPixels);
    const int x = pDraw->x, rows = pDraw->iHeight;
    if (x < 0 || x >= ctx->width || rows <= 0) return 1;
    if (ctx->strip.size() < (size_t)rows) ctx->strip.resize(rows);
    for (auto &line : ctx->strip)
        if (line.size() < (size_t)ctx->width) line.resize(ctx->width);
    // iWidth is the source row stride; iWidthUsed the block's valid width, smaller at the
    // right edge.
    const int used = std::min(pDraw->iWidthUsed, ctx->width - x);
    for (int y = 0; y < rows; ++y)
        memcpy(&ctx->strip[y][x], src + (size_t)y * pDraw->iWidth, used);
    if (x + used < ctx->width) return 1;   // more of the strip to come
    // Rows JPEGDEC skipped (a damaged picture) are black, as the buffer it drew into was.
    std::vector<uint8_t> black;
    while (ctx->resampler->rows() < pDraw->y) {
        black.resize(ctx->width);
        ctx->resampler->add(black.data());
    }
    for (int y = 0; y < rows && pDraw->y + y < ctx->height; ++y)
        if (pDraw->y + y >= ctx->resampler->rows()) ctx->resampler->add(ctx->strip[y].data());
    return ctx->resampler->stopped() ? 0 : 1; // Continue decoding, unless asked to stop
}

Image::Image(std::string imagePath, std::string basePath)
: imagePath(std::move(imagePath)), basePath(std::move(basePath))
{}

unsigned int Image::in_func(JDEC* jd, uint8_t* buf, unsigned int len) {
    auto* wrapper = static_cast<JpegContext*>(jd->device);
    auto* src = &wrapper->src;

    if (buf) {
        if (src->offset + len > src->size) len = src->size - src->offset;
        memcpy(buf, src->data + src->offset, len);
        src->offset += len;
        return len;
    } else {
        src->offset += len;
        if (src->offset > src->size) src->offset = src->size;
        return len;
    }
}

int Image::out_func(JDEC* jd, void* bitmap, JRECT* rect) {
    auto* wrapper = static_cast<JpegContext*>(jd->device);
    auto* ctx = &wrapper->out;
    auto* src = static_cast<uint8_t*>(bitmap);

    int bw = rect->right - rect->left + 1;
    int bh = rect->bottom - rect->top + 1;

    for (int y = 0; y < bh; y++) {
        for (int x = 0; x < bw; x++) {
            uint8_t r = src[3 * (y * bw + x) + 0];
            uint8_t g = src[3 * (y * bw + x) + 1];
            uint8_t b = src[3 * (y * bw + x) + 2];
            uint8_t gray = (r * 299 + g * 587 + b * 114) / 1000;

            int px = rect->left + x;
            int py = rect->top + y;
            (*ctx->out)[py * ctx->img_w + px] = gray;
        }
    }
    return 1; // success
}

// A picture's size from its first bytes, read as they arrive: a PNG's from its IHDR chunk,
// 24 bytes in, and a JPEG's from its frame header (SOFn, baseline or progressive), its
// markers' segments before it skipped by their lengths, so an Exif block costs nothing to
// pass. Done once the size is known, failed if the bytes are not the format's.
struct ImageGeometry {
    ImageFormat format;
    int width = 0, height = 0;
    bool done = false, failed = false;
    uint8_t head[24];
    size_t got = 0;           // bytes of head (a PNG's) or of a JPEG segment's fields read
    enum { SIGNATURE, FILL, MARKER, LENGTH, SKIP, FRAME } state = SIGNATURE;
    uint32_t left = 0;        // bytes of the segment still to skip or read
    uint8_t field[7];

    explicit ImageGeometry(ImageFormat f) : format(f) {}

    // Take the next n bytes; returns false once nothing more is needed.
    bool feed(const uint8_t *p, size_t n)
    {
        for (size_t i = 0; i < n && !done && !failed; i++) take(p[i]);
        return !done && !failed;
    }

    void take(uint8_t c)
    {
        if (format == ImageFormat::PNG) {
            head[got++] = c;
            if (got < 24) return;
            static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
            if (memcmp(head, signature, 8) != 0 || memcmp(head + 12, "IHDR", 4) != 0) { failed = true; return; }
            width = (head[16] << 24) | (head[17] << 16) | (head[18] << 8) | head[19];
            height = (head[20] << 24) | (head[21] << 16) | (head[22] << 8) | head[23];
            done = true;
            return;
        }
        switch (state) {
        case SIGNATURE:   // FF D8
            head[got++] = c;
            if (got == 2) {
                if (head[0] != 0xFF || head[1] != 0xD8) failed = true;
                state = FILL;
            }
            return;
        case FILL:        // the next marker's FF
            if (c != 0xFF) { failed = true; return; }
            state = MARKER;
            return;
        case MARKER:
            if (c == 0xFF) return;   // fill bytes before the marker
            // Markers without a segment: restarts, TEM, and SOI.
            if ((c >= 0xD0 && c <= 0xD8) || c == 0x01) { state = FILL; return; }
            if (c == 0xD9 || c == 0xDA) { failed = true; return; }   // the image ended or its scan began first
            // SOF0 to SOF15, other than DHT (C4), JPG (C8), and DAC (CC)
            field[0] = (c >= 0xC0 && c <= 0xCF && c != 0xC4 && c != 0xC8 && c != 0xCC);
            got = 0;
            state = LENGTH;
            return;
        case LENGTH:
            head[got++] = c;
            if (got < 2) return;
            left = ((head[0] << 8) | head[1]) - 2;
            got = 0;
            state = field[0] ? FRAME : SKIP;
            if (state == SKIP && left == 0) state = FILL;
            return;
        case SKIP:
            if (--left == 0) state = FILL;
            return;
        case FRAME:       // precision, height, width
            field[1 + got++] = c;
            if (got < 5) return;
            height = (field[2] << 8) | field[3];
            width = (field[4] << 8) | field[5];
            done = true;
            return;
        }
    }
};

// Pictures' headers read, for their sizes: each a zip entry opened and inflated.
static CacheStats::Counter headerStats("picture headers");

void Image::prepare()
{
    format = detectFormat(imagePath);
    if (format != ImageFormat::JPEG && format != ImageFormat::PNG) {
        ESP_LOGE(TAG, "Unsupported image format: %s", imagePath.c_str());
        return;
    }
    // A picture of the book being read has its size from the book's table (pictureSizes.h).
    if (!basePath.empty()) {
        int width, height;
        switch (PictureSizes::shared().find(basePath, imagePath, width, height)) {
        case PictureSizes::FOUND:
            headerStats.hit();
            if (width > 0 && height > 0) {
                imageWidth = width;
                imageHeight = height;
            }
            return;
        case PictureSizes::MISSING:
            ESP_LOGW(TAG, "%s is not in the book's manifest, so it is left out", imagePath.c_str());
            return;
        case PictureSizes::NO_TABLE:
            break;
        }
    }
    readSize();
}

void Image::readSize()
{
    headerStats.miss();
    format = detectFormat(imagePath);
    if (format != ImageFormat::JPEG && format != ImageFormat::PNG) return;
    ProfileSpan span(PROFILE_IMAGE_SIZE);
    ImageGeometry geometry(format);
    if (basePath.empty()) {
        FILE *file = fopen(imagePath.c_str(), "rb");
        auto unwind_file = Memory::onUnwind([&] { if (file) fclose(file); });
        if (!file) return;
        uint8_t chunk[512];
        size_t n;
        while ((n = fread(chunk, 1, sizeof chunk, file)) > 0 && geometry.feed(chunk, n)) {}
        Memory::released(file, fclose);
    } else {
        if (zip == nullptr) {
            zipOwned = true;
            zip = new ZipFile(basePath.c_str());
        }
        // Stopped by the callback once the size is known, which extract_to reports as failing.
        zip->clear_error();
        zip->extract_to(imagePath.c_str(), [&](size_t, const uint8_t *data, size_t n) { return geometry.feed(data, n); });
        // Not read for want of memory: the layout runs out of memory, as it does when its own
        // allocations fail, rather than going on with the picture at no size (What If?'s, at
        // 252 KB in the X3's simulator), which counted the chapter's pages wrongly and left its
        // pictures blank.
        if (!geometry.done && zip->ran_out_of_memory()) throw std::bad_alloc();
    }
    if (!geometry.done || geometry.width <= 0 || geometry.height <= 0 || geometry.width > 10000 || geometry.height > 10000) {
        ESP_LOGE(TAG, "No size read from %s", imagePath.c_str());
        return;
    }
    imageWidth = geometry.width;
    imageHeight = geometry.height;
    ESP_LOGI(TAG, "%s dimensions: %dx%d", format == ImageFormat::JPEG ? "JPEG" : "PNG", imageWidth, imageHeight);
}


uint8_t *Image::rowTarget(int width, int height)
{
    if (rowOutput) return nullptr;
    imageData.resize((size_t)width * height);
    return imageData.data();
}

void Image::decodeAndScale(int targetW, int targetH)
{
    ProfileSpan span(PROFILE_IMAGE);
    try {
        decodeAndScaleUnguarded(targetW, targetH);
    } catch (const std::bad_alloc &) {
        Memory::report(imagePath.c_str(), "out of memory; the picture is left out");
        std::vector<uint8_t>().swap(imageData);
    }
}

void Image::decodeAndScaleUnguarded(int targetW, int targetH)
{
    format = detectFormat(imagePath);
    // A compiled book's picture (or a shape's alpha) from its master, but for a survey, whose
    // rows are the decoder's own.
    if (forcedShift < 0 && !(rowOutput && rowOutput->survey()) && fromMaster(targetW, targetH)) return;
    switch (format) {
        case ImageFormat::JPEG:
            decodeJPEGAndScale(targetW, targetH);
            break;

        case ImageFormat::PNG:
            decodePNGAndScale(targetW, targetH);
            break;

        default:
            ESP_LOGE(TAG, "Unsupported image format");
    }
}


// stb_image's reading of a JPEG, rows given to the resampler as they are made.
struct StbRows {
    ByteSource *source;
    Image *image;
    int targetW, targetH;
    std::unique_ptr<RowResampler> resampler;
    bool failed = false;   // a read that gave nothing before the file's end
};

static int stbRead(void *user, char *data, int size)
{
    auto *rows = static_cast<StbRows *>(user);
    size_t got = rows->source->read(reinterpret_cast<uint8_t *>(data), size);
    if (!got && size > 0) rows->failed = true;
    return (int)got;
}
static void stbSkip(void *user, int n)
{
    ByteSource *s = static_cast<StbRows *>(user)->source;
    s->seek(s->tell() + n);
}
// At the end too once a read failed: a source whose inflating ran out of memory reads
// nothing more, short of its end, and stb_image looked for a JPEG's next marker forever.
static int stbEof(void *user)
{
    auto *rows = static_cast<StbRows *>(user);
    return rows->failed || rows->source->tell() >= rows->source->size();
}
static int stbRewind(void *user)
{
    auto *rows = static_cast<StbRows *>(user);
    rows->failed = false;   // read again from its start
    return rows->source->seek(0);
}

// stb_image decodes within this many bytes. Every picture of both corpora fits in one pass at
// the reduction its page needs; a larger one is decoded in stripes, the file read again for
// each. Without PSRAM, a budget its heap can give, in more passes.
static const size_t STB_BUDGET = BOARD_PSRAM ? 2 << 20 : 32 * 1024;

static const stbi_diptyx_rows stbIo = {
    stbRead, stbSkip, stbEof, stbRewind,
    [](void *user, int width, int height, int shift, int passes) -> int {
        // Called from C, so nothing may be thrown through it.
        auto *rows = static_cast<StbRows *>(user);
        try {
            Image *image = rows->image;
            uint8_t *target = nullptr;
            if (!image->rowOutput) {
                image->imageData.assign((size_t)rows->targetW * rows->targetH, 0);
                target = image->imageData.data();
            }
            rows->resampler = std::make_unique<RowResampler>(width, height, rows->targetW, rows->targetH, target,
                                                             image->rowOutput);
        } catch (const std::bad_alloc &) {
            return 0;
        }
        ESP_LOGI(TAG, "JPEG decoded by stb_image at 1/%d, %dx%d, in %d pass%s", 1 << shift, width, height,
                 passes, passes == 1 ? "" : "es");
        return 1;
    },
    [](void *user, const unsigned char *gray, int) -> int {
        RowResampler &resampler = *static_cast<StbRows *>(user)->resampler;
        resampler.add(gray);
        return resampler.stopped() ? 0 : 1;
    },
};

// Decode a JPEG with stb_image, as gray and reduced by 1 << shift, its rows resized to the
// target as they come (stbi_diptyx_jpeg_rows), so that neither the picture nor all of a
// progressive one's coefficients are ever held.
// A JPEG's frame header, read by walking its markers to the frame (SOF0, 1, or 2), as
// stb_image's header reading finds it and judges it (stbi__decode_jpeg_header), and which
// components its gray rows need (stbi__diptyx_choose's rule: all of an RGB or untransformed
// CMYK picture's, the K of a YCCK one, else the first). stb's header reading made its whole
// decoder (18 KB in one piece) to read these few bytes, and so, without PSRAM, a picture's
// master often could not be made while a chapter was compiled.
static bool jpegHeader(ByteSource &source, stbi_diptyx_jpeg_info &info)
{
    const int MOST = 8192;   // stb_image.c's STBI_MAX_DIMENSIONS, which decodes the rest
    auto byte = [&](int &v) {
        uint8_t b;
        if (source.read(&b, 1) != 1) return false;
        v = b;
        return true;
    };
    auto word = [&](int &v) {
        int hi, lo;
        if (!byte(hi) || !byte(lo)) return false;
        v = hi << 8 | lo;
        return true;
    };
    int c, m;
    if (!source.seek(0) || !byte(c) || !byte(m) || c != 0xFF || m != 0xD8) return false;
    bool jfif = false;
    int transform = -1;
    for (;;) {
        // A marker: fill bytes of 0xFF before its code.
        if (!byte(c)) return false;
        if (c != 0xFF) continue;   // padding between segments, as stb_image passes over it
        do {
            if (!byte(m)) return false;
        } while (m == 0xFF);
        if (m == 0x00 || m == 0x01 || (m >= 0xD0 && m <= 0xD8)) continue;   // markers with no segment
        if (m == 0xD9) return false;   // the end, before a frame
        int length;
        if (!word(length) || length < 2) return false;
        size_t next = source.tell() + (size_t)(length - 2);
        if (m == 0xC0 || m == 0xC1 || m == 0xC2) {
            int precision, n;
            if (!byte(precision) || !word(info.height) || !word(info.width) || !byte(n)) return false;
            if (precision != 8 || info.height == 0 || info.width == 0 || info.width > MOST || info.height > MOST ||
                (n != 1 && n != 3 && n != 4) || length != 8 + 3 * n)
                return false;
            info.progressive = m == 0xC2;
            info.components = n;
            int rgb = 0, hMax = 0, vMax = 0;
            for (int i = 0; i < n; i++) {
                int id, q, tq;
                if (!byte(id) || !byte(q) || !byte(tq)) return false;
                if (n == 3 && id == "RGB"[i]) rgb++;
                info.h[i] = q >> 4;
                info.v[i] = q & 15;
                if (info.h[i] < 1 || info.h[i] > 4 || info.v[i] < 1 || info.v[i] > 4 || tq > 3) return false;
                hMax = std::max(hMax, info.h[i]);
                vMax = std::max(vMax, info.v[i]);
            }
            for (int i = 0; i < n; i++)
                if (hMax % info.h[i] || vMax % info.v[i]) return false;
            bool isRgb = n == 3 && (rgb == 3 || (transform == 0 && !jfif));
            if (isRgb || (n == 4 && transform == 0)) info.used = (1 << n) - 1;
            else if (n == 4 && transform == 2) info.used = 1 | 1 << 3;
            else info.used = 1;
            return true;
        }
        if (m == 0xE0 && length >= 2 + 5) {
            char tag[5];
            if (source.read(reinterpret_cast<uint8_t *>(tag), 5) != 5) return false;
            if (memcmp(tag, "JFIF", 5) == 0) jfif = true;
        } else if (m == 0xEE && length >= 2 + 12) {
            char tag[12];
            if (source.read(reinterpret_cast<uint8_t *>(tag), 12) != 12) return false;
            if (memcmp(tag, "Adobe", 6) == 0) transform = (uint8_t)tag[11];
        }
        if (!source.seek(next)) return false;
    }
}

bool Image::decodeWithStb(ByteSource &source, int shift, int targetW, int targetH)
{
    StbRows rows{&source, this, targetW, targetH, nullptr};
    // Short of memory whether stb_image was refused ("outofmem") or the rows' resampler was,
    // which stops it as its caller ("stopped"): an allocation failed meanwhile, as
    // writeMaster tells them.
    const uint32_t failuresBefore = Memory::failures();
    if (!stbi_diptyx_jpeg_rows(&stbIo, &rows, shift, STB_BUDGET)) {
        if (!strcmp(stbi_failure_reason(), "outofmem") || Memory::failures() != failuresBefore) decoderShort = true;
        ESP_LOGE(TAG, "JPEG decode failed, leaving the picture out: %s", stbi_failure_reason());
        std::vector<uint8_t>().swap(imageData);
        imageWidth = imageHeight = 0;
        return false;
    }
    rows.resampler->finish();
    imageWidth = targetW;
    imageHeight = targetH;
    return true;
}

void Image::decodeJPEGAndScale(int targetW, int targetH)
{
    // ---------- Open the JPEG, read in pieces as it decodes ----------
    std::unique_ptr<ByteSource> source;
    if (!basePath.empty() && zip == nullptr) {
        zipOwned = true;
        zip = new ZipFile(basePath.c_str());
    }
    source = ByteSource::open(basePath.empty() ? nullptr : zip, imagePath);
    if (!source || source->size() == 0 || source->size() > static_cast<size_t>(INT_MAX)) {
        ESP_LOGE(TAG, "Could not open JPEG: %s", imagePath.c_str());
        return;
    }
    // JPEGDEC decodes baseline pictures fastest, but draws only the first scan of a
    // progressive one, at an eighth of its size, and makes gray only of a first component
    // that is luminance, sampled at most twice as finely as the others; an RGB picture came
    // out as its red, and a CMYK one as noise. stb_image decodes the rest (decodeWithStb),
    // reduced as JPEGDEC would reduce them. A picture neither can decode is left out.
    stbi_diptyx_jpeg_info info{};
    if (!jpegHeader(*source, info)) {
        ESP_LOGE(TAG, "Could not read JPEG %s: its frame header could not be read, or names a kind not decoded", imagePath.c_str());
        return;
    }
    bool luminance = info.components == 1 ||
                     (info.used == 1 && info.h[0] <= 2 && info.v[0] <= 2 &&
                      std::all_of(info.h + 1, info.h + info.components, [](int h) { return h == 1; }) &&
                      std::all_of(info.v + 1, info.v + info.components, [](int v) { return v == 1; }));
    int stbShift = 0;
    while (stbShift < 3 && (info.width >> (stbShift + 1)) >= targetW && (info.height >> (stbShift + 1)) >= targetH) stbShift++;
    if (forcedShift >= 0) stbShift = forcedShift;   // a master's level (writeMaster)
    if (info.progressive || !luminance) {
        decodeWithStb(*source, stbShift, targetW, targetH);
        return;
    }
    // The decoder's state (17 KB) in the heap: a picture in a page is decoded deep in its
    // chapter's layout, where the X3's main task has far less stack than that to spare.
    auto decoder = std::make_unique<JPEGDEC>();
    JPEGDEC &jpeg = *decoder;
    if (!source->seek(0) ||
        !jpeg.open(reinterpret_cast<const char *>(source.get()), ByteSource::decoderOpen, ByteSource::decoderClose,
                   ByteSource::decoderRead<JPEGFILE>, ByteSource::decoderSeek<JPEGFILE>, jpegDrawCallback)) {
        // One it cannot open (Mona Lisa Overdrive's cover, a baseline picture whose Huffman
        // tables it refuses, after 24 KB of Photoshop's and XMP's segments) is given to
        // stb_image, as one it cannot draw is.
        ESP_LOGW(TAG, "JPEGDEC open failed: %d; decoding %s with stb_image", jpeg.getLastError(), imagePath.c_str());
        decoder.reset();
        if (source->seek(0)) decodeWithStb(*source, stbShift, targetW, targetH);
        return;
    }
    // Must be set AFTER openRAM().
    jpeg.setPixelType(EIGHT_BIT_GRAYSCALE);

    const int srcW = jpeg.getWidth();
    const int srcH = jpeg.getHeight();

    // ---------- Choose decoder scale ----------
    // JPEGDEC uses option flags 0, 2, 4 and 8 for
    // full, half, quarter and eighth resolution.
    int scale = 0;

    while (scale < 3 &&
           (srcW >> (scale + 1)) >= targetW &&
           (srcH >> (scale + 1)) >= targetH) {
        scale++;
    }
    if (forcedShift >= 0) scale = forcedShift;   // a master's level (writeMaster)

    const int divisor = 1 << scale;
    const int decodeOptions = (scale == 0) ? 0 : divisor;

    // Account for partial blocks at the image edges.
    const int outW = (srcW + divisor - 1) / divisor;
    const int outH = (srcH + divisor - 1) / divisor;

    if (outW <= 0 || outH <= 0 || outW > 10000 || outH > 10000) {
        ESP_LOGE(TAG, "Invalid JPEG decode size %dx%d", outW, outH);
        jpeg.close();
        return;
    }

    // ---------- Decode, resized as the rows arrive ----------
    RowResampler resampler(outW, outH, targetW, targetH, rowTarget(targetW, targetH), rowOutput);
    JpegDecodeContext ctx { &resampler, {}, outW, outH };
    jpeg.setUserPointer(&ctx);
    const int result = jpeg.decode(0, 0, decodeOptions);
    const int error = jpeg.getLastError();
    jpeg.close();

    if (!result) {
        ESP_LOGE(TAG, "JPEG decode failed: %d", error);
        std::vector<uint8_t>().swap(imageData);
        return;
    }
    resampler.finish();
    imageWidth = targetW;
    imageHeight = targetH;
    ESP_LOGI(TAG, "JPEG decoded %dx%d at 1/%d into %dx%d", srcW, srcH, divisor, targetW, targetH);
}

// void Image::decodeJPEGAndScale(int targetW, int targetH)
// {
//     constexpr size_t WORK_BUF_SIZE = 64000;
//     static uint8_t work_buf[WORK_BUF_SIZE];

//     JDEC jd;
//     JRESULT res;

//     char* data = nullptr;
//     size_t size = 0;

//     // ---------- Load JPEG ----------
//     if (basePath.empty()) {
//         FILE* file = fopen(imagePath.c_str(), "rb");
//         if (!file) {
//             ESP_LOGE(TAG, "Could not open JPEG: %s", imagePath.c_str());
//             return;
//         }

//         fseek(file, 0, SEEK_END);
//         size = ftell(file);
//         fseek(file, 0, SEEK_SET);

//         data = (char*)malloc(size);
//         if (!data) {
//             ESP_LOGE(TAG, "JPEG malloc failed (%zu bytes)", size);
//             fclose(file);
//             return;
//         }

//         fread(data, 1, size, file);
//         fclose(file);
//     } else {
//         ZipFile zip(basePath.c_str());
//         data = (char*)zip.read_file_to_memory(imagePath.c_str(), &size);
//         if (!data) {
//             ESP_LOGE(TAG, "JPEG read from zip failed");
//             return;
//         }
//     }

//     std::vector<uint8_t> decodeBuffer;

//     JpegContext ctx {
//         { reinterpret_cast<const uint8_t*>(data), size, 0 },
//         { &decodeBuffer, 0, 0 }
//     };

//     // ---------- Prepare ----------
//     res = jd_prepare(&jd, in_func, work_buf, WORK_BUF_SIZE, &ctx);
//     if (res != JDR_OK) {
//         ESP_LOGE(TAG, "JPEG prepare failed: %d", res);
//         free(data);
//         return;
//     }

//     int srcW = jd.width;
//     int srcH = jd.height;

//     // ---------- Choose TJpgDec scale ----------
//     int scale = 0;
//     while (scale < 3 &&
//            (srcW >> (scale + 1)) >= targetW &&
//            (srcH >> (scale + 1)) >= targetH) {
//         scale++;
//     }

//     int outW = srcW >> scale;
//     int outH = srcH >> scale;

//     if (outW <= 0 || outH <= 0 ||
//         outW > 10000 || outH > 10000 ||
//         (size_t)outW * outH > 4'000'000) {
//         ESP_LOGE(TAG, "Invalid JPEG decode size %dx%d", outW, outH);
//         free(data);
//         return;
//     }

//     // ---------- Allocate output ----------
//     decodeBuffer.resize(outW * outH);
//     ctx.out.img_w = outW;
//     ctx.out.img_h = outH;

//     // ---------- Decode ----------
//     res = jd_decomp(&jd, out_func, scale);
//     free(data);

//     if (res != JDR_OK) {
//         ESP_LOGE(TAG, "JPEG decode failed: %d", res);
//         return;
//     }

//     imageWidth  = outW;
//     imageHeight = outH;
//     imageData.swap(decodeBuffer);

//     // ---------- Optional final resize ----------
//     if (imageWidth != targetW || imageHeight != targetH) {
//         scaleImage(targetW, targetH);
//     }

//     ESP_LOGI(TAG, "JPEG decoded %dx%d (scale=%d)", imageWidth, imageHeight, scale);
// }


// A PNG that PNGdec does not decode, its rows given to the resampler in order: one of 16-bit
// samples (PNGdec drew them blank), its rows as they are unfiltered; or an Adam7 interlaced
// one, in bands: the passes spread each row's pixels through the whole stream, so the stream
// is inflated once for each band of rows, each pass's pixels in the band taken, as pngPixel
// makes them, as they are unfiltered. It holds the band, two scanlines, and the inflater:
// about BAND_BYTES and 40 KB however large the picture. (stb_image decoded an interlaced one
// whole, three bytes a pixel and the file, which a board without PSRAM never had.) With
// PSRAM the band is the whole picture, inflated once. Whether it was decoded; false for a
// malformed file.
namespace {
struct OwnPng {
    static constexpr size_t BAND_BYTES = 8 * 1024;
    ByteSource &source;
    PNGContext &ctx;
    int width = 0, height = 0, depth = 0, colorType = 0;
    bool interlaced = false;
    uint8_t palette[1024];   // as PNGdec gives it: 256 RGB entries, then each one's alpha
    size_t firstChunk = 8;   // past the signature

    OwnPng(ByteSource &source, PNGContext &ctx) : source(source), ctx(ctx)
    {
        memset(palette, 0, 768);
        memset(palette + 768, 255, 256);
    }

    static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

    int channels() const { return colorType == 0 ? 1 : colorType == 2 ? 3 : colorType == 3 ? 1 : colorType == 4 ? 2 : 4; }
    int bitsPerPixel() const { return channels() * depth; }

    // IHDR, PLTE, and tRNS, read before the image data.
    bool header()
    {
        uint8_t chunk[8];
        size_t at = firstChunk;
        for (;;) {
            if (!source.seek(at) || source.read(chunk, 8) != 8) return false;
            uint32_t length = be32(chunk);
            if (memcmp(chunk + 4, "IDAT", 4) == 0 || memcmp(chunk + 4, "IEND", 4) == 0) return width > 0;
            if (memcmp(chunk + 4, "IHDR", 4) == 0) {
                uint8_t h[13];
                if (length != 13 || source.read(h, 13) != 13) return false;
                width = (int)be32(h);
                height = (int)be32(h + 4);
                depth = h[8];
                colorType = h[9];
                if (width <= 0 || height <= 0 || h[10] != 0 || h[11] != 0 || h[12] > 1) return false;
                interlaced = h[12] == 1;
                bool depthOk = depth == 8 || depth == 16 || (depth < 8 && (colorType == 0 || colorType == 3) &&
                                                             (depth == 1 || depth == 2 || depth == 4));
                if (!depthOk || colorType == 1 || colorType == 5 || colorType > 6 || (colorType == 3 && depth == 16)) return false;
            } else if (memcmp(chunk + 4, "PLTE", 4) == 0) {
                size_t n = std::min<size_t>(length, 768);
                if (source.read(palette, n) != n) return false;
            } else if (memcmp(chunk + 4, "tRNS", 4) == 0) {
                // As PNGdec reads it: palette alphas, else the transparent value's low bytes.
                uint8_t t[256];
                size_t n = std::min<size_t>(length, 256);
                if (source.read(t, n) != n) return false;
                ctx.hasAlpha = 1;
                if (colorType == 3) memcpy(palette + 768, t, n);
                else if (colorType == 0 && n >= 2) ctx.transparent = t[1];
                else if (colorType == 2 && n >= 6) ctx.transparent = (uint32_t)t[1] << 16 | t[3] << 8 | t[5];
            }
            at += 12 + (size_t)length;
        }
    }

    // The image data's bytes, through its IDAT chunks in turn, from the first.
    struct Data {
        OwnPng &png;
        size_t at = 0, left = 0;   // the chunk's next byte, and its bytes not yet read
        bool ended = false;
        explicit Data(OwnPng &png) : png(png) { at = png.firstChunk; }
        size_t read(uint8_t *into, size_t n)
        {
            while (!left && !ended) {
                uint8_t chunk[8];
                if (!png.source.seek(at) || png.source.read(chunk, 8) != 8) { ended = true; break; }
                uint32_t length = be32(chunk);
                bool data = memcmp(chunk + 4, "IDAT", 4) == 0;
                if (memcmp(chunk + 4, "IEND", 4) == 0) { ended = true; break; }
                if (data) left = length, at += 8;
                else at += 12 + (size_t)length;
            }
            if (!left) return 0;
            n = std::min(n, left);
            if (!png.source.seek(at)) { ended = true; return 0; }
            n = png.source.read(into, n);
            at += n, left -= n;
            if (!left) at += 4;   // past the chunk's CRC
            return n;
        }
    };

    static int paeth(int a, int b, int c)
    {
        int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
        return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
    }

    // Inflate the stream, putting each pixel of rows from to to into band, and, not
    // interlaced, each row to the resampler as it comes; false if it is malformed.
    bool run(Inflater *inflater, int from, int to, uint8_t *band, uint8_t *line, uint8_t *previous, RowResampler &resampler)
    {
        static const int adam7[4][7] = {{0, 4, 0, 2, 0, 1, 0}, {0, 0, 4, 0, 2, 0, 1}, {8, 8, 4, 4, 2, 2, 1}, {8, 8, 8, 4, 4, 2, 2}};
        static const int whole[4][1] = {{0}, {0}, {1}, {1}};
        const int *startX = interlaced ? adam7[0] : whole[0], *startY = interlaced ? adam7[1] : whole[1];
        const int *stepX = interlaced ? adam7[2] : whole[2], *stepY = interlaced ? adam7[3] : whole[3];
        int passes = interlaced ? 7 : 1;
        inflaterReset(inflater, 1);
        Data data(*this);
        uint8_t input[512];
        const uint8_t *in = input;
        size_t inLength = 0;
        int bytesPerPixel = std::max(1, bitsPerPixel() / 8);
        PNGDRAW draw = {};
        draw.iPixelType = colorType;
        draw.iBpp = depth;
        draw.pPalette = palette;
        draw.pPixels = line + 1;
        for (int pass = 0; pass < passes; pass++) {
            int passWidth = (width - startX[pass] + stepX[pass] - 1) / stepX[pass];
            int passHeight = (height - startY[pass] + stepY[pass] - 1) / stepY[pass];
            if (passWidth <= 0 || passHeight <= 0) continue;
            size_t lineBytes = 1 + ((size_t)passWidth * bitsPerPixel() + 7) / 8;
            memset(previous, 0, lineBytes);
            for (int r = 0; r < passHeight; r++) {
                // A scanline: its filter byte, then its bytes.
                uint8_t *out = line;
                size_t outLength = lineBytes;
                while (outLength) {
                    if (!inLength) {
                        inLength = data.read(input, sizeof input);
                        in = input;
                    }
                    size_t before = inLength + outLength;
                    InflaterStatus status = inflaterRun(inflater, &in, &inLength, &out, &outLength);
                    if (status == INFLATER_NO_MEMORY) throw std::bad_alloc();
                    if (status == INFLATER_ERROR) return false;
                    if (outLength && (status == INFLATER_END || (data.ended && !inLength && before == inLength + outLength)))
                        return false;   // the data ended first
                }
                uint8_t *x = line + 1, *b = previous + 1;
                size_t n = lineBytes - 1;
                switch (line[0]) {
                case 0: break;
                case 1: for (size_t i = bytesPerPixel; i < n; i++) x[i] += x[i - bytesPerPixel]; break;
                case 2: for (size_t i = 0; i < n; i++) x[i] += b[i]; break;
                case 3:
                    for (size_t i = 0; i < n; i++) x[i] += ((i >= (size_t)bytesPerPixel ? x[i - bytesPerPixel] : 0) + b[i]) / 2;
                    break;
                case 4:
                    for (size_t i = 0; i < n; i++)
                        x[i] += paeth(i >= (size_t)bytesPerPixel ? x[i - bytesPerPixel] : 0, b[i],
                                      i >= (size_t)bytesPerPixel ? b[i - bytesPerPixel] : 0);
                    break;
                default: return false;
                }
                int y = startY[pass] + r * stepY[pass];
                if (!interlaced) {
                    for (int i = 0; i < width; i++) band[i] = pngPixel(&draw, &ctx, i, ctx.alphaOnly);
                    resampler.add(band);
                    if (resampler.stopped()) return true;
                } else if (y >= from && y < to) {
                    uint8_t *row = band + (size_t)(y - from) * width;
                    for (int i = 0; i < passWidth; i++)
                        row[startX[pass] + i * stepX[pass]] = pngPixel(&draw, &ctx, i, ctx.alphaOnly);
                }
                std::swap(previous, line);
                draw.pPixels = line + 1;
                // The last pass past the band: the rest of the stream gives it nothing.
                if (interlaced && pass == 6 && y + 1 >= to) return true;
            }
        }
        return true;
    }

    bool decode(RowResampler &resampler)
    {
        if (!header()) return false;
        if (ctx.srcW != width || ctx.srcH != height) return false;
        int rows = !interlaced ? 1 : BOARD_PSRAM ? height : (int)std::clamp<size_t>(BAND_BYTES / (size_t)width, 1, (size_t)height);
        size_t lineBytes = 1 + ((size_t)width * bitsPerPixel() + 7) / 8;
        std::unique_ptr<uint8_t[]> band(new uint8_t[(size_t)rows * width]);
        std::unique_ptr<uint8_t[]> line(new uint8_t[lineBytes]), previous(new uint8_t[lineBytes]);
        std::unique_ptr<Inflater, void (*)(Inflater *)> inflater(
            inflaterNew(1, [](void *, size_t n) { return memoryAllocate(n); }, [](void *, void *p) { memoryFree(p); }, nullptr),
            inflaterFree);
        if (!inflater) throw std::bad_alloc();
        if (!interlaced) return run(inflater.get(), 0, height, band.get(), line.get(), previous.get(), resampler);
        for (int from = 0; from < height && !resampler.stopped(); from += rows) {
            int to = std::min(height, from + rows);
            if (!run(inflater.get(), from, to, band.get(), line.get(), previous.get(), resampler)) return false;
            for (int y = from; y < to && !resampler.stopped(); y++) resampler.add(band.get() + (size_t)(y - from) * width);
        }
        return true;
    }
};
}

void Image::decodePNGAndScale(int targetW, int targetH)
{
    auto unset = Memory::onUnwind([&] { s_pngCtx = nullptr; });

    // --- Open the PNG, read in pieces as it decodes ---
    if (!basePath.empty() && zip == nullptr) {
        zipOwned = true;
        zip = new ZipFile(basePath.c_str());
    }
    std::unique_ptr<ByteSource> source = ByteSource::open(basePath.empty() ? nullptr : zip, imagePath);
    if (!source || source->size() == 0 || source->size() > static_cast<size_t>(INT_MAX)) {
        ESP_LOGE(TAG, "Could not open PNG: %s", imagePath.c_str());
        return;
    }
    uint8_t header[29] = {};
    bool read = source->read(header, sizeof header) == sizeof header;
    bool interlaced = read && header[28] == 1, deep = read && header[24] == 16;

    // PNGdec does not decode Adam7 interlaced PNGs (the interlace method, the last byte of
    // IHDR, at offset 28, is 1) or 16-bit ones (the depth at offset 24): they are decoded
    // here (OwnPng).
    if (interlaced || deep) {
        PNGContext ctx {
            .make = nullptr, .resampler = nullptr, .srcW = imageWidth, .srcH = imageHeight, .hasAlpha = 0,
            .transparent = 0, .row = nullptr, .paletteSize = 0, .paletteGray = {}, .alphaOnly = alphaOnly
        };
        RowResampler resampler(imageWidth, imageHeight, targetW, targetH, rowTarget(targetW, targetH), rowOutput);
        OwnPng png(*source, ctx);
        if (!png.decode(resampler)) {
            ESP_LOGE(TAG, "%s PNG left out: malformed", interlaced ? "Interlaced" : "16-bit");
            std::vector<uint8_t>().swap(imageData);
            return;
        }
        resampler.finish();
        ESP_LOGI(TAG, "%s PNG decoded %dx%d", interlaced ? "Interlaced" : "16-bit", imageWidth, imageHeight);
        imageWidth = targetW;
        imageHeight = targetH;
        return;
    }

    // The decoder (a few KB, its rows and inflate window allocated as it decodes) is
    // allocated rather than put on the main task's stack.
    std::unique_ptr<PNG> decoder(new PNG);
    PNG &png = *decoder;

    // Rows go to the resampler as they are decoded, into the picture at its target size.
    uint8_t *target = rowTarget(targetW, targetH);
    int sourceW = imageWidth, sourceH = imageHeight;
    PNGContext ctx {
        .make = [=, this] { return std::make_unique<RowResampler>(sourceW, sourceH, targetW, targetH, target, rowOutput); },
        .resampler = nullptr,
        .srcW     = imageWidth,
        .srcH     = imageHeight,
        .hasAlpha = 0,
        .transparent = 0,
        .row      = nullptr,
        .paletteSize = 0,
        .paletteGray = {},
        .alphaOnly = alphaOnly
    };
    FastVector<uint8_t> row(imageWidth);
    ctx.row = row.data();

    s_pngCtx = &ctx;

    int rc = source->seek(0)
             ? png.open(reinterpret_cast<const char *>(source.get()), ByteSource::decoderOpen, ByteSource::decoderClose,
                        ByteSource::decoderRead<PNGFILE>, ByteSource::decoderSeek<PNGFILE>, pngLineCallback)
             : PNG_INVALID_FILE;
    if (rc != PNG_SUCCESS) {
        ESP_LOGE(TAG, "PNG open failed: %d", rc);
        s_pngCtx = nullptr;
        std::vector<uint8_t>().swap(imageData);
        return;
    }
    ctx.hasAlpha = png.hasAlpha();
    ctx.transparent = png.getTransparentColor();

    png.decode(nullptr, 0);
    png.close();
    s_pngCtx = nullptr;
    // Out of memory part way, or for the resampler: left out (by the callers' guards), not
    // finished in black as a damaged file is.
    if (png.getLastError() == PNG_MEM_ERROR || !ctx.resampler || ctx.failed) throw std::bad_alloc();
    ctx.resampler->finish();

    ESP_LOGI(TAG, "PNG decoded %dx%d (final target %dx%d)", imageWidth, imageHeight, targetW, targetH);
    imageWidth  = targetW;
    imageHeight = targetH;
}




void Image::scaleImage(int targetW, int targetH) {
    if (imageData.empty() || imageWidth <= 0 || imageHeight <= 0) {
        ESP_LOGE(TAG, "scaleImage: no source image");
        return;
    }

    if (targetW <= 0 || targetH <= 0) {
        ESP_LOGE(TAG, "scaleImage: invalid target size");
        return;
    }

    const size_t newSize = (size_t)targetW * targetH;

    // Guard against insane allocations
    if (newSize > 4'000'000) {
        ESP_LOGE(TAG, "scaleImage: target too large (%zu bytes)", newSize);
        return;
    }

    // Failing, leave the picture out: drawn at the size it was decoded at, a cover decoded at
    // half size filled the page with its top left quarter.
    uint8_t* dst = resample(imageData.data(), imageWidth, imageHeight, targetW, targetH);
    if (!dst) {
        ESP_LOGE(TAG, "scaleImage: malloc failed (%dx%d), leaving the picture out", targetW, targetH);
        std::vector<uint8_t>().swap(imageData);
        imageWidth = imageHeight = 0;
        return;
    }

    // Commit atomically
    imageData.assign(dst, dst + newSize);
    memoryFree(dst);

    imageWidth  = targetW;
    imageHeight = targetH;

    ESP_LOGI(TAG, "Image scaled to %dx%d", targetW, targetH);
}


// Decode the image to fit a width by height page, keeping its proportions, and center it
// on the page in the average gray of its edges.
void Image::decodeToPage(int width, int height)
{
    try {
        decodeToPageUnguarded(width, height);
    } catch (const std::bad_alloc &) {
        Memory::report(imagePath.c_str(), "out of memory; the picture is left out");
        std::vector<uint8_t>().swap(imageData);
    }
}

void Image::decodeToPageUnguarded(int width, int height)
{
    prepare();
    if (imageWidth <= 0 || imageHeight <= 0) return;
    double scale = std::min((double)width / imageWidth, (double)height / imageHeight);
    decodeAndScale(std::max(1, (int)lround(imageWidth * scale)), std::max(1, (int)lround(imageHeight * scale)));
    fillPage(width, height);
}

// Center the image on a width by height page, filling the margins with the median gray
// of the image's edges that meet them. Once dithered, the image then seems to fill the page.
// The median, not the mean: a drawing's edges are mostly white paper with a few lines
// crossing them, whose mean is a light gray that dithers into scattered dots.
void Image::fillPage(int width, int height)
{
    if (imageData.empty() || imageWidth == 0 || imageHeight == 0) return;
    if (imageWidth >= width && imageHeight >= height) return;
    long histogram[256] = {}, count = 0;
    if (imageWidth < width)
        for (int y = 0; y < imageHeight; y++) {
            histogram[imageData[y * imageWidth]]++;
            histogram[imageData[y * imageWidth + imageWidth - 1]]++;
            count += 2;
        }
    if (imageHeight < height)
        for (int x = 0; x < imageWidth; x++) {
            histogram[imageData[x]]++;
            histogram[imageData[(imageHeight - 1) * imageWidth + x]]++;
            count += 2;
        }
    uint8_t fill = 0;
    for (long seen = 0; fill < 255 && (seen += histogram[fill]) <= count / 2; fill++);
    int left = (width - std::min(imageWidth, width)) / 2, top = (height - std::min(imageHeight, height)) / 2;
    std::vector<uint8_t> page(width * height, fill);
    for (int y = 0; y < std::min(imageHeight, height); y++)
        memcpy(&page[(top + y) * width + left], &imageData[y * imageWidth], std::min(imageWidth, width));
    imageData.swap(page);
    contentX = left;
    contentY = top;
    contentWidth = std::min(imageWidth, width);
    contentHeight = std::min(imageHeight, height);
    imageWidth = width;
    imageHeight = height;
}

// Dither to black and white by Floyd-Steinberg error diffusion. Gray values are sRGB, so
// they are converted to linear light first, where an area's share of white pixels is the
// light it reflects. Rows alternate direction (serpentine), which breaks up the diagonal
// patterns a single direction leaves in flat areas.
namespace {

// Dithering by Floyd-Steinberg error diffusion, a row at a time, rows in order. Gray values
// are sRGB, so they are converted to linear light first, where an area's share of white
// pixels is the light it reflects. Rows alternate direction (serpentine), which breaks up the
// diagonal patterns a single direction leaves in flat areas.
class Ditherer {
public:
    // For rows width wide; flat (flatPicture) sets the dead zone.
    Ditherer(int width, bool flat);
    // Dither a row in place, its values becoming the levels' (white 255, light gray 170, dark
    // gray 85, black 0), the next of the picture's rows, reversed or not.
    void row(uint8_t *pixels, bool reverse);
    // The level nearest gray, as a margin of one solid gray takes it.
    uint8_t solid(uint8_t gray) const { return 255 - level(2 * linear[gray]) * 85; }
private:
    static constexpr int WHITE = 4095;
    // Its ink, 0 white to 3 black: the nearest level, by the midpoints between them (twice the
    // value against their sums), a tie going to the lighter level, but between dark gray and
    // black to black. A frame of one plane keeps pictures as drawn, in black and white
    // (displayList.h).
    int level(int twice) const
    {
        if (BOARD_ONE_PLANE) return twice >= REFLECTANCE[0] + REFLECTANCE[3] ? 0 : 3;
        return twice >= BETWEEN[0] ? 0 : twice >= BETWEEN[1] ? 1 : twice > BETWEEN[2] ? 2 : 3;
    }
    int width;
    int REFLECTANCE[4], BETWEEN[3];
    // Made for each picture, as the panel tuning may change the exponent: 256 powers, against
    // 512 bytes of RAM kept between pictures.
    int16_t linear[256];
    int deadZone;
    // Errors carried to this row and the next, with a column of slack at each end.
    std::vector<int32_t> currLine, nextLine;
};

Ditherer::Ditherer(int width, bool flat) : width(width), currLine(width + 2, 0), nextLine(width + 2, 0)
{
    // Four levels: the panels' grays, as reflectances in linear light, by level of ink
    // (frame.h), as grayReflectance gives them.
    REFLECTANCE[0] = WHITE;
    REFLECTANCE[1] = WHITE * grayReflectance[0] / 1000;
    REFLECTANCE[2] = WHITE * grayReflectance[1] / 1000;
    REFLECTANCE[3] = 0;
    for (int i = 0; i < 3; i++) BETWEEN[i] = REFLECTANCE[i] + REFLECTANCE[i + 1];
    for (int v = 0; v < 256; v++) {
        float c = v / 255.0f;
        if (pictureExponent) c = powf(c, pictureExponent / 10.0f);
        else c = c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
        linear[v] = (int16_t)lroundf(c * WHITE);
    }
    deadZone = flat ? WHITE * pictureDeadZone / 1000 : 0;
}

void Ditherer::row(uint8_t *pixels, bool reverse)
{
    int step = reverse ? -1 : 1;
    for (int i = 0; i < width; i++) {
        int x = reverse ? width - 1 - i : i;
        uint8_t &pixel = pixels[x];
        int own = linear[pixel], value = own + currLine[x + 1];
        int ink = level(2 * value);
        int quantized = REFLECTANCE[ink];
        pixel = 255 - ink * 85;

        // Spread the error, in sixteenths, ahead on this row and to the row below.
        int error = value - quantized;
        if (abs(error) < deadZone && abs(own - quantized) < deadZone) error = 0;
        currLine[x + 1 + step] += (error * 7 + 8) >> 4;
        nextLine[x + 1 - step] += (error * 3 + 8) >> 4;
        nextLine[x + 1]        += (error * 5 + 8) >> 4;
        nextLine[x + 1 + step] += (error * 1 + 8) >> 4;
    }
    currLine.swap(nextLine);
    std::fill(nextLine.begin(), nextLine.end(), 0);
}

// The dead zone is for pictures made of flat areas, screenshots and line art, whose most
// common few grays (each with its neighbors, for a JPEG's noise) cover half the picture; in a
// photograph or a gradient it would set runs of near grays alike, drawing bands. From the
// histogram of a picture's pixels, and their number.
bool flatPicture(long histogram[256], long pixels)
{
    long covered = 0;
    for (int peak = 0; peak < 3; peak++) {
        int best = 0;
        long most = -1;
        for (int v = 0; v < 256; v++) {
            long around = histogram[v] + (v > 0 ? histogram[v - 1] : 0) + (v < 255 ? histogram[v + 1] : 0);
            if (around > most) { most = around; best = v; }
        }
        covered += most;
        for (int v = std::max(0, best - 1); v <= std::min(255, best + 1); v++) histogram[v] = 0;
    }
    bool flat = covered * 2 >= pixels;
    ESP_LOGI(TAG, "dither: %ld%% of %ld pixels in three grays, %s", covered * 100 / std::max(1L, pixels), pixels,
             flat ? "flat, with the dead zone" : "without the dead zone");
    return flat;
}

// The median gray of a histogram of count pixels: a picture's edges, for the margins around
// it. The median, not the mean: a drawing's edges are mostly white paper with a few lines
// crossing them, whose mean is a light gray that dithers into scattered dots.
uint8_t medianGray(const long histogram[256], long count)
{
    uint8_t fill = 0;
    for (long seen = 0; fill < 255 && (seen += histogram[fill]) <= count / 2; fill++);
    return fill;
}

} // namespace

void Image::floydSteinbergDither() {
    if (imageData.empty() || imageWidth == 0 || imageHeight == 0) {
        ESP_LOGE(TAG, "No image data available for dithering");
        return;
    }
    // The picture within the margins fillPage made, which are one solid gray, the nearest
    // their fill's light, carrying no error into or out of them.
    int x0 = contentWidth ? contentX : 0, y0 = contentWidth ? contentY : 0;
    int w = contentWidth ? contentWidth : imageWidth, h = contentWidth ? contentHeight : imageHeight;
    long histogram[256] = {};
    for (int y = y0; y < y0 + h; y++)
        for (int x = x0; x < x0 + w; x++) histogram[imageData[y * imageWidth + x]]++;
    Ditherer ditherer(w, flatPicture(histogram, (long)w * h));
    if (w < imageWidth || h < imageHeight) {
        uint8_t margin = ditherer.solid(imageData[0]);
        for (int y = 0; y < imageHeight; y++)
            for (int x = 0; x < imageWidth; x++)
                if (x < x0 || x >= x0 + w || y < y0 || y >= y0 + h) imageData[y * imageWidth + x] = margin;
    }
    // Serpentine by the page's rows, margins and all.
    for (int y = y0; y < y0 + h; y++) ditherer.row(&imageData[y * imageWidth + x0], y & 1);
}

void Image::draw(Renderer &renderer, int x, int y, int width, int height, bool page)
{
    if (!BOARD_PSRAM) {
        drawInBands(renderer, x, y, width, height, page);
        return;
    }
    if (drawDithered(renderer, x, y, width, height, page)) return;
    if (page) {
        decodeToPage(width, height);
    } else {
        prepare();   // the decoders scale from the picture's own size
        decodeAndScale(width, height);
    }
    floydSteinbergDither();
    renderer.drawImage(*this, x, y);
    keepDithered(width, height, page);
}

namespace {

// A first decoding of a picture to be drawn in bands, of its decoded rows before they are
// resized, for what dithering it whole knows before it begins: the histogram of its pixels
// (flatPicture), and those of its edges, the gray of the margins around it (medianGray).
struct Survey : RowOutput {
    long histogram[256] = {}, columns[256] = {}, rows[256] = {};
    long pixels = 0, columnPixels = 0, rowPixels = 0;
    bool survey() const override { return true; }
    void source(int y, int height, const uint8_t *row, int width) override
    {
        for (int x = 0; x < width; x++) histogram[row[x]]++;
        pixels += width;
        columns[row[0]]++;
        columns[row[width - 1]]++;
        columnPixels += 2;
        if (y == 0 || y == height - 1) {
            for (int x = 0; x < width; x++) rows[row[x]]++;
            rowPixels += width;
        }
    }
    // The margins' gray, from the edges that meet them: the columns for margins beside, the
    // rows for margins above and below.
    uint8_t margin(bool beside, bool above) const
    {
        long edges[256] = {}, count = 0;
        for (int v = 0; v < 256; v++) edges[v] = (beside ? columns[v] : 0) + (above ? rows[v] : 0);
        count = (beside ? columnPixels : 0) + (above ? rowPixels : 0);
        return medianGray(edges, count);
    }
};

// Each row of the resized picture, as the resampler finishes it, dithered and set in the frame.
struct BandDrawer : RowOutput {
    Renderer &renderer;
    int x, y, top;   // where the picture's first row goes, and its row on the page
    Ditherer ditherer;
    std::vector<uint8_t> line;
    BandDrawer(Renderer &renderer, int x, int y, int top, Ditherer &&ditherer, int width)
        : renderer(renderer), x(x), y(y), top(top), ditherer(std::move(ditherer)), line(width) {}
    void row(int i, const uint8_t *pixels, int width) override
    {
        memcpy(line.data(), pixels, width);
        ditherer.row(line.data(), (top + i) & 1);   // serpentine by the page's rows, as whole
        renderer.drawPictureRow(x, y, i, line.data(), width);
    }
};

// A picture's master (Image::writeMaster): the magic; the picture's entry in the book (its
// CRC-32 and size), so a master of another file is not used; its own width and height; its
// kind; the first JPEG reduction kept (a shift) and how many levels follow; whether it is
// flat and the margins' grays beside, above and below, and both (Survey); then each level's
// width, height, and where its rows begin. Numbers are little-endian, widths and heights 16
// bits, the rest 32 or 8. Then the rows, sRGB gray, each level's in turn.
const char MASTER_MAGIC[8] = {'D', 'X', 'M', 'S', 'T', ' ', '1', '\n'};
constexpr size_t MASTER_HEADER = 60;
constexpr long MASTER_SECTOR = 512;      // each level begins a sector (Image::writeMaster)
constexpr size_t MASTER_BUFFER = 4096;   // written through this much, word-aligned
constexpr int MASTER_LEVELS = 4;   // JPEG reductions 1, 1/2, 1/4, and 1/8
enum MasterKind { MASTER_LEFT_OUT = 0, MASTER_JPEG = 1, MASTER_AVERAGED = 2 };
struct MasterHeader {
    uint32_t crc = 0, size = 0;
    int width = 0, height = 0, kind = MASTER_LEFT_OUT, first = 0, count = 0;
    bool flat = false;
    uint8_t margins[3] = {255, 255, 255};
    struct Level {
        int width = 0, height = 0;
        uint32_t at = 0;
    } levels[MASTER_LEVELS];
};

void encodeMaster(const MasterHeader &m, uint8_t *b)
{
    auto put16 = [&](size_t at, int v) { b[at] = (uint8_t)v; b[at + 1] = (uint8_t)(v >> 8); };
    auto put32 = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; i++) b[at + i] = (uint8_t)(v >> (8 * i)); };
    memset(b, 0, MASTER_HEADER);
    memcpy(b, MASTER_MAGIC, sizeof MASTER_MAGIC);
    put32(8, m.crc);
    put32(12, m.size);
    put16(16, m.width);
    put16(18, m.height);
    b[20] = (uint8_t)m.kind;
    b[21] = (uint8_t)m.first;
    b[22] = (uint8_t)m.count;
    b[23] = m.flat;
    memcpy(b + 24, m.margins, 3);
    for (int i = 0; i < MASTER_LEVELS; i++) {
        put16(28 + 8 * i, m.levels[i].width);
        put16(30 + 8 * i, m.levels[i].height);
        put32(32 + 8 * i, m.levels[i].at);
    }
}

bool decodeMaster(const uint8_t *b, MasterHeader &m)
{
    auto get16 = [&](size_t at) { return b[at] | b[at + 1] << 8; };
    auto get32 = [&](size_t at) { return b[at] | (uint32_t)b[at + 1] << 8 | (uint32_t)b[at + 2] << 16 | (uint32_t)b[at + 3] << 24; };
    if (memcmp(b, MASTER_MAGIC, sizeof MASTER_MAGIC) != 0) return false;
    m.crc = get32(8);
    m.size = get32(12);
    m.width = get16(16);
    m.height = get16(18);
    m.kind = b[20];
    m.first = b[21];
    m.count = b[22];
    m.flat = b[23] != 0;
    memcpy(m.margins, b + 24, 3);
    for (int i = 0; i < MASTER_LEVELS; i++) m.levels[i] = {get16(28 + 8 * i), get16(30 + 8 * i), get32(32 + 8 * i)};
    return m.count <= MASTER_LEVELS && m.first + m.count <= MASTER_LEVELS;
}

// The master at file, opened, if it is this picture's (its entry in the book unchanged).
// A master's rows, read a sector at a time into a word-aligned buffer from a level's start (a
// sector's), so the card's reads are whole, aligned sectors (writeMaster).
struct MasterReader {
    int fd = -1;
    std::unique_ptr<uint8_t, void (*)(void *)> buffer{nullptr, heap_caps_free};
    int have = 0, at = 0;
    ~MasterReader()
    {
        if (fd >= 0) close(fd);
    }
    bool seek(uint32_t to)
    {
        // DMA-capable where there is such memory to spare; any heap block is word-aligned.
        if (!buffer) buffer.reset((uint8_t *)heap_caps_malloc(MASTER_SECTOR, MALLOC_CAP_DMA | MALLOC_CAP_8BIT));
        if (!buffer) buffer.reset((uint8_t *)heap_caps_malloc(MASTER_SECTOR, MALLOC_CAP_8BIT));
        have = at = 0;
        return buffer && lseek(fd, to, SEEK_SET) == (off_t)to;
    }
    bool read(uint8_t *out, size_t n)
    {
        while (n) {
            if (at == have) {
                have = (int)::read(fd, buffer.get(), MASTER_SECTOR);
                at = 0;
                if (have <= 0) return false;
            }
            size_t take = std::min(n, (size_t)(have - at));
            memcpy(out, buffer.get() + at, take);
            out += take;
            at += take;
            n -= take;
        }
        return true;
    }
};

// The master at file, opened, if it is this picture's (its entry in the book unchanged).
bool openMaster(Image &image, const std::string &file, MasterHeader &m, MasterReader &reader)
{
    reader.fd = open(file.c_str(), O_RDONLY);
    if (reader.fd < 0) return false;
    uint8_t b[MASTER_HEADER];
    uint32_t crc;
    size_t size;
    if (::read(reader.fd, b, sizeof b) == (ssize_t)sizeof b && decodeMaster(b, m) && image.zip &&
        image.zip->file_info(image.path().c_str(), crc, size) && crc == m.crc && size == m.size)
        return true;
    close(reader.fd);
    reader.fd = -1;
    return false;
}

// The level a picture drawn at width by height is resized from: the reduction its decoder
// would choose (Image::decodeJPEGAndScale), or the one level of an averaged PNG; -1 if the
// master does not keep it.
int masterLevel(const MasterHeader &m, int width, int height)
{
    if (m.kind == MASTER_AVERAGED) return m.count == 1 ? 0 : -1;
    if (m.kind != MASTER_JPEG) return -1;
    int shift = 0;
    while (shift < 3 && (m.width >> (shift + 1)) >= width && (m.height >> (shift + 1)) >= height) shift++;
    int level = shift - m.first;
    return level >= 0 && level < m.count ? level : -1;
}

// Writes the decoder's rows to a master as they come, averaged factor by factor pixels (in
// linear light, an edge's fewer pixels by their number) where factor is above 1, and gives
// them to a survey as they are decoded.
// A master written in whole sectors, from a word-aligned buffer of MASTER_BUFFER bytes, by
// write(2): FatFS writes whole sectors straight from the caller's memory, and the X3's SPI
// card driver copies an unaligned transfer through a DMA buffer of its own as large (written
// a row at a time, its 3.5 KB ones were refused, and each picture took seconds). Not through
// stdio, whose buffering differs between the boards' C libraries and the simulator's.
struct SectorWriter {
    int fd = -1;
    std::unique_ptr<uint8_t, void (*)(void *)> buffer{nullptr, heap_caps_free};
    size_t have = 0;      // bytes in the buffer
    uint32_t done = 0;    // bytes written before them
    bool ok = true;
    bool open(const std::string &path)
    {
        buffer.reset((uint8_t *)heap_caps_malloc(MASTER_BUFFER, MALLOC_CAP_DMA | MALLOC_CAP_8BIT));
        if (!buffer) buffer.reset((uint8_t *)heap_caps_malloc(MASTER_BUFFER, MALLOC_CAP_8BIT));
        fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
        return buffer && fd >= 0;
    }
    uint32_t tell() const { return done + (uint32_t)have; }
    void put(const uint8_t *p, size_t n)
    {
        while (ok && n) {
            size_t take = std::min(n, MASTER_BUFFER - have);
            memcpy(buffer.get() + have, p, take);
            have += take;
            p += take;
            n -= take;
            if (have == MASTER_BUFFER) flush();
        }
    }
    void flush()
    {
        if (ok && have) ok = ::write(fd, buffer.get(), have) == (ssize_t)have;
        done += (uint32_t)have;
        have = 0;
    }
    // Zeros to the next sector's start.
    void pad()
    {
        static const uint8_t zeros[MASTER_SECTOR] = {};
        put(zeros, (MASTER_SECTOR - tell() % MASTER_SECTOR) % MASTER_SECTOR);
    }
    // Written out and closed, the header put at the start; false if any of it failed.
    bool close(const uint8_t *header, size_t n)
    {
        flush();
        ok = ok && lseek(fd, 0, SEEK_SET) == 0 && ::write(fd, header, n) == (ssize_t)n;
        ok = ::close(fd) == 0 && ok;
        fd = -1;
        return ok;
    }
    ~SectorWriter()
    {
        if (fd >= 0) ::close(fd);
    }
};

struct MasterWriter : RowOutput {
    SectorWriter *file;
    int factor;
    Survey *surveying;
    bool ok = true;
    int width = 0, height = 0;          // the decoded rows'
    int outWidth = 0, outHeight = 0, written = 0;
    std::unique_ptr<uint32_t[]> sums;   // a band of rows' linear light, by output pixel
    std::unique_ptr<uint8_t[]> out;
    int inBand = 0;
    bool giveWay = false, gaveWay = false;   // to a press; and whether it did, which it keeps
    MasterWriter(SectorWriter *file, int factor, Survey *surveying, bool giveWay)
        : file(file), factor(factor), surveying(surveying), giveWay(giveWay) {}
    bool survey() const override { return true; }
    // For tests, DUODECIMO_PICTURE_YIELD=N gives way after N rows of each picture once, as if
    // pressed, the next try at it going on to the end.
    static inline bool yieldedLast = false;
    bool stopped() override
    {
        static const int yieldAfter = getenv("DUODECIMO_PICTURE_YIELD") ? atoi(getenv("DUODECIMO_PICTURE_YIELD")) : 0;
        if (giveWay && !gaveWay) {
            gaveWay = Device::getInstance().inputPending() || Device::getInstance().consoleAsked;
            if (!gaveWay && yieldAfter > 0 && written >= yieldAfter && !yieldedLast) gaveWay = yieldedLast = true;
        }
        return gaveWay;
    }
    void source(int y, int h, const uint8_t *row, int w) override
    {
        if (surveying) surveying->source(y, h, row, w);
        if (!width) {
            width = w;
            height = h;
            outWidth = (w + factor - 1) / factor;
            outHeight = (h + factor - 1) / factor;
            out.reset(new uint8_t[outWidth]());
            if (factor > 1) sums.reset(new uint32_t[outWidth]());
        }
        if (factor == 1) {
            put(row);
            return;
        }
        const uint16_t *linear = toLinear();
        for (int x = 0; x < w; x++) sums[x / factor] += linear[row[x]];
        if (++inBand == factor || y == h - 1) {
            for (int o = 0; o < outWidth; o++) {
                uint32_t n = (uint32_t)std::min(factor, w - o * factor) * inBand;
                out[o] = toSRGB((int)((sums[o] + n / 2) / n));
            }
            put(out.get());
            memset(sums.get(), 0, outWidth * sizeof(uint32_t));
            inBand = 0;
        }
    }
    void put(const uint8_t *pixels)
    {
        if (written >= outHeight) return;
        file->put(pixels, outWidth);
        ok = ok && file->ok;
        written++;
    }
    // A decoder that ended early (a damaged file) leaves the rest black, as the resampler's
    // finish does.
    void finish()
    {
        if (!outWidth) return;
        memset(out.get(), 0, outWidth);
        while (written < outHeight) put(out.get());
    }
};

} // namespace

std::string Image::masterPath() const
{
    // The book's folder, kept for this version of it (BookFolder::prepare).
    if (basePath.empty() || !BookFolder::prepare(basePath)) return std::string();
    return BookFolder::pictureFile(basePath, imagePath, alphaOnly);
}

bool Image::fromMaster(int targetW, int targetH)
{
    std::string file = masterPath();
    if (file.empty()) return false;
    if (!basePath.empty() && zip == nullptr) {
        zipOwned = true;
        zip = new ZipFile(basePath.c_str());
    }
    MasterHeader m;
    MasterReader reader;
    if (!openMaster(*this, file, m, reader)) return false;
    if (m.kind == MASTER_LEFT_OUT) {
        // Nothing decoded, as a picture its decoder failed on.
        std::vector<uint8_t>().swap(imageData);
        return true;
    }
    int level = masterLevel(m, targetW, targetH);
    if (level < 0 || !reader.seek(m.levels[level].at)) return false;
    const int w = m.levels[level].width, h = m.levels[level].height;
    RowResampler resampler(w, h, targetW, targetH, rowTarget(targetW, targetH), rowOutput);
    std::unique_ptr<uint8_t[]> row(new uint8_t[w]);
    for (int y = 0; y < h && reader.read(row.get(), w); y++) resampler.add(row.get());
    resampler.finish();   // a master cut short is black below, as a damaged picture is
    imageWidth = targetW;
    imageHeight = targetH;
    return true;
}

Image::Mastered Image::writeMaster(const std::string &file, bool giveWay)
{
    ProfileSpan span(PROFILE_IMAGE);
    int64_t from = esp_timer_get_time();
    // A decoder that gives up for memory says only that it failed (stb_image's "outofmem"):
    // an allocation that failed meanwhile makes it memory, not a damaged picture, and no
    // master is kept, since one that draws nothing would be kept for good.
    const uint32_t failuresBefore = Memory::failures();
    MasterHeader master;
    if (basePath.empty()) return Mastered::LEFT_OUT;   // only a book's pictures have masters
    if (zip == nullptr) {
        zipOwned = true;
        zip = new ZipFile(basePath.c_str());
    }
    size_t entrySize;
    if (!zip->file_info(imagePath.c_str(), master.crc, entrySize)) return Mastered::LEFT_OUT;
    master.size = (uint32_t)entrySize;
    prepare();
    const int sourceW = imageWidth, sourceH = imageHeight;
    master.width = sourceW;
    master.height = sourceH;
    std::string part = file + ".part";
    // In whole sectors, each level beginning one (SectorWriter, MasterReader), the header
    // written last at the start.
    auto f = std::make_unique<SectorWriter>();
    if (!f->open(part)) return Mastered::UNWRITTEN;
    auto discard = Memory::onUnwind([&] {
        f.reset();
        remove(part.c_str());
    });
    uint8_t header[MASTER_HEADER] = {};
    f->put(header, sizeof header);
    bool ok = true;
    auto pad = [&] { f->pad(); };
    // Discarded: the file closed and removed.
    auto drop = [&] {
        f.reset();
        remove(part.c_str());
    };
    bool gaveWay = false;
    // One decoding at a JPEG's shift, its rows (averaged factor by factor) written and given to
    // the survey; false if it decoded nothing. Called with a target of -1 by -1, which only a
    // decoder that finishes sets as the picture's size.
    struct Restore {
        Image &image;
        int w, h;
        ~Restore()
        {
            image.rowOutput = nullptr;
            image.forcedShift = -1;
            image.imageWidth = w;
            image.imageHeight = h;
        }
    } restore{*this, sourceW, sourceH};
    auto pass = [&](int shift, int factor, Survey *survey, MasterHeader::Level &level) {
        auto writer = std::make_unique<MasterWriter>(f.get(), factor, survey, giveWay);
        pad();
        level.at = f->tell();
        rowOutput = writer.get();
        forcedShift = shift;
        imageWidth = sourceW;
        imageHeight = sourceH;
        decodeAndScaleUnguarded(-1, -1);
        bool finished = imageWidth == -1;
        rowOutput = nullptr;
        forcedShift = -1;
        imageWidth = sourceW;
        imageHeight = sourceH;
        gaveWay = writer->gaveWay;
        if (gaveWay || !finished || !writer->outWidth) return false;
        writer->finish();
        ok = ok && writer->ok;
        level.width = writer->outWidth;
        level.height = writer->outHeight;
        return true;
    };
    bool decoded = sourceW > 0 && sourceH > 0 && (format == ImageFormat::JPEG || format == ImageFormat::PNG);
    // Sizes are drawn up to the panel's (a page, a cover), so a level as large as the panel
    // on both sides serves them all.
    const int most = std::max(EPD_WIDTH, EPD_HEIGHT);
    auto survey = std::make_unique<Survey>();
    if (decoded && format == ImageFormat::JPEG) {
        // From the least reduction the survey decodes at (decodeAndScale(1, 1)) to the one
        // the largest size it is drawn at chooses: fitted to the page, in proportion, as a
        // cover fills it and the layout shrinks a picture to its column and page. A size
        // that is not in proportion and larger (a book's CSS stretching it) finds no level
        // and is decoded where it is drawn.
        int last = 0;
        while (last < 3 && (sourceW >> (last + 1)) >= 1 && (sourceH >> (last + 1)) >= 1) last++;
        double fit = std::min(1.0, std::min((double)EPD_HEIGHT / sourceW, (double)EPD_WIDTH / sourceH));
        int largestW = std::max(1, (int)lround(sourceW * fit)), largestH = std::max(1, (int)lround(sourceH * fit));
        int first = 0;
        while (first < last && (sourceW >> (first + 1)) >= largestW && (sourceH >> (first + 1)) >= largestH) first++;
        master.kind = MASTER_JPEG;
        master.first = first;
        master.count = last - first + 1;
        for (int shift = last; decoded && shift >= first; shift--) {
            MasterHeader::Level &level = master.levels[shift - first];
            decoded = pass(shift, 1, shift == last ? survey.get() : nullptr, level);
            // A decoder that raised the reduction (stb_image, within its budget) gave the
            // level above's rows again, and gives them for every larger one: shared.
            if (decoded && shift < last && level.width == master.levels[shift - first + 1].width &&
                level.height == master.levels[shift - first + 1].height) {
                for (int s = shift; s >= first; s--) master.levels[s - first] = master.levels[shift - first + 1];
                break;
            }
        }
    } else if (decoded) {
        int halvings = 0;
        while ((sourceW >> (halvings + 1)) >= most && (sourceH >> (halvings + 1)) >= most) halvings++;
        master.kind = MASTER_AVERAGED;
        master.count = 1;
        decoded = pass(0, 1 << halvings, survey.get(), master.levels[0]);
    }
    if (!(decoded && survey->pixels) && Memory::failures() != failuresBefore) {
        drop();
        Memory::report(imagePath.c_str(), "out of memory making its master; decoded where it is drawn");
        return Mastered::NO_MEMORY;
    }
    if (gaveWay) {
        drop();
        ESP_LOGI(TAG, "%s: its master gave way to a press, in %lld ms", imagePath.c_str(),
                 (long long)((esp_timer_get_time() - from) / 1000));
        return Mastered::GAVE_WAY;
    }
    if (decoded && survey->pixels) {
        master.flat = flatPicture(survey->histogram, survey->pixels);
        master.margins[0] = survey->margin(true, false);
        master.margins[1] = survey->margin(false, true);
        master.margins[2] = survey->margin(true, true);
    } else {
        // Left out: the header alone.
        decoded = false;
        MasterHeader none;
        none.crc = master.crc;
        none.size = master.size;
        none.width = sourceW;
        none.height = sourceH;
        master = none;
        f = std::make_unique<SectorWriter>();
        if (!f->open(part)) return Mastered::UNWRITTEN;
    }
    encodeMaster(master, header);
    ok = f->close(header, sizeof header) && ok;
    f.reset();
    remove(file.c_str());
    if (!ok || rename(part.c_str(), file.c_str()) != 0) {
        remove(part.c_str());
        ESP_LOGW(TAG, "%s: its master could not be written", imagePath.c_str());
        return Mastered::UNWRITTEN;
    }
    MasterWriter::yieldedLast = false;   // the next picture may give way in a test
    if (!decoded) {
        ESP_LOGW(TAG, "%s: nothing decoded; its master draws nothing", imagePath.c_str());
        return Mastered::LEFT_OUT;
    }
    ESP_LOGI(TAG, "%s: master of %dx%d made, %d level%s from %dx%d, in %lld ms", imagePath.c_str(), sourceW, sourceH,
             master.count, master.count == 1 ? "" : "s", master.levels[0].width, master.levels[0].height,
             (long long)((esp_timer_get_time() - from) / 1000));
    return Mastered::WRITTEN;
}

namespace {

// The picture cache (Image::Deferring): a file for each picture at each size it is drawn,
// named by the picture (its entry's CRC-32 and size in the book, or a picture file's path,
// size, and time) and that size, at most PICTURE_BUDGET together, the oldest written going
// first. A file holds the magic, the width and height (16 bits each), whether the picture is
// flat (flatPicture), the margins' gray beside it, above and below it, and both
// (Survey::margin), then its rows, sRGB gray, resized but not dithered: dithering them as
// they are read draws what dithering them as they were made drew.
const char *PICTURE_DIR = "/sdcard/book_data/pictures";
const uint64_t PICTURE_BUDGET = 32ull << 20;
const char PICTURE_MAGIC[8] = {'D', 'X', 'P', 'I', 'C', ' ', '1', '\n'};
const size_t PICTURE_HEADER = sizeof PICTURE_MAGIC + 8;

// The pictures a layout left out to be converted (Image::Deferring); those a conversion
// failed for, which are left out of this book's later layouts rather than tried at each; and
// those the cache could not keep, which are decoded where they are drawn, as before it. Each
// is added to as a spread is laid out and kept after it (Memory::Mode).
using PictureName = Memory::ModeString;
struct Owed {
    PictureName imagePath, basePath, file;
    ZipFile *zip;   // the book's, while it is laid out; null for the picture's own
    int w, h;
};
using PictureNames = std::vector<PictureName, Memory::Mode<PictureName>>;
std::vector<Owed, Memory::Mode<Owed>> owedPictures;
PictureNames unconvertible, uncached;
static PictureName pictureName(const std::string &s) { return PictureName(s.data(), s.size()); }
bool deferringPictures = false;

// Writes each resized row to the cache's file.
// In whole sectors, as a master is (SectorWriter).
struct PictureWriter : RowOutput {
    SectorWriter *file = nullptr;
    int rows = 0;
    void row(int, const uint8_t *pixels, int width) override
    {
        file->put(pixels, width);
        rows++;
    }
};

// Draw the cached picture as BandDrawer draws one as it is made; false if the file is not
// this picture at this size.
bool drawCached(Renderer &renderer, const std::string &file, int startX, int startY, int width, int height, int w, int h,
                int left, int top, int areaW, int areaH, bool margins)
{
    FILE *f = fopen(file.c_str(), "rb");
    if (!f) return false;
    auto closeFile = Memory::onUnwind([&] { fclose(f); });
    uint8_t b[PICTURE_HEADER];
    const uint8_t *q = b + sizeof PICTURE_MAGIC;
    if (fread(b, 1, sizeof b, f) != sizeof b || memcmp(b, PICTURE_MAGIC, sizeof PICTURE_MAGIC) != 0 ||
        (q[0] | q[1] << 8) != w || (q[2] | q[3] << 8) != h) {
        fclose(f);
        return false;
    }
    Ditherer ditherer(w, q[4] != 0);
    renderer.beginPicture(startX, startY, areaW, areaH);
    if (margins) {
        uint8_t level = ditherer.solid(q[4 + ((w < width) | (h < height) << 1)]);
        renderer.fillPicture(startX, startY, width, top, level);
        renderer.fillPicture(startX, startY + top + h, width, height - top - h, level);
        renderer.fillPicture(startX, startY + top, left, h, level);
        renderer.fillPicture(startX + left + w, startY + top, width - left - w, h, level);
    }
    std::vector<uint8_t> line(w);
    for (int i = 0; i < h; i++) {
        // A file cut short (a card pulled as it was written) leaves the rest black, as a
        // damaged picture's decoder does.
        if (fread(line.data(), 1, w, f) != (size_t)w) std::fill(line.begin(), line.end(), 0);
        ditherer.row(line.data(), (top + i) & 1);   // serpentine by the page's rows, as whole
        renderer.drawPictureRow(startX + left, startY + top, i, line.data(), w);
    }
    fclose(f);
    return true;
}

} // namespace

Image::Deferring::Deferring() : was(deferringPictures) { deferringPictures = true; }

Image::Deferring::~Deferring()
{
    deferringPictures = was;
    if (!was) decltype(owedPictures)().swap(owedPictures);
}

bool Image::owing() { return !owedPictures.empty(); }

void Image::convertOwed()
{
    decltype(owedPictures) owed;
    owed.swap(owedPictures);
    for (const Owed &o : owed) {
        // Each picture's decoding in pages of its own, given back once it is converted.
        Memory::Arena work("picture");
        Image image(std::string(o.imagePath), std::string(o.basePath));
        image.zip = o.zip;
        Converted result = Converted::UNDECODED;
        bool shortOfMemory = false;
        try {
            image.prepare();
            if (image.imageWidth > 0) result = image.convert(std::string(o.file), o.w, o.h);
        } catch (const std::bad_alloc &) {
            shortOfMemory = true;
        }
        if (image.decoderShort) shortOfMemory = true;
        // Its decoder and the resampler together did not fit (a large PNG's window beside a
        // page's rows of sums, a progressive JPEG's map of its nonzero coefficients beside
        // them): decoded alone into its master on the card, then resized from the master
        // alone, as a compiled book's pictures were.
        if (shortOfMemory) {
            image.decoderShort = false;
            try {
                std::string master = image.masterPath();
                if (!master.empty() && image.writeMaster(master) == Mastered::WRITTEN) {
                    image.prepare();
                    if (image.imageWidth > 0) result = image.convert(std::string(o.file), o.w, o.h);
                    shortOfMemory = false;
                }
            } catch (const std::bad_alloc &) {
            }
            if (shortOfMemory) Memory::report(o.imagePath.c_str(), "out of memory converting it; the picture is left out");
            else if (result == Converted::WRITTEN)
                ESP_LOGI(TAG, "%s: converted from its master, as decoding and resizing it at once was short of memory",
                         o.imagePath.c_str());
        }
        PictureNames &failed = result == Converted::UNWRITTEN ? uncached : unconvertible;
        if (result != Converted::WRITTEN && failed.size() < 64) failed.push_back(o.file);
    }
}

std::string Image::cachePath(int w, int h)
{
    char name[96];
    if (!basePath.empty()) {
        if (zip == nullptr) {
            zipOwned = true;
            zip = new ZipFile(basePath.c_str());
        }
        uint32_t crc;
        size_t size;
        if (!zip->file_info(imagePath.c_str(), crc, size)) return std::string();
        snprintf(name, sizeof name, "/%08lx-%lu-%dx%d", (unsigned long)crc, (unsigned long)size, w, h);
    } else {
        struct stat st;
        if (stat(imagePath.c_str(), &st) != 0) return std::string();
        uint32_t hash = 2166136261u;   // FNV-1a of the path
        for (unsigned char c : imagePath) hash = (hash ^ c) * 16777619u;
        snprintf(name, sizeof name, "/f%08lx-%lu-%lld-%dx%d", (unsigned long)hash, (unsigned long)st.st_size,
                 (long long)st.st_mtime, w, h);
    }
    return std::string(PICTURE_DIR) + name;
}

// Surveyed, then resized into the file as drawInBands draws it, with what the survey found
// in its header.
Image::Converted Image::convert(const std::string &file, int w, int h)
{
    ProfileSpan span(PROFILE_IMAGE);
    const int sourceW = imageWidth, sourceH = imageHeight;
    struct Clear {
        Image &image;
        int w, h;
        ~Clear()
        {
            image.rowOutput = nullptr;
            image.imageWidth = w;
            image.imageHeight = h;
        }
    } clear{*this, sourceW, sourceH};
    int64_t from = esp_timer_get_time();
    uint8_t header[PICTURE_HEADER];
    // A compiled book's picture is resized from its master (decodeAndScale reads it), with
    // what the survey found kept there: the picture itself is not decoded.
    MasterHeader master;
    bool mastered = false;
    if (std::string path = masterPath(); !path.empty()) {
        if (zip == nullptr) {
            zipOwned = true;
            zip = new ZipFile(basePath.c_str());
        }
        MasterReader reader;
        if (openMaster(*this, path, master, reader)) {
            if (master.kind == MASTER_LEFT_OUT) return Converted::UNDECODED;
            mastered = masterLevel(master, w, h) >= 0;
        }
    }
    if (mastered) {
        memcpy(header, PICTURE_MAGIC, sizeof PICTURE_MAGIC);
        uint8_t *q = header + sizeof PICTURE_MAGIC;
        q[0] = (uint8_t)w;
        q[1] = (uint8_t)(w >> 8);
        q[2] = (uint8_t)h;
        q[3] = (uint8_t)(h >> 8);
        q[4] = master.flat;
        memcpy(q + 5, master.margins, 3);
    } else {
        auto survey = std::make_unique<Survey>();
        rowOutput = survey.get();
        decodeAndScaleUnguarded(1, 1);   // the least size the decoder gives
        imageWidth = sourceW;
        imageHeight = sourceH;
        if (!survey->pixels) {
            ESP_LOGE(TAG, "Nothing decoded of %s; the picture is left out", imagePath.c_str());
            return Converted::UNDECODED;
        }
        memcpy(header, PICTURE_MAGIC, sizeof PICTURE_MAGIC);
        uint8_t *q = header + sizeof PICTURE_MAGIC;
        q[0] = (uint8_t)w;
        q[1] = (uint8_t)(w >> 8);
        q[2] = (uint8_t)h;
        q[3] = (uint8_t)(h >> 8);
        q[4] = flatPicture(survey->histogram, survey->pixels);
        q[5] = survey->margin(true, false);
        q[6] = survey->margin(false, true);
        q[7] = survey->margin(true, true);
    }
    mkdir("/sdcard/book_data", 0777);
    mkdir(PICTURE_DIR, 0777);
    std::string part = file + ".part";
    auto f = std::make_unique<SectorWriter>();
    if (!f->open(part)) {
        ESP_LOGW(TAG, "%s could not be kept in the picture cache", imagePath.c_str());
        return Converted::UNWRITTEN;
    }
    auto discard = Memory::onUnwind([&] {
        f.reset();
        remove(part.c_str());
    });
    auto writer = std::make_unique<PictureWriter>();
    writer->file = f.get();
    f->put(header, sizeof header);
    rowOutput = writer.get();
    decodeAndScaleUnguarded(w, h);
    // Fewer rows than the picture's: a decoder that stopped (out of memory, which throws, or
    // a damaged file, finished in black by the resampler), so all of them come. The header
    // is written again at the start as the file closes, as a master's is.
    bool ok = writer->rows == h && f->close(header, sizeof header);
    f.reset();
    if (ok) {
        remove(file.c_str());
        ok = rename(part.c_str(), file.c_str()) == 0;
    }
    if (!ok) {
        remove(part.c_str());
        ESP_LOGW(TAG, "%s could not be kept in the picture cache", imagePath.c_str());
        return Converted::UNWRITTEN;
    }
    ESP_LOGI(TAG, "%s converted, %dx%d into %dx%d, in %lld ms", imagePath.c_str(), sourceW, sourceH, w, h,
             (long long)((esp_timer_get_time() - from) / 1000));
    trimCardFolder(PICTURE_DIR, PICTURE_BUDGET);
    return Converted::WRITTEN;
}

// Without PSRAM, the picture is drawn from the picture cache, converted into it first if it
// is not there, or owed while the reader lays out a spread (Image::Deferring). A picture
// that cannot be named for the cache, or written to it, is drawn as it is decoded: decoded
// twice and never held, once surveyed, at the least size its decoder offers (a JPEG at an
// eighth on a side), for whether it is flat and its edges' gray; then resized as its rows
// arrive, each row dithered and set in the frame as it is made. What decoding holds is the
// decoder's, the resampler's few rows of sums, and two rows of dithering errors, a few tens
// of KB in blocks of at most 4 KB, where a cover at the X3's page was 418 KB. It draws as
// dithering the whole picture draws, but that the survey's histograms are of the decoded
// picture rather than the resized one.
void Image::drawInBands(Renderer &renderer, int startX, int startY, int width, int height, bool page)
{
    ProfileSpan span(PROFILE_IMAGE);
    // Its decoding in pages of its own, given back once it is drawn (allocation.h).
    Memory::Arena work("picture");
    prepare();
    const int sourceW = imageWidth, sourceH = imageHeight;
    if (sourceW <= 0 || sourceH <= 0) return;
    // At its size, or fitting the page, as decodeToPage places it.
    int w = width, h = height;
    if (page) {
        double scale = std::min((double)width / sourceW, (double)height / sourceH);
        w = std::min(width, std::max(1, (int)lround(sourceW * scale)));
        h = std::min(height, std::max(1, (int)lround(sourceH * scale)));
    }
    const bool margins = page && (w < width || h < height);
    const int left = margins ? (width - w) / 2 : 0, top = margins ? (height - h) / 2 : 0;
    const int areaW = margins ? width : w, areaH = margins ? height : h;
    // A compiled book's picture is drawn from its master, as it reads it (decodeAndScale),
    // with what the survey found kept there: never decoded in the layout, nor held whole.
    MasterHeader master;
    bool mastered = false;
    if (std::string path = masterPath(); !path.empty()) {
        if (zip == nullptr) {
            zipOwned = true;
            zip = new ZipFile(basePath.c_str());
        }
        MasterReader reader;
        if (openMaster(*this, path, master, reader)) {
            if (master.kind == MASTER_LEFT_OUT) return;
            mastered = masterLevel(master, w, h) >= 0;
        }
    }
    // Drawn from the picture cache all the same, a row at a time, its file made from the
    // master between layouts (the deferral below): resized as it reads the master, a
    // picture across the page holds about 25 KB of the resampler's, which a layout on the X3
    // may not have. Drawn from the master directly only where the cache cannot keep it.
    std::string file = cachePath(w, h);
    auto listed = [&](const PictureNames &list) {
        return std::any_of(list.begin(), list.end(), [&](const PictureName &n) { return std::string_view(n) == file; });
    };
    if (!file.empty() && !listed(uncached)) {
        struct stat st;
        bool have = stat(file.c_str(), &st) == 0;
        if (!have && listed(unconvertible)) return;
        if (!have && deferringPictures) {
            // Left blank, to be converted once the layout is done, and the spread laid out again.
            if (std::none_of(owedPictures.begin(), owedPictures.end(), [&](const Owed &o) { return std::string_view(o.file) == file; }))
                owedPictures.push_back({pictureName(imagePath), pictureName(basePath), pictureName(file), zipOwned ? nullptr : zip, w, h});
            return;
        }
        try {
            if (!have) {
                Converted result = convert(file, w, h);
                if (result == Converted::UNDECODED) return;
                have = result == Converted::WRITTEN;
            }
            if (have && drawCached(renderer, file, startX, startY, width, height, w, h, left, top, areaW, areaH, margins)) {
                ESP_LOGI(TAG, "%s drawn from the picture cache, %dx%d", imagePath.c_str(), w, h);
                return;
            }
        } catch (const std::bad_alloc &) {
            Memory::report(imagePath.c_str(), "out of memory; the picture is left out");
            renderer.fillPicture(startX, startY, areaW, areaH, 255);
            return;
        }
    }
    struct Clear {
        Image &image;
        ~Clear() { image.rowOutput = nullptr; }
    } clear{*this};
    try {
        bool flat = master.flat;
        uint8_t marginGray = margins ? master.margins[((w < width) | (h < height) << 1) - 1] : 255;
        if (!mastered) {
            // The survey and the drawer in the heap, as the decoders' state: this runs in a
            // chapter's layout.
            auto survey = std::make_unique<Survey>();
            rowOutput = survey.get();
            decodeAndScaleUnguarded(1, 1);   // the least size the decoder gives
            rowOutput = nullptr;
            imageWidth = sourceW;
            imageHeight = sourceH;
            if (!survey->pixels) {
                ESP_LOGE(TAG, "Nothing decoded of %s; the picture is left out", imagePath.c_str());
                return;
            }
            flat = flatPicture(survey->histogram, survey->pixels);
            if (margins) marginGray = survey->margin(w < width, h < height);
        }
        Ditherer ditherer(w, flat);
        renderer.beginPicture(startX, startY, areaW, areaH);
        if (margins) {
            uint8_t level = ditherer.solid(marginGray);
            renderer.fillPicture(startX, startY, width, top, level);
            renderer.fillPicture(startX, startY + top + h, width, height - top - h, level);
            renderer.fillPicture(startX, startY + top, left, h, level);
            renderer.fillPicture(startX + left + w, startY + top, width - left - w, h, level);
        }
        auto drawer = std::make_unique<BandDrawer>(renderer, startX + left, startY + top, top, std::move(ditherer), w);
        rowOutput = drawer.get();
        decodeAndScaleUnguarded(w, h);
        ESP_LOGI(TAG, "%s drawn in bands%s, %dx%d into %dx%d", imagePath.c_str(), mastered ? " from its master" : "",
                 sourceW, sourceH, w, h);
    } catch (const std::bad_alloc &) {
        Memory::report(imagePath.c_str(), "out of memory; the picture is left out");
        renderer.fillPicture(startX, startY, areaW, areaH, 255);
    }
    imageWidth = sourceW;
    imageHeight = sourceH;
}

namespace {
struct DitheredPicture {
    std::string key;
    std::vector<uint8_t> data;
    int width, height;
    uint64_t used;   // in the cache pool's order of use
    int pins = 0;    // being drawn (drawDithered): not given up, its pixels lent out
};
// A list, so a picture being drawn stays where it is while others are given up around it.
std::list<DitheredPicture> ditheredPictures;
// At most this much, least recently used first out: 3 MB, where the sweep of the library's
// reading on the host found larger gained nothing but for one graphic novel, and 1.5 MB cost
// books of pictures 4 to 5% reopened (ISSUES.md, cache sizes). Without PSRAM, as much as the
// cache pool, which they share with the other caches of content (cachePool.h).
CacheStats::Counter ditheredStats("dithered pictures", BOARD_PSRAM ? 3 * 1024 * 1024 : BOARD_CACHE_POOL);   // its cap
struct DitheredMember : CachePool::Member {
    DitheredMember() : CachePool::Member(ditheredStats, 0) {}
    // The least recently used picture not being drawn.
    std::list<DitheredPicture>::iterator oldestPicture()
    {
        auto oldest = ditheredPictures.end();
        for (auto p = ditheredPictures.begin(); p != ditheredPictures.end(); ++p)
            if (!p->pins && (oldest == ditheredPictures.end() || p->used < oldest->used)) oldest = p;
        return oldest;
    }
    uint64_t oldest() override
    {
        auto oldest = oldestPicture();
        return oldest == ditheredPictures.end() ? UINT64_MAX : oldest->used;
    }
    void evictOldest() override
    {
        auto oldest = oldestPicture();
        if (oldest == ditheredPictures.end()) return;
        CachePool::removed(*this, oldest->data.size());
        ditheredPictures.erase(oldest);
        ditheredStats.holds(held, ditheredPictures.size());
    }
} ditheredMember;

std::string ditheredKey(const std::string &book, const std::string &picture, int width, int height, bool page)
{
    char settings[64];
    snprintf(settings, sizeof settings, "|%d|%d|%d|%d|%d|%d|%d", width, height, (int)page, pictureExponent, pictureDeadZone,
             grayReflectance[0], grayReflectance[1]);
    return book + "|" + picture + settings;
}
} // namespace

bool Image::drawDithered(Renderer &renderer, int x, int y, int width, int height, bool page)
{
    std::string key = ditheredKey(basePath, imagePath, width, height, page);
    for (auto &picture : ditheredPictures)
        if (picture.key == key) {
            ditheredStats.hit();
            picture.used = CachePool::tick();
            imageData.swap(picture.data);
            imageWidth = picture.width;
            imageHeight = picture.height;
            // Pinned while it is drawn, its pixels lent: the others may be given up meanwhile.
            picture.pins++;
            struct Return {
                std::vector<uint8_t> &lent, &cached;
                int &pins;
                ~Return() { lent.swap(cached); pins--; }
            } giveBack{imageData, picture.data, picture.pins};
            renderer.drawImage(*this, x, y);
            return true;
        }
    ditheredStats.miss();
    return false;
}

void Image::keepDithered(int width, int height, bool page)
{
    size_t bytes = imageData.size();
    // The least recently used pictures past the cap, and of the pool's caches past its budget,
    // give way.
    if (!bytes || !CachePool::makeRoom(ditheredMember, bytes)) return;
    // Only the entry and its key are allocated, the pixels moved in; one that cannot be had
    // leaves the picture unkept, drawn all the same.
    // The key is made before the list's node, so a release while either is allocated finds the
    // list whole.
    try {
        std::string key = ditheredKey(basePath, imagePath, width, height, page);
        ditheredPictures.push_back({std::move(key), std::move(imageData), imageWidth, imageHeight, CachePool::tick()});
    } catch (const std::bad_alloc &) {
        return;
    }
    CachePool::added(ditheredMember, bytes);
    ditheredStats.holds(ditheredMember.held, ditheredPictures.size());
}

bool Image::forgetDithered()
{
    PictureNames().swap(unconvertible);   // another book's
    PictureNames().swap(uncached);
    // All but a picture being drawn, which stays until it is given back.
    bool held = false;
    for (auto p = ditheredPictures.begin(); p != ditheredPictures.end();)
        if (p->pins) ++p;
        else {
            CachePool::removed(ditheredMember, p->data.size());
            p = ditheredPictures.erase(p);
            held = true;
        }
    if (held) ditheredStats.dropped();
    ditheredStats.holds(ditheredMember.held, ditheredPictures.size());
    return held;
}

Image::~Image()
{
    if(zipOwned && zip!=nullptr)
    {
        delete zip;
        zip = nullptr;
    }
}