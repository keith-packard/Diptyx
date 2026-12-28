// stb_image, for what the other decoders cannot: progressive JPEGs (JPEGDEC draws only their
// first scan). Diptyx: Adam7 interlaced PNGs, which PNGdec refuses, are decoded by the
// firmware itself (imageHandler.cpp's InterlacedPng), so stb's PNG decoder is left out.
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_MAX_DIMENSIONS 8192
// Its allocations ask the book caches to give way before failing (Memory::allocate).
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
void *memoryAllocate(size_t bytes);
void *memoryReallocate(void *p, size_t bytes);
void memoryFree(void *p);
// Diptyx: its large blocks (the decoder's state, 18 KB for a JPEG) from the frame while it is
// lent (frame.h), as the inflaters' are, which on the X3 is while a spread's pictures are
// converted.
void *frameLoanTake(size_t size);
int frameLoanGive(void *pointer);
int frameLoanHolds(const void *pointer);
// Lending nothing where the firmware's (reader.cpp) are not linked in (tools/layout-check).
__attribute__((weak)) void *frameLoanTake(size_t size) { (void)size; return NULL; }
__attribute__((weak)) int frameLoanGive(void *pointer) { (void)pointer; return 0; }
__attribute__((weak)) int frameLoanHolds(const void *pointer) { (void)pointer; return 0; }
static void *stbiAllocate(size_t bytes)
{
    if (bytes >= 4096) {
        void *lent = frameLoanTake(bytes);
        if (lent) return lent;
    }
    return memoryAllocate(bytes);
}
static void stbiFree(void *p)
{
    if (!frameLoanGive(p)) memoryFree(p);
}
// Diptyx: no realloc is given, as only stb's PNG decoder, left out (above), reallocates; a
// use of it would fail to build, rather than move a block of the loan wrongly.
#define STBI_MALLOC(bytes) stbiAllocate(bytes)
#define STBI_REALLOC_SIZED(p, old, bytes) stbiNoReallocate
#define STBI_FREE(p) stbiFree(p)   // Diptyx: as memoryAllocate's blocks may be an arena's (allocation.h)
#include "stb_image.h"
