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

#include "byteSource.h"

#include "ZipFile.h"

std::unique_ptr<ByteSource> ByteSource::open(ZipFile *zip, const std::string &path)
{
    if (zip) return zip->open_stream(path.c_str());
    FILE *file = fopen(path.c_str(), "rb");
    if (!file) return nullptr;
    return std::unique_ptr<ByteSource>(new FileSource(file));
}

FileSource::FileSource(FILE *f) : file(f)
{
    if (fseek(file, 0, SEEK_END) == 0) {
        long end = ftell(file);
        length = end > 0 ? (size_t)end : 0;
    }
    fseek(file, 0, SEEK_SET);
}

FileSource::~FileSource() { fclose(file); }

size_t FileSource::read(uint8_t *buffer, size_t n)
{
    size_t got = fread(buffer, 1, n, file);
    position += got;
    return got;
}

bool FileSource::seek(size_t to)
{
    if (to > length || fseek(file, (long)to, SEEK_SET) != 0) return false;
    position = to;
    return true;
}

// The decoders are handed the ByteSource itself as their "file name", and their open
// returns it as the handle; they never free it.
void *ByteSource::decoderOpen(const char *source, int32_t *size)
{
    *size = (int32_t)reinterpret_cast<const ByteSource *>(source)->size();
    return const_cast<char *>(source);
}

void ByteSource::decoderClose(void *) {}
