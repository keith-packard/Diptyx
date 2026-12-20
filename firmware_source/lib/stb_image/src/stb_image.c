// stb_image, for what the other decoders cannot: progressive JPEGs (JPEGDEC draws only their
// first scan) and Adam7 interlaced PNGs (PNGdec refuses them); from memory only
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG  // for interlaced PNGs, which PNGdec does not decode
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_MAX_DIMENSIONS 8192
// Its allocations ask the book caches to give way before failing (Memory::allocate).
#include <stddef.h>
#include <stdlib.h>
void *memoryAllocate(size_t bytes);
void *memoryReallocate(void *p, size_t bytes);
void memoryFree(void *p);
#define STBI_MALLOC(bytes) memoryAllocate(bytes)
#define STBI_REALLOC(p, bytes) memoryReallocate(p, bytes)
#define STBI_FREE(p) memoryFree(p)   // Diptyx: as memoryAllocate's blocks may be an arena's (allocation.h)
#include "stb_image.h"
