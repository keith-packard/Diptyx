/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of this
 * software and associated documentation files (the "Software"), to deal in the Software
 * without restriction, including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
 * to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or
 * substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
 * PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
 * FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

class ZipFile;

// A file read in pieces, from the card or from inside a book's zip, so that a large one (a
// picture of several megabytes) costs a few kilobytes of buffers rather than its size.
// Reading moves forward; seeking back in a compressed file inflates it again from its start,
// which the decoders do rarely (JPEGDEC, skipping about its header).
class ByteSource {
public:
    virtual ~ByteSource() = default;
    size_t size() const { return length; }
    size_t tell() const { return position; }
    // Up to n bytes from the position, which advances by as many; 0 at the end or on error.
    virtual size_t read(uint8_t *buffer, size_t n) = 0;
    virtual bool seek(size_t to) = 0;
    // The file at path: inside zip when it is given, else on the card. Null when it cannot
    // be opened.
    static std::unique_ptr<ByteSource> open(ZipFile *zip, const std::string &path);

    // JPEGDEC's and PNGdec's file callbacks, for a ByteSource passed as the "file name".
    static void *decoderOpen(const char *source, int32_t *size);
    static void decoderClose(void *);
    template <typename File> static int32_t decoderRead(File *file, uint8_t *buffer, int32_t n);
    template <typename File> static int32_t decoderSeek(File *file, int32_t to);

protected:
    size_t length = 0;
    size_t position = 0;
};

// A file on the card.
class FileSource : public ByteSource {
public:
    explicit FileSource(FILE *file);
    ~FileSource() override;
    size_t read(uint8_t *buffer, size_t n) override;
    bool seek(size_t to) override;
private:
    FILE *file;
};

template <typename File>
int32_t ByteSource::decoderRead(File *file, uint8_t *buffer, int32_t n)
{
    auto *source = static_cast<ByteSource *>(file->fHandle);
    size_t got = n > 0 ? source->read(buffer, (size_t)n) : 0;
    file->iPos = (int32_t)source->tell();
    return (int32_t)got;
}

template <typename File>
int32_t ByteSource::decoderSeek(File *file, int32_t to)
{
    auto *source = static_cast<ByteSource *>(file->fHandle);
    if (to < 0 || !source->seek((size_t)to)) return -1;
    file->iPos = to;
    return to;
}
