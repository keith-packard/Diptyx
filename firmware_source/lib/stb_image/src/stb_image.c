// stb_image, for what the other decoders cannot: progressive JPEGs (JPEGDEC draws only their
// first scan) and Adam7 interlaced PNGs (PNGdec refuses them); from memory only
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG  // for interlaced PNGs, which PNGdec does not decode
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_MAX_DIMENSIONS 8192
#include "stb_image.h"
