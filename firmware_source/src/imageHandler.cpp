#include "imageHandler.h"
#include "esp_heap_caps.h"  // for heap_caps_get_free_size
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <algorithm>
#include <cmath>
#include "stb_image.h"

static const char *TAG = "Image";

struct PNGContext {
    uint8_t* out;
    int outW;
    int outH;

    int srcW;
    int srcH;

    int currentY;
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



void pngLineCallback(PNGDRAW* pDraw)
{
    PNGContext* ctx = s_pngCtx;
    if (!ctx || !ctx->out) return;
    ESP_LOGI(TAG,
        "PNGDRAW: y=%d | width=%d | pitch=%d | pixelType=%d | bpp=%d",
        pDraw->y,
        pDraw->iWidth,
        pDraw->iPitch,
        pDraw->iPixelType,
        pDraw->iBpp
    );
    int y = pDraw->y;
    if (y >= ctx->outH) return;

    uint8_t* src = (uint8_t*)pDraw->pPixels;

    // Bytes per pixel (PNGdec provides this)
    int bpp = pDraw->iPitch / pDraw->iWidth;

    for (int x = 0; x < ctx->outW; x++) {

        int srcX = (x * ctx->srcW) / ctx->outW;
        uint8_t gray = 0;

        if (bpp == 1) {
            // Grayscale
            gray = src[srcX];
        }
        else if (bpp == 2) {
            // Grayscale + Alpha
            uint8_t g = src[srcX * 2 + 0];
            uint8_t a = src[srcX * 2 + 1];

            // Alpha blend to white background
            gray = (g * a + 255 * (255 - a)) >> 8;
        }
        else if (bpp == 3) {
            // RGB
            uint8_t r = src[srcX * 3 + 0];
            uint8_t g = src[srcX * 3 + 1];
            uint8_t b = src[srcX * 3 + 2];

            gray = (r * 299 + g * 587 + b * 114) / 1000;
        }
        else if (bpp == 4) {
            // RGBA
            uint8_t r = src[srcX * 4 + 0];
            uint8_t g = src[srcX * 4 + 1];
            uint8_t b = src[srcX * 4 + 2];
            uint8_t a = src[srcX * 4 + 3];

            // Convert to grayscale first
            uint8_t lum = (r * 299 + g * 587 + b * 114) / 1000;

            // Alpha blend to white background
            gray = (lum * a + 255 * (255 - a)) >> 8;
        }

        ctx->out[y * ctx->outW + x] = gray;
    }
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

static int jpegDrawDiscard(JPEGDRAW* pDraw)
{
    return 1;
}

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

void Image::prepare()
{
    format = detectFormat(imagePath);

    if (format == ImageFormat::UNKNOWN) {
        ESP_LOGE(TAG, "Unsupported image format: %s", imagePath.c_str());
        return;
    }

    // ---- Load minimal data ----
    char* data = nullptr;
    size_t size = 0;

    auto loadData = [&](size_t minSize) -> bool {
        if (basePath.empty()) {
            FILE* file = fopen(imagePath.c_str(), "rb");
            if (!file) return false;

            fseek(file, 0, SEEK_END);
            size = ftell(file);
            fseek(file, 0, SEEK_SET);

            if (size < minSize) {
                fclose(file);
                return false;
            }

            data = (char*)malloc(size);
            if (!data) {
                fclose(file);
                return false;
            }

            fread(data, 1, size, file);
            fclose(file);
        } else {
            
            if(zip==nullptr) 
            {
                zipOwned = true;
                zip = new ZipFile(basePath.c_str());
            }
                data = (char*)zip->read_file_to_memory(imagePath.c_str(), &size);
                if (!data || size < minSize) {
                    return false;
                }
        }
        return true;
    };

    // // ============================
    // // JPEG
    // // ============================
    // if (format == ImageFormat::JPEG) {
    //     constexpr size_t WORK_BUF_SIZE = 8000;
    //     uint8_t work_buf[WORK_BUF_SIZE];
    //     JDEC jd;

    //     if (!loadData(256)) {
    //         ESP_LOGE(TAG, "Failed to load JPEG header");
    //         return;
    //     }

    //     JpegContext ctx {
    //         { reinterpret_cast<const uint8_t*>(data), size, 0 },
    //         { nullptr, 0, 0 }
    //     };

    //     JRESULT res = jd_prepare(&jd, in_func, work_buf, WORK_BUF_SIZE, &ctx);
    //     free(data);

    //     if (res != JDR_OK) {
    //         ESP_LOGE(TAG, "JPEG prepare failed: %d", res);
    //         return;
    //     }

    //     imageWidth  = jd.width;
    //     imageHeight = jd.height;

    //     ESP_LOGI(TAG, "JPEG dimensions: %dx%d", imageWidth, imageHeight);
    //     return;
    // }

    // ============================
// JPEG
// ============================
    if (format == ImageFormat::JPEG) {

        if (!loadData(256)) {
            ESP_LOGE(TAG, "Failed to load JPEG");
            return;
        }

        JPEGDEC jpeg;

        if (!jpeg.openRAM(
                reinterpret_cast<uint8_t*>(data),
                static_cast<int>(size),
                jpegDrawDiscard)) {

            ESP_LOGE(TAG, "JPEGDEC open failed");
            free(data);
            return;
        }

        imageWidth  = jpeg.getWidth();
        imageHeight = jpeg.getHeight();

        ESP_LOGI(TAG, "JPEG dimensions: %dx%d",
                imageWidth, imageHeight);

        jpeg.close();
        free(data);

        return;
    }

    // ============================
    // PNG
    // ============================
    if (format == ImageFormat::PNG) {
        // Only need first 24 bytes
        if (!loadData(24)) {
            ESP_LOGE(TAG, "Failed to load PNG header");
            return;
        }

        const uint8_t* p = reinterpret_cast<const uint8_t*>(data);

        // PNG signature check
        static const uint8_t pngSig[8] =
            { 0x89, 'P','N','G', 0x0D,0x0A,0x1A,0x0A };

        if (memcmp(p, pngSig, 8) != 0) {
            ESP_LOGE(TAG, "Invalid PNG signature");
            free(data);
            return;
        }

        // IHDR width/height (big-endian)
        imageWidth  = (p[16] << 24) | (p[17] << 16) | (p[18] << 8) | p[19];
        imageHeight = (p[20] << 24) | (p[21] << 16) | (p[22] << 8) | p[23];

        free(data);

        if (imageWidth <= 0 || imageHeight <= 0 ||
            imageWidth > 10000 || imageHeight > 10000) {
            ESP_LOGE(TAG, "Invalid PNG dimensions: %dx%d", imageWidth, imageHeight);
            return;
        }

        ESP_LOGI(TAG, "PNG dimensions: %dx%d", imageWidth, imageHeight);
        return;
    }
}


void Image::decodeAndScale(int targetW, int targetH)
{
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
    if (jpeg.getJPEGType() == JPEG_MODE_PROGRESSIVE) {
        // JPEGDEC draws only the first scan of a progressive JPEG, at an eighth of its
        // size, so decode the whole image with stb_image instead.
        jpeg.close();
        decodeWithStb(data, size, targetW, targetH);
        free(data);
        return;
    }
ESP_LOGI(TAG, "timestamp 03 %d %d",1,esp_timer_get_time());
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
void Image::decodeWithStb(const uint8_t *data, size_t size, int targetW, int targetH)
{
    int width, height, components;
    stbi_uc *pixels = stbi_load_from_memory(data, size, &width, &height, &components, 1);
    if (!pixels) {
        ESP_LOGE(TAG, "JPEG decode failed: %s", stbi_failure_reason());
        return;
    }
    int scale = 0;
    while (scale < 3 && (width >> (scale + 1)) >= targetW && (height >> (scale + 1)) >= targetH)
        scale++;
    int factor = 1 << scale, outW = width >> scale, outH = height >> scale;
    imageData.resize((size_t)outW * outH);
    for (int y = 0; y < outH; y++)
        for (int x = 0; x < outW; x++) {
            int sum = 0;
            for (int dy = 0; dy < factor; dy++)
                for (int dx = 0; dx < factor; dx++)
                    sum += pixels[(y * factor + dy) * width + x * factor + dx];
            imageData[y * outW + x] = sum >> (2 * scale);
        }
    stbi_image_free(pixels);
    imageWidth = outW;
    imageHeight = outH;
    if (imageWidth != targetW || imageHeight != targetH)
        scaleImage(targetW, targetH);
    ESP_LOGI(TAG, "JPEG decoded by stb_image %dx%d (scale=%d)", width, height, scale);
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

    // --- Output buffer ---
    size_t outSize = targetW * imageHeight; // temporary: original height
    uint8_t* out = (uint8_t*)heap_caps_malloc(outSize, MALLOC_CAP_8BIT);
    if (!out) {
        ESP_LOGE(TAG, "PNG output alloc failed");
        free(data);
        return;
    }

    PNG png;

    // Set up context: horizontal scaling only
    PNGContext ctx {
        .out      = out,
        .outW     = targetW,       // horizontal scale
        .outH     = imageHeight,   // keep natural height for now
        .srcW     = imageWidth,
        .srcH     = imageHeight,
        .currentY = 0
    };

    s_pngCtx = &ctx;

    int rc = png.openRAM((uint8_t*)data, (int)size, pngLineCallback);
    if (rc != PNG_SUCCESS) {
        ESP_LOGE(TAG, "PNG open failed: %d", rc);
        s_pngCtx = nullptr;
        free(data);
        free(out);
        return;
    }

    png.decode(nullptr, 0);
    png.close();

    s_pngCtx = nullptr;
    free(data);

    // --- Copy decoded horizontal scale into imageData ---
    imageWidth  = targetW;
    imageHeight = ctx.outH;
    imageData.assign(out, out + targetW * ctx.outH);
    free(out);

    // --- Now scale vertically to targetH if needed ---
    if (imageHeight != targetH) {
        scaleImage(targetW, targetH);
    }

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

    uint8_t* dst = (uint8_t*)heap_caps_malloc(newSize, MALLOC_CAP_8BIT);
    if (!dst) {
        ESP_LOGE(TAG, "scaleImage: malloc failed (%dx%d)", targetW, targetH);
        return;
    }

    const int FP_SHIFT = 16;
    const int FP_ONE   = 1 << FP_SHIFT;

    int xRatio = ((imageWidth  - 1) << FP_SHIFT) / targetW;
    int yRatio = ((imageHeight - 1) << FP_SHIFT) / targetH;

    for (int y = 0; y < targetH; y++) {
        int srcY = (y * yRatio) >> FP_SHIFT;
        int yFrac = (y * yRatio) & (FP_ONE - 1);
        int dstRow = y * targetW;

        int srcRow = srcY * imageWidth;
        int srcRowNext = (srcY + 1 < imageHeight)
                           ? (srcY + 1) * imageWidth
                           : srcRow;

        for (int x = 0; x < targetW; x++) {
            int srcX = (x * xRatio) >> FP_SHIFT;
            int xFrac = (x * xRatio) & (FP_ONE - 1);

            int a = imageData[srcRow + srcX];
            int b = (srcX + 1 < imageWidth) ? imageData[srcRow + srcX + 1] : a;
            int c = imageData[srcRowNext + srcX];
            int d = (srcX + 1 < imageWidth) ? imageData[srcRowNext + srcX + 1] : c;

            int top    = a + (((b - a) * xFrac) >> FP_SHIFT);
            int bottom = c + (((d - c) * xFrac) >> FP_SHIFT);
            int value  = top + (((bottom - top) * yFrac) >> FP_SHIFT);

            dst[dstRow + x] = (uint8_t)value;
        }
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

// Center the image on a width by height page, filling the margins with the average gray
// of the image's edges that meet them. Once dithered, the image then seems to fill the page.
void Image::fillPage(int width, int height)
{
    if (imageData.empty() || imageWidth == 0 || imageHeight == 0) return;
    if (imageWidth >= width && imageHeight >= height) return;
    long sum = 0, count = 0;
    if (imageWidth < width)
        for (int y = 0; y < imageHeight; y++) {
            sum += imageData[y * imageWidth] + imageData[y * imageWidth + imageWidth - 1];
            count += 2;
        }
    if (imageHeight < height)
        for (int x = 0; x < imageWidth; x++) {
            sum += imageData[x] + imageData[(imageHeight - 1) * imageWidth + x];
            count += 2;
        }
    uint8_t fill = sum / count;
    int left = (width - std::min(imageWidth, width)) / 2, top = (height - std::min(imageHeight, height)) / 2;
    std::vector<uint8_t> page(width * height, fill);
    for (int y = 0; y < std::min(imageHeight, height); y++)
        memcpy(&page[(top + y) * width + left], &imageData[y * imageWidth], std::min(imageWidth, width));
    imageData.swap(page);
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
    static int16_t linear[256];
    if (linear[255] == 0)
        for (int v = 0; v < 256; v++) {
            float c = v / 255.0f;
            c = c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
            linear[v] = (int16_t)lroundf(c * WHITE);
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
            int value = linear[pixel] + currLine[x + 1];
            int quantized = value < WHITE / 2 ? 0 : WHITE;
            pixel = quantized ? 255 : 0;

            // Spread the error, in sixteenths, ahead on this row and to the row below.
            int error = value - quantized;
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

Image::~Image()
{
    if(zipOwned && zip!=nullptr)
    {
        delete zip;
        zip = nullptr;
    }
}