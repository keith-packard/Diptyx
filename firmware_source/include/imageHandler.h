#pragma once
#include <stdlib.h>
#include <string>
#include <vector>
#include "esp_log.h"
#include "ZipFile.h"
#include "tjpgd.h"
#include "esp_timer.h"


#include <JPEGDEC.h>
// JPEGDEC and PNGdec define the same byte order macros, spaced differently, which C counts as
// a redefinition; PNGdec's are the ones left defined. So does REGISTER_WIDTH, which JPEGDEC
// sets to 64 on a 64-bit host (the simulator, layout-check) and PNGdec always to 32; only
// JPEGDEC's own source (jpeg.inl) uses it, so neither value is used after both are read.
#undef INTELSHORT
#undef INTELLONG
#undef MOTOSHORT
#undef MOTOLONG
#undef REGISTER_WIDTH
#include "PNGdec.h"
#undef Trace

enum class ImageFormat {
    JPEG,
    PNG,
    UNKNOWN
};

// Every linear value's sRGB value (32 KB, made at the first call, kept as long as the
// firmware runs), or null when it cannot be allocated. Called at startup, so it lies at the
// heap's bottom rather than wherever the heap had room when the first picture was resized.
const uint8_t *srgbTable();

class Image {

public:
    Image (std::string imagePath,std::string basePath);
    ~Image();
    ImageFormat format = ImageFormat::UNKNOWN;
    void prepare();
    // A picture that runs out of memory is left with no data, which draws nothing.
    void decodeAndScale(int newWidth, int newHeight);
    void decodeAndScaleUnguarded(int newWidth, int newHeight);
    void decodePNGAndScale(int targetW, int targetH);
    bool decodeWithStb(class ByteSource &source, int shift, int targetW, int targetH);
    void decodeJPEGAndScale(int targetW, int targetH);
    void scaleImage(int newWidth, int newHeight);
    void floydSteinbergDither();
    void fillPage(int width, int height);
    void decodeToPage(int width, int height);
    void decodeToPageUnguarded(int width, int height);
    std::vector<uint8_t> imageData;
    int imageWidth = 0;
    int imageHeight = 0;
    // The picture within the page fillPage made, around which its margins are one solid
    // gray: the dither sets them to the gray nearest their fill, carrying no error into or out
    // of them. The whole image when there are no margins (contentWidth 0).
    int contentX = 0, contentY = 0, contentWidth = 0, contentHeight = 0;
    bool cached = false;
    ZipFile* zip = nullptr;
    bool zipOwned = false;

    bool cover = false;  // a book's cover, drawn to fill the page (decodeToPage)
    // Decode a PNG's alpha rather than its pixels over white: shape-outside's url(), whose
    // shape is where the picture is opaque. Other pictures are opaque throughout.
    bool alphaOnly = false;
    // Pictures dithered lately, kept in PSRAM by book, picture, size, and the panel's picture
    // settings: a spread laid out again (the one before, or one a press stopped) found its
    // pictures decoded, resized, and dithered again, 0.3 to 0.6 s each on the device.
    // takeDithered fills imageData from the cache if it holds this picture at this size;
    // keepDithered adds it once it is dithered.
    bool takeDithered(int width, int height, bool page);
    void keepDithered(int width, int height, bool page);
    // Empties that cache, when another book opens.
    static bool forgetDithered();
    const std::string &path() const { return imagePath; }
    const std::string &base() const { return basePath; }
private:
    static unsigned int in_func(JDEC* jd, uint8_t* buf, unsigned int len);
    static int out_func(JDEC* jd, void* bitmap, JRECT* rect);
    std::string imagePath;
    std::string basePath;
};