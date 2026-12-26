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
// The card, as the firmware's file calls reach it on the device. There, stdio is picolibc
// 1.8.10's, each file buffered by the block size the card layer reports (fstat's st_blksize;
// 128 bytes when it reports none), and the calls that reach the card layer (cardFs.cpp) are
// what cost the device: a read or write of the buffer, a seek outside it, an open, a stat.
//
// Here a card file opened with fopen is a glibc stream, unbuffered, over a cookie that buffers
// as picolibc's bufio does: a read smaller than the buffer fills it, a larger one goes straight
// to the file, a seek within the buffer makes no call, a write smaller than the buffer waits
// in it. glibc hands an unbuffered stream's reads to the cookie a byte at a time, so fread,
// fseek, ftell, rewind, and fflush on a card stream are taken here first (the linker's --wrap,
// host/paths.cpp), with the caller's sizes, as picolibc takes them. The calls reaching the card
// layer are counted under its names and the kinds of the per-press accounts (response.h), and
// with --model, cost the device's time for them. $DUODECIMO_CARD_TRACE names a file for a line
// for each (O id path, R/W id offset bytes, C id, M scenario), for studying the pattern.
#include "cardModel.h"
#include "allocation.h"
#include "cacheStats.h"
#include "clock.h"
#include "paths.h"
#include "response.h"
#include "sim.h"
#ifdef HAVE_TLSF
#include "tlsfHeap.h"
#else
static inline void tlsfHeapTouch(const void *, size_t, bool) {}
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#ifndef _WIN32
extern "C" {
int __real_open(const char *, int, ...);
FILE *__real_fopen(const char *, const char *);
size_t __real_fread(void *, size_t, size_t, FILE *);
int __real_fseek(FILE *, long, int);
int __real_fseeko(FILE *, off_t, int);
int __real_fseeko64(FILE *, off64_t, int);
long __real_ftell(FILE *);
off_t __real_ftello(FILE *);
off64_t __real_ftello64(FILE *);
void __real_rewind(FILE *);
int __real_fflush(FILE *);
}
#endif

namespace CardModel {

int blockSize = 128;
Costs costs;

namespace {

CacheStats::Counter cOpen("card open"), cClose("card close"), cRead("card read"), cWrite("card write"),
    cSeek("card seek"), cFstat("card fstat"), cStat("card stat"), cFolder("card folder open"),
    cEntry("card folder entry"), cOther("card other");

struct KindTotals {
    std::atomic<uint32_t> calls{0};
    std::atomic<uint64_t> bytes{0}, us{0};
};
KindTotals kinds[Response::KINDS];
std::atomic<int> openNow{0}, openPeak{0};

// A call that reached the card layer: counted, and its modeled time spent.
void call(CacheStats::Counter &counter, int kind, size_t bytes, double us)
{
    counter.miss(bytes);
    counter.micros += (uint64_t)us;
    if (kind >= 0) {
        kinds[kind].calls++;
        kinds[kind].bytes += bytes;
        kinds[kind].us += (uint64_t)us;
    }
    Clock::spend((int64_t)us);
}

}

#ifndef _WIN32
// The streams, on Linux: glibc's fopencookie and the linker's --wrap (on Windows, card files
// are the C library's own, and not counted).
namespace {

FILE *trace()
{
    static FILE *f = [] {
        const char *path = Paths::environment("CARD_TRACE");
        return path ? __real_fopen(path, "w") : nullptr;
    }();
    return f;
}
std::atomic<int> nextId{0};

// A file as picolibc's bufio keeps it: its buffer, what of it holds data, and where.
struct File {
    int fd;
    int kind;
    int id = nextId++;
    std::vector<char> buf;
    size_t size = 0;
    int len = 0, off = 0;   // the buffer's data, and the next byte of it to read
    off_t pos = 0;          // the descriptor's position, after the buffer's data
    bool writing = false;
    bool allocated = false;
    bool eof = false;
    FILE *stream = nullptr;
};

std::mutex filesLock;
std::unordered_map<FILE *, File *> streams;

File *fileOf(FILE *stream)
{
    std::lock_guard<std::mutex> g(filesLock);
    auto it = streams.find(stream);
    return it == streams.end() ? nullptr : it->second;
}

ssize_t vfsRead(File *f, void *dst, size_t n)
{
    ssize_t r;
    {
        Clock::Uncounted computers;
        tlsfHeapTouch(dst, n, true);
        r = ::read(f->fd, dst, n);
        if (FILE *t = trace()) fprintf(t, "R %d %lld %zd\n", f->id, (long long)f->pos, r);
    }
    call(cRead, f->kind, r > 0 ? r : 0, costs.read + costs.readByte * std::max<ssize_t>(r, 0));
    return r;
}

ssize_t vfsWrite(File *f, const void *src, size_t n)
{
    ssize_t r;
    {
        Clock::Uncounted computers;
        tlsfHeapTouch(src, n, false);
        r = ::write(f->fd, src, n);
        if (FILE *t = trace()) fprintf(t, "W %d %lld %zd\n", f->id, (long long)f->pos, r);
    }
    call(cWrite, f->kind, r > 0 ? r : 0, costs.write + costs.writeByte * std::max<ssize_t>(r, 0));
    return r;
}

off_t vfsSeek(File *f, off_t offset, int whence)
{
    off_t r;
    {
        Clock::Uncounted computers;
        r = lseek(f->fd, offset, whence);
    }
    call(cSeek, f->kind, 0, costs.seek);
    return r;
}

// At the first read or write, stdio asks fstat for the buffer's size.
void allocate(File *f)
{
    if (f->allocated) return;
    f->allocated = true;
    call(cFstat, -1, 0, costs.stat);
    f->size = blockSize > 0 ? blockSize : 128;
    // From the heap, as the C library's buffer is (malloc), never a pool's.
    Memory::OutsidePools outside;
    f->buf.resize(f->size);
}

int flush(File *f)
{
    if (f->writing && f->len > 0) {
        ssize_t r = vfsWrite(f, f->buf.data(), f->len);
        if (r != f->len) return -1;
        f->pos += r;
        f->len = f->off = 0;
    }
    return 0;
}

void setReading(File *f)
{
    if (f->writing) {
        flush(f);
        f->writing = false;
        f->len = f->off = 0;
    }
}

// picolibc's fread.
size_t picoRead(File *f, char *dst, size_t n)
{
    allocate(f);
    setReading(f);
    size_t done = 0;
    while (done < n) {
        int have = f->len - f->off;
        if (have > 0) {
            size_t take = std::min<size_t>(have, n - done);
            memcpy(dst + done, f->buf.data() + f->off, take);
            f->off += take;
            done += take;
            continue;
        }
        if (n - done < f->size) {
            // Small reads go through the buffer.
            f->off = 0;
            ssize_t r = vfsRead(f, f->buf.data(), f->size);
            if (r <= 0) {
                f->len = 0;
                f->eof = true;
                break;
            }
            f->len = r;
            f->pos += r;
        } else {
            // Large reads go straight to the destination.
            f->len = f->off = 0;
            ssize_t r = vfsRead(f, dst + done, n - done);
            if (r <= 0) {
                f->eof = true;
                break;
            }
            done += r;
            f->pos += r;
        }
    }
    return done;
}

// picolibc's fwrite.
size_t picoWrite(File *f, const char *src, size_t n)
{
    allocate(f);
    if (!f->writing) {
        // Leaving reading: the descriptor is put where the reading had got to.
        if (f->len - f->off > 0) f->pos = vfsSeek(f, f->pos - (f->len - f->off), SEEK_SET);
        f->writing = true;
        f->len = f->off = 0;
    }
    if (n < f->size) {
        size_t done = 0;
        while (done < n) {
            size_t take = std::min(f->size - f->len, n - done);
            memcpy(f->buf.data() + f->len, src + done, take);
            f->len += take;
            done += take;
            if ((size_t)f->len >= f->size && flush(f) < 0) return done;
        }
        return n;
    }
    if (flush(f) < 0) return 0;
    ssize_t r = vfsWrite(f, src, n);
    if (r > 0) f->pos += r;
    return r < 0 ? 0 : r;
}

// picolibc's fseek: within the buffer (or just past it) with no call.
off_t picoSeek(File *f, off_t offset, int whence)
{
    if (f->writing && flush(f) < 0) return -1;
    if (f->writing) {
        f->writing = false;
        f->len = f->off = 0;
    }
    f->eof = false;
    off_t bufPos = f->pos - f->len;
    if (whence == SEEK_CUR) {
        offset += bufPos + f->off;
        whence = SEEK_SET;
    }
    if (whence == SEEK_SET && bufPos <= offset && offset <= bufPos + f->len) {
        f->off = offset - bufPos;
        return offset;
    }
    off_t r = vfsSeek(f, offset, whence);
    if (r >= 0) f->pos = r;
    f->len = f->off = 0;
    return r;
}

off_t picoTell(File *f)
{
    if (f->writing) return f->pos + f->len;
    return f->pos - f->len + f->off;
}

ssize_t cookieRead(void *cookie, char *dst, size_t n) { return picoRead(static_cast<File *>(cookie), dst, n); }
ssize_t cookieWrite(void *cookie, const char *src, size_t n) { return picoWrite(static_cast<File *>(cookie), src, n); }
int cookieSeek(void *cookie, off64_t *offset, int whence)
{
    File *f = static_cast<File *>(cookie);
    if (whence == SEEK_CUR && *offset == 0) {
        *offset = picoTell(f);
        return 0;
    }
    off_t r = picoSeek(f, *offset, whence);
    if (r < 0) return -1;
    *offset = r;
    return 0;
}

int cookieClose(void *cookie)
{
    File *f = static_cast<File *>(cookie);
    flush(f);
    {
        std::lock_guard<std::mutex> g(filesLock);
        streams.erase(f->stream);
    }
    {
        Clock::Uncounted computers;
        ::close(f->fd);
        if (FILE *t = trace()) fprintf(t, "C %d\n", f->id);
    }
    call(cClose, f->kind, 0, costs.close);
    openNow--;
    delete f;
    return 0;
}

}

FILE *open(const std::string &host, const char *cardPath, const char *mode)
{
    // The model's own bookkeeping, which the device has not, is the computer's, outside the
    // firmware's pools: in the caller's arena, the table's growth kept the library's catalog
    // from giving its first book's arena back, and in the mode's pool it outlived the mode.
    Memory::OutsidePools outside;
    Sim::HostMemory computers;
    int flags;
    bool plus = strchr(mode, '+');
    switch (mode[0]) {
    case 'r': flags = plus ? O_RDWR : O_RDONLY; break;
    case 'w': flags = (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_TRUNC; break;
    case 'a': flags = (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_APPEND; break;
    default: errno = EINVAL; return nullptr;
    }
    int kind = Response::kindOf(cardPath);
    int fd;
    {
        Clock::Uncounted computers;
        fd = __real_open(host.c_str(), flags | O_CLOEXEC, 0666);
    }
    call(cOpen, -1, 0, costs.open);
    if (fd < 0) return nullptr;
    File *f = new File{fd, kind};
    {
        Clock::Uncounted computers;
        if (mode[0] == 'a') f->pos = lseek(fd, 0, SEEK_END);
        if (FILE *t = trace()) fprintf(t, "O %d %s\n", f->id, cardPath);
    }
    cookie_io_functions_t io = {cookieRead, cookieWrite, cookieSeek, cookieClose};
    FILE *stream = fopencookie(f, mode, io);
    if (!stream) {
        ::close(fd);
        delete f;
        return nullptr;
    }
    // Unbuffered: the cookie's buffer is picolibc's.
    setvbuf(stream, nullptr, _IONBF, 0);
    f->stream = stream;
    {
        std::lock_guard<std::mutex> g(filesLock);
        streams[stream] = f;
    }
    int n = ++openNow;
    if (n > openPeak) openPeak = n;
    return stream;
}

void mark(const std::string &name)
{
    if (FILE *t = trace()) {
        fprintf(t, "M %s\n", name.c_str());
        fflush(t);
    }
}
#else
void mark(const std::string &) {}
#endif

void lookup() { call(cStat, -1, 0, costs.stat); }
void folder(size_t entries) { call(cFolder, -1, 0, costs.folder + costs.folderEntry * entries); }
void other() { call(cOther, -1, 0, costs.other); }

Response::Kinds totals(bool resetPeak)
{
    Response::Kinds k;
    for (int i = 0; i < Response::KINDS; i++) {
        k.calls[i] = kinds[i].calls;
        k.bytes[i] = kinds[i].bytes;
        k.us[i] = kinds[i].us;
    }
    k.peakOpen = openPeak;
    if (resetPeak) openPeak = openNow.load();
    return k;
}

void configure(const char *spec)
{
    // "name=value,..." for each cost, in microseconds: open, close, read, readbyte, write,
    // writebyte, seek, stat, folder, entry, other; and blksize.
    std::string s = spec;
    size_t at = 0;
    while (at < s.size()) {
        size_t end = s.find(',', at);
        if (end == std::string::npos) end = s.size();
        std::string item = s.substr(at, end - at);
        size_t eq = item.find('=');
        if (eq != std::string::npos) {
            std::string name = item.substr(0, eq);
            double v = atof(item.c_str() + eq + 1);
            if (name == "open") costs.open = v;
            else if (name == "close") costs.close = v;
            else if (name == "read") costs.read = v;
            else if (name == "readbyte") costs.readByte = v;
            else if (name == "write") costs.write = v;
            else if (name == "writebyte") costs.writeByte = v;
            else if (name == "seek") costs.seek = v;
            else if (name == "stat") costs.stat = v;
            else if (name == "folder") costs.folder = v;
            else if (name == "entry") costs.folderEntry = v;
            else if (name == "other") costs.other = v;
            else if (name == "blksize") blockSize = (int)v;
        }
        at = end + 1;
    }
}

}

#ifndef _WIN32
// The stdio calls a card stream's reads, seeks, and flushes come through, taken here with
// the caller's sizes (picolibc's logic, above); other streams go to glibc.
extern "C" {
size_t __wrap_fread(void *ptr, size_t size, size_t n, FILE *stream)
{
    using namespace CardModel;
    File *f = fileOf(stream);
    if (!f) return __real_fread(ptr, size, n, stream);
    if (!size || !n) return 0;
    size_t got = picoRead(f, static_cast<char *>(ptr), size * n);
    if (got < size * n) stream->_flags |= 0x10;   // glibc's _IO_EOF_SEEN, which feof reads
    return got / size;
}
static int seekCard(CardModel::File *f, FILE *stream, off_t offset, int whence)
{
    stream->_flags &= ~0x10;
    return CardModel::picoSeek(f, offset, whence) < 0 ? -1 : 0;
}
int __wrap_fseek(FILE *stream, long offset, int whence)
{
    if (CardModel::File *f = CardModel::fileOf(stream)) return seekCard(f, stream, offset, whence);
    return __real_fseek(stream, offset, whence);
}
int __wrap_fseeko(FILE *stream, off_t offset, int whence)
{
    if (CardModel::File *f = CardModel::fileOf(stream)) return seekCard(f, stream, offset, whence);
    return __real_fseeko(stream, offset, whence);
}
int __wrap_fseeko64(FILE *stream, off64_t offset, int whence)
{
    if (CardModel::File *f = CardModel::fileOf(stream)) return seekCard(f, stream, offset, whence);
    return __real_fseeko64(stream, offset, whence);
}
long __wrap_ftell(FILE *stream)
{
    if (CardModel::File *f = CardModel::fileOf(stream)) return CardModel::picoTell(f);
    return __real_ftell(stream);
}
off_t __wrap_ftello(FILE *stream)
{
    if (CardModel::File *f = CardModel::fileOf(stream)) return CardModel::picoTell(f);
    return __real_ftello(stream);
}
off64_t __wrap_ftello64(FILE *stream)
{
    if (CardModel::File *f = CardModel::fileOf(stream)) return CardModel::picoTell(f);
    return __real_ftello64(stream);
}
void __wrap_rewind(FILE *stream)
{
    if (CardModel::File *f = CardModel::fileOf(stream)) {
        seekCard(f, stream, 0, SEEK_SET);
        return;
    }
    __real_rewind(stream);
}
int __wrap_fflush(FILE *stream)
{
    if (CardModel::File *f = stream ? CardModel::fileOf(stream) : nullptr) return CardModel::flush(f);
    return __real_fflush(stream);
}
}
#endif
