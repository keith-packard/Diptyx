#pragma once
#include <stdlib.h>
#include <string>
#include <vector>
#include "esp_log.h"
#include "ZipFile.h"
#include "tjpgd.h"
#include "esp_timer.h"


#include <JPEGDEC.h>
#include "PNGdec.h"
#undef Trace

enum class ImageFormat {
    JPEG,
    PNG,
    UNKNOWN
};


class Image {

public:
    Image (std::string imagePath,std::string basePath);
    ~Image();
    ImageFormat format = ImageFormat::UNKNOWN;
    void prepare();
    void decodeAndScale(int newWidth, int newHeight);
    void decodePNGAndScale(int targetW, int targetH);
    void decodeWithStb(const uint8_t *data, size_t size, int targetW, int targetH);
    void decodeJPEGAndScale(int targetW, int targetH);
    void scaleImage(int newWidth, int newHeight);
    void floydSteinbergDither();
    void fillPage(int width, int height);
    void decodeToPage(int width, int height);
    std::vector<uint8_t> imageData;
    int imageWidth = 0;
    int imageHeight = 0;
    bool cached = false;
    ZipFile* zip = nullptr;
    bool zipOwned = false;

    bool cover = false;  // a book's cover, drawn to fill the page (decodeToPage)
    const std::string &path() const { return imagePath; }
    const std::string &base() const { return basePath; }
private:
    static unsigned int in_func(JDEC* jd, uint8_t* buf, unsigned int len);
    static int out_func(JDEC* jd, void* bitmap, JRECT* rect);
    std::string imagePath;
    std::string basePath;
};