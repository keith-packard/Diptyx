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

class Renderer;

// Where a decoded picture's rows go when the picture is not to be held whole (Image's
// rowOutput): each row of the resized picture, in order, or, for a survey, each row of the
// decoded picture before it is resized.
struct RowOutput {
    virtual ~RowOutput() = default;
    // Only the decoded rows are wanted, as the decoder gives them, not resized.
    virtual bool survey() const { return false; }
    // A survey's row y of height rows, width bytes of sRGB gray.
    virtual void source(int /*y*/, int /*height*/, const uint8_t * /*row*/, int /*width*/) {}
    // The resized picture's row y, width bytes of sRGB gray.
    virtual void row(int /*y*/, const uint8_t * /*pixels*/, int /*width*/) {}
    // Asked after each row: true stops the decoder (a master's making giving way to a press).
    virtual bool stopped() { return false; }
};

class Image {

public:
    Image (std::string imagePath,std::string basePath);
    ~Image();
    ImageFormat format = ImageFormat::UNKNOWN;
    // Its own size, from the open book's table, or else its header.
    void prepare();
    // Its own size from its header.
    void readSize();
    // Draw the picture into the renderer's frame at x, y (drawImage's coordinates), resized to
    // width by height, or, for page, fitting a page that size, centered in its edges' gray.
    // Kept dithered for drawing again where there is PSRAM; without, decoded in bands of rows,
    // each dithered and set as it is made (drawInBands), so the picture is never held whole.
    void draw(Renderer &renderer, int x, int y, int width, int height, bool page);
    // While set, the decoders give their rows here rather than filling imageData.
    RowOutput *rowOutput = nullptr;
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
    // drawDithered draws the cache's copy if it holds this picture at this size, lent to
    // imageData for the drawing; keepDithered moves imageData into the cache once it is
    // drawn. Neither copies: a copy of a cover (300 KB) failed overnight on the Diptyx with
    // over a megabyte free but no block that large.
    bool drawDithered(Renderer &renderer, int x, int y, int width, int height, bool page);
    void keepDithered(int width, int height, bool page);
    // Empties that cache, when another book opens.
    static bool forgetDithered();
    const std::string &path() const { return imagePath; }
    const std::string &base() const { return basePath; }

    // Without PSRAM, each picture is decoded once into a file on the card at the size it is
    // drawn, its rows resized but not dithered (the picture cache), and drawn from there.
    // While a Deferring is held (the reader laying out a spread), a picture not yet in the
    // cache is not decoded in the layout, which holds the chapter's parse and style sheets:
    // its place is left blank and the picture owed, and the reader converts the owed
    // pictures once the layout is done (convertOwed), then lays the spread out again.
    struct Deferring {
        Deferring();
        ~Deferring();
        bool was;
    };
    static bool owing();
    // Convert each owed picture into the cache, forgetting them; a picture that cannot be
    // converted is left out of later layouts of this book.
    static void convertOwed();

    // A picture may be decoded once into a master on the card, in its book's folder
    // (BookFolder::pictureFile), from which it is drawn at any size: the decoder's rows, sRGB
    // gray over white, which the drawing resizes as it reads them, as it resized them as they
    // were decoded, so pictures draw as they did. A JPEG is kept at each reduction its
    // decoder offers that a size up to the panel's could be decoded at (today's choice of
    // reduction for any such size finds its rows there); a PNG as decoded, unless it is
    // larger than the panel at half its size, when it is averaged down, in linear light, to
    // within twice the panel. The master also holds what the bands' survey finds (flat, and
    // the margins' grays). A picture that cannot be decoded gets one that draws nothing. With
    // alphaOnly, the master is of a PNG's alpha, for a shape-outside, read for its shape as the
    // picture's rows are.
    // With giveWay, a press stops the decoding at the row it comes, and the master is not
    // kept (GAVE_WAY): the picture is begun again later.
    enum class Mastered { WRITTEN, LEFT_OUT, NO_MEMORY, UNWRITTEN, GAVE_WAY };
    Mastered writeMaster(const std::string &file, bool giveWay = false);
private:
    // Decode from the master into imageData or the rowOutput, resized to targetW by
    // targetH, as decodeAndScaleUnguarded would from the picture; false if there is no master
    // for this picture, or none at a reduction this size needs.
    bool fromMaster(int targetW, int targetH);
    // The master's file, in the book's folder; empty when the folder cannot be had.
    std::string masterPath() const;
    // Set while a master is made: the decoder's reduction (a JPEG's shift) to decode at.
    int forcedShift = -1;
    // Whether a decoder that reports its own failures (stb_image's) was refused memory, so
    // the conversion was short of memory rather than given a picture it cannot decode.
    bool decoderShort = false;
    void drawInBands(Renderer &renderer, int x, int y, int width, int height, bool page);
    // The picture cache's file for this picture at w by h, or empty if the picture cannot be
    // named (it is not in the book, or not on the card).
    std::string cachePath(int w, int h);
    // Decode, resize, and write it there: written whole, nothing decoded (a damaged
    // picture), or decoded but not written (the card full or failing).
    enum class Converted { WRITTEN, UNDECODED, UNWRITTEN };
    Converted convert(const std::string &file, int w, int h);
    // Where the decoders resize into: imageData at the target's size, or null while rows go
    // to rowOutput.
    uint8_t *rowTarget(int width, int height);
    static unsigned int in_func(JDEC* jd, uint8_t* buf, unsigned int len);
    static int out_func(JDEC* jd, void* bitmap, JRECT* rect);
    std::string imagePath;
    std::string basePath;
};