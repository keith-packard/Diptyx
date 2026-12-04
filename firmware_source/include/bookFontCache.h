#pragma once
#include <stdio.h>
#include <functional>
#include <string>

// A book's own fonts (@font-face) are kept on the card in /sdcard/book_data/fonts,
// uncompressed and de-obfuscated, so reopening a book, or another book with the same font,
// reuses them. Faces are read from these files as glyphs are needed, keeping PSRAM free.
// The cache holds at most a tenth of the card, and never fills the card past nine tenths;
// the fonts used least recently are removed to make room. A font that does not fit is not
// used.
namespace BookFontCache {
    // This returns the cached font's path for a key, or an empty string when it is not
    // cached. fontClass is the OutlineFont::Class recorded with it.
    std::string find(const std::string &key, int &fontClass);
    // Add a font of size bytes, which write writes to the file it is given, returning
    // whether it succeeded. This returns the cached font's path, or an empty string when
    // the font does not fit, cannot be written, or is not a font FreeType reads.
    std::string add(const std::string &key, size_t size, const std::function<bool(FILE *)> &write,
                    int &fontClass);
    // This says whether a path names a cached font.
    bool holds(const std::string &path);
    // Close the files that faces read from the cache hold open, as before the card is
    // handed to a computer.
    void closeFiles();
}
