#include "profile.h"
#include "imageHandler.h"
#include "device.h"
#include "esp_heap_caps.h"  // for heap_caps_get_free_size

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

static const char *TAG = "Image";

// Without C++ exceptions, a std::vector that cannot be allocated aborts, so a picture's large
// buffers are checked first: whether bytes fit in the largest free block, with room left for
// the rest of the page.
static bool fits(size_t bytes)
{
    return heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) >= bytes + 64 * 1024;
}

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
constexpr size_t INTERNAL_SPARE = 64 * 1024;
void *fastAlloc(size_t bytes)
{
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
        if (!p) abort(); // as operator new does when memory runs out
        return p;
    }
    void deallocate(T *p, size_t) { heap_caps_free(p); }
    bool operator==(const FastAllocator &) const { return true; }
    bool operator!=(const FastAllocator &) const { return false; }
};
template <typename T> using FastVector = std::vector<T, FastAllocator<T>>;

struct Taps {
    int span = 0;              // taps per output pixel, the most any needs
    FastVector<int> first;     // the first source pixel of each output pixel's taps
    FastVector<int> count;     // and how many it has, fewer at the edges
    FastVector<int16_t> weight; // span weights per output pixel, summing to 1 << WEIGHT_BITS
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

Taps lanczosTaps(int source, int target)
{
    Taps taps;
    float scale = (float)source / target, widen = std::max(scale, 1.0f), support = 3 * widen;
    taps.span = std::min(source, (int)ceilf(support) * 2 + 1);
    taps.first.resize(target);
    taps.count.resize(target);
    taps.weight.assign((size_t)target * taps.span, 0);
    std::vector<float> w(taps.span);
    for (int i = 0; i < target; i++) {
        float center = (i + 0.5f) * scale;
        int lo = std::max(0, (int)floorf(center - support));
        int hi = std::min(source, (int)ceilf(center + support));
        if (hi - lo > taps.span) {
            // Keep the span centered on the pixel when rounding gives one tap too many.
            lo = std::max(0, std::min(lo + (hi - lo - taps.span + 1) / 2, source - taps.span));
            hi = lo + taps.span;
        }
        float total = 0;
        for (int j = lo; j < hi; j++) total += w[j - lo] = lanczos3((j + 0.5f - center) / widen);
        int16_t *out = &taps.weight[(size_t)i * taps.span];
        int sum = 0, largest = 0;
        for (int j = lo; j < hi; j++) {
            out[j - lo] = (int16_t)lroundf(w[j - lo] / total * (1 << WEIGHT_BITS));
            sum += out[j - lo];
            if (out[j - lo] > out[largest]) largest = j - lo;
        }
        // Rounding must not change the sum, or a flat area would shift gray.
        out[largest] += (1 << WEIGHT_BITS) - sum;
        taps.first[i] = lo;
        taps.count[i] = hi - lo;
    }
    return taps;
}

// sRGB to linear light, and back through a table made by searching the same one, so a gray
// that is not resized comes back unchanged.
const uint16_t *toLinear()
{
    static uint16_t table[256];
    if (table[255] == 0)
        for (int v = 0; v < 256; v++) {
            double c = v / 255.0;
            c = c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
            table[v] = (uint16_t)lround(c * LINEAR_MAX);
        }
    return table;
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
// for each pixel a resize wrote. Null if it cannot be allocated, when each is searched.
const uint8_t *srgbTable()
{
    static uint8_t *table;
    static bool tried;
    if (!tried) {
        tried = true;
        table = (uint8_t *)heap_caps_malloc(LINEAR_MAX + 1, MALLOC_CAP_SPIRAM);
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
    const uint8_t *table = srgbTable();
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
        const int16_t *w = &taps.weight[(size_t)i * taps.span];
        const uint16_t *s = source + taps.first[i];
        int32_t sum = 0;
        for (int k = 0; k < taps.count[i]; k++) sum += s[k] * w[k];
        sum = (sum + (1 << (WEIGHT_BITS - 1))) >> WEIGHT_BITS;
        target[i] = (uint16_t)std::min(std::max(sum, (int32_t)0), (int32_t)LINEAR_MAX);
    }
}

// Filter the columns of a linear image of width by sourceH pixels into sRGB values,
// targetH rows of them. An output row is the weighted sum of whole source rows, so memory is
// read in order: down a column, each pixel was a separate line of the PSRAM's cache.
bool filterColumns(const uint16_t *rows, int width, int sourceH, uint8_t *target, int targetH)
{
    if (targetH == sourceH) {
        for (size_t i = 0; i < (size_t)width * sourceH; i++) target[i] = toSRGB(rows[i]);
        return true;
    }
    Taps taps = lanczosTaps(sourceH, targetH);
    int32_t *sums = (int32_t *)fastAlloc(width * sizeof(int32_t));
    if (!sums) return false;
    for (int i = 0; i < targetH; i++) {
        const int16_t *w = &taps.weight[(size_t)i * taps.span];
        memset(sums, 0, width * sizeof(int32_t));
        for (int k = 0; k < taps.count[i]; k++) {
            const uint16_t *row = rows + (size_t)(taps.first[i] + k) * width;
            int32_t weight = w[k];
            for (int x = 0; x < width; x++) sums[x] += row[x] * weight;
        }
        uint8_t *out = target + (size_t)i * width;
        for (int x = 0; x < width; x++) out[x] = toSRGB((sums[x] + (1 << (WEIGHT_BITS - 1))) >> WEIGHT_BITS);
    }
    heap_caps_free(sums);
    return true;
}

// Resize a whole gray image; null when the result cannot be allocated.
uint8_t *resample(const uint8_t *source, int sourceW, int sourceH, int targetW, int targetH)
{
    uint16_t *rows = (uint16_t *)heap_caps_malloc((size_t)targetW * sourceH * sizeof(uint16_t), MALLOC_CAP_8BIT);
    uint16_t *line = (uint16_t *)fastAlloc((size_t)sourceW * sizeof(uint16_t));
    uint8_t *out = (uint8_t *)heap_caps_malloc((size_t)targetW * targetH, MALLOC_CAP_8BIT);
    bool ok = rows && line && out;
    if (ok) {
        Taps taps;
        if (targetW != sourceW) taps = lanczosTaps(sourceW, targetW);
        for (int y = 0; y < sourceH; y++) {
            uint16_t *row = rows + (size_t)y * targetW;
            linearizeRow(source + (size_t)y * sourceW, sourceW, targetW != sourceW ? line : row);
            if (targetW != sourceW) filterRow(line, row, taps);
        }
        ok = filterColumns(rows, targetW, sourceH, out, targetH);
    }
    free(rows);
    heap_caps_free(line);
    if (!ok) {
        free(out);
        return nullptr;
    }
    return out;
}

} // namespace

struct PNGContext {
    uint16_t* out;        // the rows at the target width, in linear light
    int outW;
    int outH;

    int srcW;
    int srcH;

    int hasAlpha;         // a tRNS chunk was read
    uint32_t transparent; // its transparent gray or RGB value, for images without a palette

    const Taps* taps;     // the horizontal filter, when the width changes
    uint8_t* row;         // a row at the source's width
    uint16_t* line;       // and in linear light
    int paletteSize;      // entries of paletteGray made, from the first row, or 0
    uint8_t paletteGray[256]; // each palette entry's pixel as pngPixel gives it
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
static uint8_t pngPixel(const PNGDRAW* d, const PNGContext* ctx, int x)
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
    return (gray * alpha + 255 * (255 - alpha) + 127) / 255;
}

// Each row is filtered to the output's width as it is decoded, so a large image is never
// held at its full width; decodePNGAndScale then filters the columns.
void pngLineCallback(PNGDRAW* pDraw)
{
    PNGContext* ctx = s_pngCtx;
    if (!ctx || !ctx->out) return;
    int y = pDraw->y;
    if (y >= ctx->outH) return;

    uint16_t* out = &ctx->out[(size_t)y * ctx->outW];
    // The common kinds without the general case's work for each pixel: a palette's entries
    // looked up (a pixel of each made once, through pngPixel), and 8-bit gray or color
    // without transparency.
    const uint8_t* pixels = pDraw->pPixels;
    if (pDraw->iPixelType == PNG_PIXEL_INDEXED) {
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
    linearizeRow(ctx->row, ctx->srcW, ctx->taps ? ctx->line : out);
    if (ctx->taps) filterRow(ctx->line, out, *ctx->taps);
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

struct JpegDecodeContext {
    uint8_t* output;
    int width;
    int height;
};

static int jpegDrawCallback(JPEGDRAW* pDraw)
{
    if (!pDraw || !pDraw->pPixels || !pDraw->pUser || pDraw->iBpp != 8) {
        return 0; // Abort decoding
    }

    auto* ctx = static_cast<JpegDecodeContext*>(pDraw->pUser);
    auto* src = reinterpret_cast<const uint8_t*>(pDraw->pPixels);

    // iWidth is the source row stride. iWidthUsed is the valid width
    // of the block, which can be smaller at the right edge.
    for (int y = 0; y < pDraw->iHeight; ++y) {
        const int dstY = pDraw->y + y;

        if (dstY < 0 || dstY >= ctx->height) {
            continue;
        }

        const int dstX = pDraw->x;
        if (dstX >= ctx->width) {
            continue;
        }

        const int copyWidth =
            (dstX < 0)
                ? (pDraw->iWidthUsed + dstX)
                : pDraw->iWidthUsed;

        const int srcX = (dstX < 0) ? -dstX : 0;
        const int actualWidth =
            (copyWidth < ctx->width - (dstX < 0 ? 0 : dstX))
                ? copyWidth
                : ctx->width - (dstX < 0 ? 0 : dstX);

        if (actualWidth <= 0) {
            continue;
        }

        memcpy(
            ctx->output + dstY * ctx->width + (dstX < 0 ? 0 : dstX),
            src + y * pDraw->iWidth + srcX,
            actualWidth
        );
    }

    return 1; // Continue decoding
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

void Image::prepare()
{
    format = detectFormat(imagePath);
    if (format != ImageFormat::JPEG && format != ImageFormat::PNG) {
        ESP_LOGE(TAG, "Unsupported image format: %s", imagePath.c_str());
        return;
    }
    ProfileSpan span(PROFILE_IMAGE_SIZE);
    ImageGeometry geometry(format);
    if (basePath.empty()) {
        FILE *file = fopen(imagePath.c_str(), "rb");
        if (!file) return;
        uint8_t chunk[512];
        size_t n;
        while ((n = fread(chunk, 1, sizeof chunk, file)) > 0 && geometry.feed(chunk, n)) {}
        fclose(file);
    } else {
        if (zip == nullptr) {
            zipOwned = true;
            zip = new ZipFile(basePath.c_str());
        }
        // Stopped by the callback once the size is known, which extract_to reports as failing.
        zip->extract_to(imagePath.c_str(), [&](size_t, const uint8_t *data, size_t n) { return geometry.feed(data, n); });
    }
    if (!geometry.done || geometry.width <= 0 || geometry.height <= 0 || geometry.width > 10000 || geometry.height > 10000) {
        ESP_LOGE(TAG, "No size read from %s", imagePath.c_str());
        return;
    }
    imageWidth = geometry.width;
    imageHeight = geometry.height;
    ESP_LOGI(TAG, "%s dimensions: %dx%d", format == ImageFormat::JPEG ? "JPEG" : "PNG", imageWidth, imageHeight);
}


void Image::decodeAndScale(int targetW, int targetH)
{
    ProfileSpan span(PROFILE_IMAGE);
    format = detectFormat(imagePath);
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


void Image::decodeJPEGAndScale(int targetW, int targetH)
{
    uint8_t* data = nullptr;
    size_t size = 0;
ESP_LOGI(TAG, "timestamp 01 %d %d",1,esp_timer_get_time());
    // ---------- Load JPEG ----------
    if (basePath.empty()) {
        FILE* file = fopen(imagePath.c_str(), "rb");
        if (!file) {
            ESP_LOGE(TAG, "Could not open JPEG: %s", imagePath.c_str());
            return;
        }

        fseek(file, 0, SEEK_END);
        size = ftell(file);
        fseek(file, 0, SEEK_SET);

        if (size == 0 || size > static_cast<size_t>(INT_MAX)) {
            ESP_LOGE(TAG, "Invalid JPEG file size: %zu", size);
            fclose(file);
            return;
        }

        data = static_cast<uint8_t*>(malloc(size));
        if (!data) {
            ESP_LOGE(TAG, "JPEG malloc failed (%zu bytes)", size);
            fclose(file);
            return;
        }

        if (fread(data, 1, size, file) != size) {
            ESP_LOGE(TAG, "Failed to read JPEG");
            free(data);
            fclose(file);
            return;
        }

        fclose(file);
    } else {
            if(zip==nullptr) 
            {
                zipOwned = true;
                zip = new ZipFile(basePath.c_str());
            }
                data = zip->read_file_to_memory(imagePath.c_str(), &size);
                if (!data || size == 0 || size > static_cast<size_t>(INT_MAX)) {
                    ESP_LOGE(TAG, "JPEG read from zip failed or invalid size");
                    free(data);
                    return;
                }
    }
ESP_LOGI(TAG, "timestamp 02 %d %d",1,esp_timer_get_time());
    // ---------- Open JPEG ----------
    JPEGDEC jpeg;

    if (!jpeg.openRAM(data,
            static_cast<int>(size),
            jpegDrawCallback)) {
        ESP_LOGE(TAG, "JPEGDEC open failed: %d", jpeg.getLastError());
        free(data);
        return;
    }
    const bool progressive = jpeg.getJPEGType() == JPEG_MODE_PROGRESSIVE;
    if (progressive) {
        // JPEGDEC draws only the first scan of a progressive JPEG, at an eighth of its
        // size, so decode the whole image with stb_image instead. That holds every
        // component's coefficients at once, about 12 bytes a pixel, so a large picture
        // may not fit: then the first scan, scaled up, is drawn rather than nothing.
        jpeg.close();
        if (decodeWithStb(data, size, targetW, targetH)) {
            free(data);
            return;
        }
        ESP_LOGW(TAG, "Drawing the progressive JPEG's first scan instead");
        if (!jpeg.openRAM(data, static_cast<int>(size), jpegDrawCallback)) {
            ESP_LOGE(TAG, "JPEGDEC open failed: %d", jpeg.getLastError());
            free(data);
            return;
        }
    }
ESP_LOGI(TAG, "timestamp 03 %d %d",1,esp_timer_get_time());
    // Must be set AFTER openRAM().
    jpeg.setPixelType(EIGHT_BIT_GRAYSCALE);

    const int srcW = jpeg.getWidth();
    const int srcH = jpeg.getHeight();

    // ---------- Choose decoder scale ----------
    // JPEGDEC uses option flags 0, 2, 4 and 8 for
    // full, half, quarter and eighth resolution.
    int scale = progressive ? 3 : 0;

    while (scale < 3 &&
           (srcW >> (scale + 1)) >= targetW &&
           (srcH >> (scale + 1)) >= targetH) {
        scale++;
    }

    // When the decoded picture would not fit in memory, decode it smaller, as JPEGDEC scales
    // as it decodes, and resize it up: a softer picture rather than none.
    auto decodedBytes = [&](int s) {
        int d = 1 << s;
        return (size_t)((srcW + d - 1) / d) * ((srcH + d - 1) / d);
    };
    while (scale < 3 && !fits(decodedBytes(scale))) scale++;

    const int divisor = 1 << scale;
    const int decodeOptions = (scale == 0) ? 0 : divisor;

    // Account for partial blocks at the image edges.
    const int outW = (srcW + divisor - 1) / divisor;
    const int outH = (srcH + divisor - 1) / divisor;

    if (outW <= 0 || outH <= 0 ||
        outW > 10000 || outH > 10000 ||
        static_cast<size_t>(outW) * outH > 4'000'000) {
        ESP_LOGE(TAG, "Invalid JPEG decode size %dx%d", outW, outH);
        jpeg.close();
        free(data);
        return;
    }
ESP_LOGI(TAG, "timestamp 05 %d %d",1,esp_timer_get_time());
    // ---------- Allocate output ----------
    if (!fits((size_t)outW * outH)) {
        ESP_LOGE(TAG, "JPEG of %dx%d left out: %dx%d does not fit in memory", srcW, srcH, outW, outH);
        jpeg.close();
        free(data);
        return;
    }
    std::vector<uint8_t> decodeBuffer(outW * outH);

    JpegDecodeContext ctx {
        decodeBuffer.data(),
        outW,
        outH
    };

    jpeg.setUserPointer(&ctx);
ESP_LOGI(TAG, "timestamp 06 %d %d",1,esp_timer_get_time());
    // Keep decoder output blocks small to limit temporary memory use.
    //jpeg.setMaxOutputSize(1);

    // ---------- Decode ----------
    const int result = jpeg.decode(0, 0, decodeOptions);
    const int error = jpeg.getLastError();
ESP_LOGI(TAG, "timestamp 07 %d %d",1,esp_timer_get_time());
    jpeg.close();
    free(data);

    if (!result) {
        ESP_LOGE(TAG, "JPEG decode failed: %d", error);
        return;
    }

    imageWidth = outW;
    imageHeight = outH;
    imageData.swap(decodeBuffer);
ESP_LOGI(TAG, "original scale: %dx%d (divisor=%d)",
             imageWidth, imageHeight, divisor);
    // ---------- Optional final resize ----------
    if (imageWidth != targetW || imageHeight != targetH) {
        scaleImage(targetW, targetH);
    }
ESP_LOGI(TAG, "timestamp 08 %d %d",1,esp_timer_get_time());
    ESP_LOGI(TAG, "JPEG decoded %dx%d (scale=%d)",
             imageWidth, imageHeight, scale);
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


// Decode a progressive JPEG with stb_image, which holds the whole image at once. Shrink it
// as JPEGDEC would, averaging down by a power of two up to 8, then scale it to the target
// size.
bool Image::decodeWithStb(const uint8_t *data, size_t size, int targetW, int targetH)
{
    int width, height, components;
    stbi_uc *pixels = stbi_load_from_memory(data, size, &width, &height, &components, 1);
    if (!pixels) {
        ESP_LOGE(TAG, "JPEG decode failed: %s", stbi_failure_reason());
        return false;
    }
    // stb_image holds the whole image, so resize it from there in one step.
    uint8_t *scaled = (width == targetW && height == targetH) ? nullptr
                      : resample(pixels, width, height, targetW, targetH);
    if (scaled) {
        imageData.assign(scaled, scaled + (size_t)targetW * targetH);
        free(scaled);
        imageWidth = targetW;
        imageHeight = targetH;
    } else {
        imageData.assign(pixels, pixels + (size_t)width * height);
        imageWidth = width;
        imageHeight = height;
        if (width != targetW || height != targetH) ESP_LOGE(TAG, "stb_image: resize to %dx%d failed", targetW, targetH);
    }
    stbi_image_free(pixels);
    ESP_LOGI(TAG, "JPEG decoded by stb_image %dx%d", width, height);
    return true;
}

void Image::decodePNGAndScale(int targetW, int targetH)
{
    char* data = nullptr;
    size_t size = 0;

    // --- Load PNG ---
    if (basePath.empty()) {
        FILE* f = fopen(imagePath.c_str(), "rb");
        if (!f) {
            ESP_LOGE(TAG, "Could not open PNG");
            return;
        }

        fseek(f, 0, SEEK_END);
        size = ftell(f);
        fseek(f, 0, SEEK_SET);

        data = (char*)malloc(size);
        if (!data) {
            ESP_LOGE(TAG, "PNG malloc failed");
            fclose(f);
            return;
        }

        fread(data, 1, size, f);
        fclose(f);
    } else {
            if(zip==nullptr) 
            {
                zipOwned = true;
                zip = new ZipFile(basePath.c_str());
            }
                data = (char*)zip->read_file_to_memory(imagePath.c_str(), &size);
                if (!data) {
                    ESP_LOGE(TAG, "PNG read from zip failed");
                    return;
                }

    }

    // PNGdec does not decode Adam7 interlaced PNGs (the interlace method, the last byte of
    // IHDR, at offset 28, is 1), so stb_image does: gray and alpha, composited over white
    // as the rows PNGdec decodes are, then resized as a whole.
    if (size > 28 && (uint8_t)data[28] == 1) {
        int width, height, channels;
        stbi_uc *pixels = stbi_load_from_memory((const stbi_uc *)data, (int)size, &width, &height, &channels, 2);
        free(data);
        if (!pixels) {
            ESP_LOGE(TAG, "Interlaced PNG decode failed: %s", stbi_failure_reason());
            return;
        }
        if (!fits((size_t)width * height)) {
            ESP_LOGE(TAG, "Interlaced PNG of %dx%d left out: it does not fit in memory", width, height);
            stbi_image_free(pixels);
            return;
        }
        std::vector<uint8_t> gray((size_t)width * height);
        for (size_t i = 0; i < gray.size(); i++) {
            unsigned v = pixels[2 * i], a = pixels[2 * i + 1];
            gray[i] = (v * a + 255 * (255 - a) + 127) / 255;
        }
        stbi_image_free(pixels);
        uint8_t *scaled = (width == targetW && height == targetH) ? nullptr
                          : resample(gray.data(), width, height, targetW, targetH);
        if (scaled) {
            imageData.assign(scaled, scaled + (size_t)targetW * targetH);
            free(scaled);
            imageWidth = targetW;
            imageHeight = targetH;
        } else {
            imageData.swap(gray);
            imageWidth = width;
            imageHeight = height;
        }
        ESP_LOGI(TAG, "Interlaced PNG decoded by stb_image %dx%d", width, height);
        return;
    }

    // --- Output buffer: the rows at the target width, in linear light ---
    size_t outSize = (size_t)targetW * imageHeight; // temporary: original height
    uint16_t* out = (uint16_t*)heap_caps_malloc(outSize * sizeof(uint16_t), MALLOC_CAP_8BIT);
    if (!out) {
        ESP_LOGE(TAG, "PNG output alloc failed");
        free(data);
        return;
    }

    // The decoder holds its inflate window and buffers, about 50 KB, so it is allocated
    // rather than put on the main task's 70 KB stack, which it nearly filled.
    std::unique_ptr<PNG> decoder(new (std::nothrow) PNG);
    if (!decoder) {
        ESP_LOGE(TAG, "PNG decoder alloc failed");
        free(data);
        free(out);
        return;
    }
    PNG &png = *decoder;

    // Rows are filtered to the target width as they are decoded; columns afterward.
    PNGContext ctx {
        .out      = out,
        .outW     = targetW,       // horizontal scale
        .outH     = imageHeight,   // keep natural height for now
        .srcW     = imageWidth,
        .srcH     = imageHeight,
        .hasAlpha = 0,
        .transparent = 0,
        .taps     = nullptr,
        .row      = nullptr,
        .line     = nullptr,
        .paletteSize = 0,
        .paletteGray = {}
    };
    Taps taps;
    FastVector<uint8_t> row(imageWidth);
    FastVector<uint16_t> line;
    ctx.row = row.data();
    if (targetW != imageWidth) {
        taps = lanczosTaps(imageWidth, targetW);
        line.resize(imageWidth);
        ctx.taps = &taps;
        ctx.line = line.data();
    }

    s_pngCtx = &ctx;

    int rc = png.openRAM((uint8_t*)data, (int)size, pngLineCallback);
    if (rc != PNG_SUCCESS) {
        ESP_LOGE(TAG, "PNG open failed: %d", rc);
        s_pngCtx = nullptr;
        free(data);
        free(out);
        return;
    }
    ctx.hasAlpha = png.hasAlpha();
    ctx.transparent = png.getTransparentColor();

    png.decode(nullptr, 0);
    png.close();

    s_pngCtx = nullptr;
    free(data);

    // --- The columns filtered to the target height, into imageData ---
    imageData.resize((size_t)targetW * targetH);
    if (!filterColumns(out, targetW, ctx.outH, imageData.data(), targetH)) {
        ESP_LOGE(TAG, "PNG column filter alloc failed");
        imageData.clear();
        free(out);
        return;
    }
    free(out);
    imageWidth  = targetW;
    imageHeight = targetH;

    ESP_LOGI(TAG, "PNG decoded %dx%d (final target %dx%d)", imageWidth, ctx.outH, targetW, targetH);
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

    uint8_t* dst = resample(imageData.data(), imageWidth, imageHeight, targetW, targetH);
    if (!dst) {
        ESP_LOGE(TAG, "scaleImage: malloc failed (%dx%d)", targetW, targetH);
        return;
    }

    // Commit atomically
    imageData.assign(dst, dst + newSize);
    free(dst);

    imageWidth  = targetW;
    imageHeight = targetH;

    ESP_LOGI(TAG, "Image scaled to %dx%d", targetW, targetH);
}


// Decode the image to fit a width by height page, keeping its proportions, and center it
// on the page in the average gray of its edges.
void Image::decodeToPage(int width, int height)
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
    if (!fits((size_t)width * height)) {
        ESP_LOGE(TAG, "Page of %dx%d for the picture does not fit in memory", width, height);
        return;
    }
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
void Image::floydSteinbergDither() {
    ESP_LOGI(TAG, "timestamp 010 %d %d",1,esp_timer_get_time());
    if (imageData.empty() || imageWidth == 0 || imageHeight == 0) {
        ESP_LOGE(TAG, "No image data available for dithering");
        return;
    }

    constexpr int WHITE = 4095;
    // Four levels: the panels' grays, as reflectances in linear light, by level of ink
    // (frame.h), as grayReflectance gives them.
    const int REFLECTANCE[4] = {WHITE, WHITE * grayReflectance[0] / 1000, WHITE * grayReflectance[1] / 1000, 0};
    const int BETWEEN[3] = {REFLECTANCE[0] + REFLECTANCE[1], REFLECTANCE[1] + REFLECTANCE[2], REFLECTANCE[2] + REFLECTANCE[3]};
    static int16_t linear[256];
    static int madeFor = -1;
    if (madeFor != pictureExponent) {
        madeFor = pictureExponent;
        for (int v = 0; v < 256; v++) {
            float c = v / 255.0f;
            if (pictureExponent) c = powf(c, pictureExponent / 10.0f);
            else c = c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
            linear[v] = (int16_t)lroundf(c * WHITE);
        }
    }
    // The dead zone is for pictures made of flat areas, screenshots and line art, whose most
    // common few grays (each with its neighbors, for a JPEG's noise) cover half the picture;
    // in a photograph or a gradient it would set runs of near grays alike, drawing bands.
    bool flat = false;
    {
        int x0 = contentWidth ? contentX : 0, y0 = contentWidth ? contentY : 0;
        int w = contentWidth ? contentWidth : imageWidth, h = contentWidth ? contentHeight : imageHeight;
        long histogram[256] = {};
        for (int y = y0; y < y0 + h; y++)
            for (int x = x0; x < x0 + w; x++) histogram[imageData[y * imageWidth + x]]++;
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
        flat = covered * 2 >= (long)w * h;
        ESP_LOGI(TAG, "dither %dx%d: %ld%% in three grays, %s", w, h, covered * 100 / std::max(1L, (long)w * h),
                 flat ? "flat, with the dead zone" : "without the dead zone");
    }
    const int deadZone = flat ? WHITE * pictureDeadZone / 1000 : 0;
    // The margins fillPage made: one solid gray, the nearest their fill's light.
    bool margins = contentWidth > 0 && (contentWidth < imageWidth || contentHeight < imageHeight);
    int marginLevel = 0;
    if (margins) {
        int twice = 2 * linear[imageData[0]];
        marginLevel = twice >= BETWEEN[0] ? 0 : twice >= BETWEEN[1] ? 1 : twice > BETWEEN[2] ? 2 : 3;
    }

    const int width = imageWidth;
    const int height = imageHeight;

    // Errors carried to this row and the next, with a column of slack at each end.
    std::vector<int32_t> currLine(width + 2, 0);
    std::vector<int32_t> nextLine(width + 2, 0);

    for (int y = 0; y < height; y++) {
        bool reverse = y & 1;
        int step = reverse ? -1 : 1;
        for (int i = 0; i < width; i++) {
            int x = reverse ? width - 1 - i : i;
            uint8_t &pixel = imageData[y * width + x];
            if (margins && (x < contentX || x >= contentX + contentWidth || y < contentY || y >= contentY + contentHeight)) {
                pixel = 255 - marginLevel * 85;
                continue;   // no error into the margin, nor out of it
            }
            int own = linear[pixel], value = own + currLine[x + 1];
            // Its ink, 0 white to 3 black: the nearest level, by the midpoints between them
            // (twice the value against their sums), a tie going to the lighter level, but
            // between dark gray and black to black.
            int twice = 2 * value;
            int level = twice >= BETWEEN[0] ? 0 : twice >= BETWEEN[1] ? 1 : twice > BETWEEN[2] ? 2 : 3;
            int quantized = REFLECTANCE[level];
            pixel = 255 - level * 85;   // white 255, light gray 170, dark gray 85, black 0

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
    ESP_LOGI(TAG, "timestamp 011 %d %d",1,esp_timer_get_time());
}

namespace {
struct DitheredPicture {
    std::string key;
    std::vector<uint8_t> data;
    int width, height;
    uint32_t used;
};
std::vector<DitheredPicture> ditheredPictures;
uint32_t ditheredUse = 0;
// At most this much, and only while PSRAM keeps this much free besides; least recently used
// first out.
const size_t DITHERED_BYTES = 1536 * 1024, DITHERED_SPARE = 2048 * 1024;

std::string ditheredKey(const std::string &book, const std::string &picture, int width, int height, bool page)
{
    char settings[64];
    snprintf(settings, sizeof settings, "|%d|%d|%d|%d|%d|%d|%d", width, height, (int)page, pictureExponent, pictureDeadZone,
             grayReflectance[0], grayReflectance[1]);
    return book + "|" + picture + settings;
}
} // namespace

bool Image::takeDithered(int width, int height, bool page)
{
    std::string key = ditheredKey(basePath, imagePath, width, height, page);
    for (auto &picture : ditheredPictures)
        if (picture.key == key) {
            // Copying it needs a block that large, as keeping it did.
            if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < picture.data.size() + DITHERED_SPARE / 4) return false;
            imageData = picture.data;
            imageWidth = picture.width;
            imageHeight = picture.height;
            picture.used = ++ditheredUse;
            return true;
        }
    return false;
}

void Image::keepDithered(int width, int height, bool page)
{
    size_t bytes = imageData.size();
    if (!bytes || bytes > DITHERED_BYTES) return;
    size_t held = 0;
    for (auto &picture : ditheredPictures) held += picture.data.size();
    while (!ditheredPictures.empty() &&
           (held + bytes > DITHERED_BYTES || heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < DITHERED_SPARE + bytes)) {
        auto oldest = std::min_element(ditheredPictures.begin(), ditheredPictures.end(),
                                       [](const DitheredPicture &a, const DitheredPicture &b) { return a.used < b.used; });
        held -= oldest->data.size();
        ditheredPictures.erase(oldest);
    }
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < DITHERED_SPARE + bytes) return;
    // The copy needs one block that large, and PSRAM can have room in all but no such block
    // after a chapter of pictures: a failed allocation aborts (no C++ exceptions), so the
    // picture is not kept unless the largest free block holds it with room to spare. Found
    // turning back to Pride and Prejudice's page-high Chapter I picture.
    if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < bytes + DITHERED_SPARE / 4) return;
    ditheredPictures.push_back({ditheredKey(basePath, imagePath, width, height, page), imageData, imageWidth, imageHeight, ++ditheredUse});
}

void Image::forgetDithered()
{
    std::vector<DitheredPicture>().swap(ditheredPictures);
}

Image::~Image()
{
    if(zipOwned && zip!=nullptr)
    {
        delete zip;
        zip = nullptr;
    }
}