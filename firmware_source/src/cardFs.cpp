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

#include "cardFs.h"
#include "allocation.h"
#include "board.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <new>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <utime.h>

SharedFiles::SharedFiles(const std::string &under, int pool, int maxOpens, int dirPool)
    : base(under), pool(pool < 1 ? 1 : pool), maxOpens(maxOpens), dirPool(dirPool < 1 ? 1 : dirPool)
{
    // Every handle there may be, made with the card layer at startup: grown as files were
    // opened, the table moved into the pool of whichever mode first opened more, and stayed.
    handles.reserve(maxOpens > 0 ? maxOpens : 1);
}

// FAT names are compared without case.
std::string SharedFiles::keyOf(const char *path)
{
    std::string key(path);
    for (char &c : key) c = tolower((unsigned char)c);
    return key;
}

SharedFiles::Node *SharedFiles::find(const std::string &key)
{
    for (Node &node : nodes)
        if (node.key == key) return &node;
    return nullptr;
}

SharedFiles::Handle *SharedFiles::handle(int fd)
{
    if (fd < 0 || fd >= (int)handles.size() || !handles[fd].node) {
        errno = EBADF;
        return nullptr;
    }
    return &handles[fd];
}

// Close a node's FatFS handle, keeping any write-back error for its next close or fsync.
void SharedFiles::closeReal(Node *node)
{
    if (node->real < 0) return;
    if (::close(node->real) != 0 && !node->error) node->error = errno;
    node->real = -1;
    node->at = -1;
}

// Make room for one more FatFS handle, closing the one used least recently (not keep's).
bool SharedFiles::makeRoom(Node *keep)
{
    for (;;) {
        int open = 0;
        Node *oldest = nullptr;
        for (Node &node : nodes) {
            if (node.real < 0) continue;
            open++;
            if (&node != keep && (!oldest || node.used < oldest->used)) oldest = &node;
        }
        if (open < pool) return true;
        if (!oldest) {
            errno = ENFILE;
            return false;
        }
        closeReal(oldest);
    }
}

// Give a node a FatFS handle that can write if write, reopening it as needed. A reopen
// never creates or truncates: the file is as its openers left it.
bool SharedFiles::ensure(Node *node, bool write)
{
    write = write || node->writers > 0;
    node->used = ++clock;
    if (node->real >= 0 && (!write || node->writable)) return true;
    closeReal(node);
    if (!makeRoom(node)) return false;
    int real = ::open((base + node->path).c_str(), write ? O_RDWR : O_RDONLY, 0);
    if (real < 0) return false;
    node->real = real;
    node->writable = write;
    node->at = 0;
    return true;
}

bool SharedFiles::seekTo(Node *node, off_t offset)
{
    if (node->at == offset) return true;
    if (::lseek(node->real, offset, SEEK_SET) < 0) {
        node->at = -1;
        return false;
    }
    node->at = offset;
    return true;
}

int SharedFiles::open(const char *path, int flags, int mode)
{
    std::lock_guard<std::mutex> guard(lock);
    // The handles and the files kept open for sharing outlast the caller: never in its arena
    // (Memory::Arena), where a block still held keeps every chunk from being given back, and
    // the library's catalog, reading each book in one, grew until it could not write a run.
    Memory::Arena::Pause pause;
    std::string key = keyOf(path);
    bool write = (flags & O_ACCMODE) != O_RDONLY;
    int fd = 0;
    while (fd < (int)handles.size() && handles[fd].node) fd++;
    if (fd >= maxOpens) {
        errno = EMFILE;
        return -1;
    }
    Node *node = find(key);
    if (node) {
        if ((flags & O_CREAT) && (flags & O_EXCL)) {
            errno = EEXIST;
            return -1;
        }
        if ((write || (flags & O_TRUNC)) && !ensure(node, true)) return -1;
        if ((flags & O_TRUNC) && ::ftruncate(node->real, 0) != 0) return -1;
        if (flags & O_TRUNC) node->changed = true;
    } else {
        if (!makeRoom(nullptr)) return -1;
        // Opened to read and write when written, so later readers can share it; appends are
        // made by seeking to the end, since openers share the handle's position.
        int real = ::open((base + path).c_str(), (flags & ~(O_ACCMODE | O_APPEND)) | (write ? O_RDWR : O_RDONLY), mode);
        if (real < 0) return -1;
        nodes.emplace_back();
        node = &nodes.back();
        node->path = path;
        node->key = key;
        node->real = real;
        node->writable = write;
        node->at = 0;
        node->used = ++clock;
        node->changed = (flags & (O_CREAT | O_TRUNC)) != 0;
    }
    node->refs++;
    if (write) node->writers++;
    if (fd == (int)handles.size()) handles.emplace_back();
    handles[fd] = {node, 0, flags};
    return fd;
}

int SharedFiles::close(int fd)
{
    std::lock_guard<std::mutex> guard(lock);
    Handle *h = handle(fd);
    if (!h) return -1;
    Node *node = h->node;
    if ((h->flags & O_ACCMODE) != O_RDONLY) node->writers--;
    *h = Handle();
    if (--node->refs > 0) return 0;
    closeReal(node);
    if (node->changed) notify(node->path, false);
    int error = node->error;
    for (auto it = nodes.begin(); it != nodes.end(); ++it)
        if (&*it == node) {
            nodes.erase(it);
            break;
        }
    if (error) {
        errno = error;
        return -1;
    }
    return 0;
}

ssize_t SharedFiles::readAt(Handle *h, void *dst, size_t size, off_t offset)
{
    if ((h->flags & O_ACCMODE) == O_WRONLY) {
        errno = EBADF;
        return -1;
    }
    Node *node = h->node;
    if (!ensure(node, false) || !seekTo(node, offset)) return -1;
    ssize_t n = ::read(node->real, dst, size);
    if (n < 0) node->at = -1;
    else node->at += n;
    return n;
}

ssize_t SharedFiles::writeAt(Handle *h, const void *src, size_t size, off_t offset)
{
    if ((h->flags & O_ACCMODE) == O_RDONLY) {
        errno = EBADF;
        return -1;
    }
    Node *node = h->node;
    if (!ensure(node, true) || !seekTo(node, offset)) return -1;
    ssize_t n = ::write(node->real, src, size);
    if (n < 0) node->at = -1;
    else node->at += n;
    if (n > 0) node->changed = true;
    return n;
}

ssize_t SharedFiles::read(int fd, void *dst, size_t size)
{
    std::lock_guard<std::mutex> guard(lock);
    Handle *h = handle(fd);
    if (!h) return -1;
    ssize_t n = readAt(h, dst, size, h->offset);
    if (n > 0) h->offset += n;
    return n;
}

ssize_t SharedFiles::write(int fd, const void *src, size_t size)
{
    std::lock_guard<std::mutex> guard(lock);
    Handle *h = handle(fd);
    if (!h) return -1;
    if (h->flags & O_APPEND) {
        if (!ensure(h->node, true)) return -1;
        off_t end = ::lseek(h->node->real, 0, SEEK_END);
        if (end < 0) return -1;
        h->node->at = end;
        h->offset = end;
    }
    ssize_t n = writeAt(h, src, size, h->offset);
    if (n > 0) h->offset += n;
    return n;
}

ssize_t SharedFiles::pread(int fd, void *dst, size_t size, off_t offset)
{
    std::lock_guard<std::mutex> guard(lock);
    Handle *h = handle(fd);
    return h ? readAt(h, dst, size, offset) : -1;
}

ssize_t SharedFiles::pwrite(int fd, const void *src, size_t size, off_t offset)
{
    std::lock_guard<std::mutex> guard(lock);
    Handle *h = handle(fd);
    return h ? writeAt(h, src, size, offset) : -1;
}

off_t SharedFiles::lseek(int fd, off_t offset, int whence)
{
    std::lock_guard<std::mutex> guard(lock);
    Handle *h = handle(fd);
    if (!h) return -1;
    off_t from = 0;
    if (whence == SEEK_CUR) from = h->offset;
    else if (whence == SEEK_END) {
        struct stat st;
        if (!ensure(h->node, false) || ::fstat(h->node->real, &st) != 0) return -1;
        from = st.st_size;
    } else if (whence != SEEK_SET) {
        errno = EINVAL;
        return -1;
    }
    if (from + offset < 0) {
        errno = EINVAL;
        return -1;
    }
    h->offset = from + offset;
    return h->offset;
}

int SharedFiles::fstat(int fd, struct stat *st)
{
    std::lock_guard<std::mutex> guard(lock);
    Handle *h = handle(fd);
    if (!h) return -1;
    // From the open handle, without the directory entry's lookup: stdio asks at each fopen.
    Node *node = h->node;
    if (!ensure(node, false)) return -1;
    int r = ::fstat(node->real, st);
    // The block size stdio sizes the file's buffer by (CardFs::blockSize, for measuring).
    if (r == 0 && CardFs::blockSize > 0) st->st_blksize = CardFs::blockSize;
    return r;
}

int SharedFiles::fsync(int fd)
{
    std::lock_guard<std::mutex> guard(lock);
    Handle *h = handle(fd);
    if (!h) return -1;
    Node *node = h->node;
    if (node->error) {
        errno = node->error;
        node->error = 0;
        return -1;
    }
    if (node->real < 0) return 0; // closed for room, and so written back
    return ::fsync(node->real);
}

int SharedFiles::ftruncate(int fd, off_t length)
{
    std::lock_guard<std::mutex> guard(lock);
    Handle *h = handle(fd);
    if (!h) return -1;
    if ((h->flags & O_ACCMODE) == O_RDONLY) {
        errno = EBADF;
        return -1;
    }
    if (!ensure(h->node, true)) return -1;
    h->node->at = -1;
    h->node->changed = true;
    return ::ftruncate(h->node->real, length);
}

int SharedFiles::fcntl(int fd, int cmd, int arg)
{
    std::lock_guard<std::mutex> guard(lock);
    Handle *h = handle(fd);
    if (!h) return -1;
    if (cmd == F_GETFL) return h->flags;
    if (cmd == F_SETFL) {
        h->flags = (h->flags & ~O_APPEND) | (arg & O_APPEND);
        return 0;
    }
    errno = ENOSYS;
    return -1;
}

// A folder's listing, from the cache or listed now and kept, or null when it cannot be (no
// lister, the folder cannot be listed, or its listing is larger than the whole budget).
SharedFiles::Folder *SharedFiles::folderOf(const std::string &path)
{
    std::string key = keyOf(path.empty() ? "/" : path.c_str());
    for (Folder &f : folders)
        if (f.key == key) {
            f.used = ++clock;
            return &f;
        }
    if (!lister) return nullptr;
    Folder f;
    f.key = key;
    if (!lister(path.empty() ? "/" : path, f.entries)) return nullptr;
    folderLists++;
    f.bytes = sizeof(Folder) + key.size();
    for (Listed &e : f.entries) {
        e.name = keyOf(e.name.c_str());
        f.bytes += sizeof(Listed) + e.name.size();
    }
    if (f.bytes > folderBudget) return nullptr;
    std::sort(f.entries.begin(), f.entries.end(), [](const Listed &a, const Listed &b) { return a.name < b.name; });
    while (folderBytes + f.bytes > folderBudget && !folders.empty()) {
        auto oldest = std::min_element(folders.begin(), folders.end(),
                                       [](const Folder &a, const Folder &b) { return a.used < b.used; });
        folderBytes -= oldest->bytes;
        folders.erase(oldest);
    }
    f.used = ++clock;
    folderBytes += f.bytes;
    folders.push_front(std::move(f));
    return &folders.front();
}

// Drop what a change at path makes stale: its folder's listing, and, if it is a folder, its
// own and those below it.
void SharedFiles::forget(const std::string &path)
{
    if (folders.empty()) return;
    std::string key = keyOf(path.c_str());
    while (key.size() > 1 && key.back() == '/') key.pop_back();
    size_t slash = key.rfind('/');
    std::string parent = slash == 0 || slash == std::string::npos ? "/" : key.substr(0, slash);
    for (auto f = folders.begin(); f != folders.end();) {
        bool stale = f->key == parent || f->key == key ||
                     (f->key.size() > key.size() && f->key.compare(0, key.size(), key) == 0 && f->key[key.size()] == '/');
        if (stale) {
            folderBytes -= f->bytes;
            f = folders.erase(f);
        } else {
            ++f;
        }
    }
}

int SharedFiles::stat(const char *path, struct stat *st)
{
    std::lock_guard<std::mutex> guard(lock);
    std::string key = keyOf(path);
    Node *node = find(key);
    // A file not open through the layer, named in ASCII letters (FatFS folds the case of
    // others its own way), is found in its folder's listing; one open is stat'ed afresh.
    size_t slash = key.rfind('/');
    if (!node && lister && slash != std::string::npos && slash + 1 < key.size() &&
        std::all_of(key.begin(), key.end(), [](char c) { return (unsigned char)c < 0x80; })) {
        if (Folder *f = folderOf(std::string(path, slash))) {
            folderHits++;
            std::string name = key.substr(slash + 1);
            auto it = std::lower_bound(f->entries.begin(), f->entries.end(), name,
                                       [](const Listed &e, const std::string &n) { return e.name < n; });
            if (it != f->entries.end() && it->name == name) {
                *st = it->st;
                return 0;
            }
            errno = ENOENT;
            return -1;
        }
    }
    if (::stat((base + path).c_str(), st) != 0) return -1;
    struct stat open;
    if (node && node->real >= 0 && ::fstat(node->real, &open) == 0) st->st_size = open.st_size;
    return 0;
}

int SharedFiles::unlink(const char *path)
{
    std::lock_guard<std::mutex> guard(lock);
    if (find(keyOf(path))) {
        errno = EBUSY;
        return -1;
    }
    if (::unlink((base + path).c_str()) != 0) return -1;
    notify(path, true);
    return 0;
}

int SharedFiles::rename(const char *from, const char *to)
{
    std::lock_guard<std::mutex> guard(lock);
    Node *source = find(keyOf(from)), *target = find(keyOf(to));
    if (target && target != source) {
        errno = EBUSY;
        return -1;
    }
    // FatFS renames a file only when no handle has it open: its openers follow it.
    if (source) closeReal(source);
    if (::rename((base + from).c_str(), (base + to).c_str()) != 0) return -1;
    if (source) {
        source->path = to;
        source->key = keyOf(to);
    }
    notify(from, true);
    notify(to, false);
    return 0;
}

int SharedFiles::truncate(const char *path, off_t length)
{
    std::lock_guard<std::mutex> guard(lock);
    Node *node = find(keyOf(path));
    if (!node) {
        if (::truncate((base + path).c_str(), length) != 0) return -1;
        notify(path, false);
        return 0;
    }
    if (!ensure(node, true)) return -1;
    node->at = -1;
    node->changed = true;
    return ::ftruncate(node->real, length);
}

void SharedFiles::closeAll()
{
    std::lock_guard<std::mutex> guard(lock);
    for (Node &node : nodes) closeReal(&node);
}

// Give a directory a FatFS directory, closing the one read least recently if all are taken,
// and skip the entries it has returned.
bool SharedFiles::ensureDir(Dir *dir)
{
    dir->used = ++clock;
    if (dir->inner) return true;
    for (;;) {
        int open = 0;
        Dir *oldest = nullptr;
        for (Dir &d : dirs) {
            if (!d.inner) continue;
            open++;
            if (!oldest || d.used < oldest->used) oldest = &d;
        }
        if (open < dirPool || !oldest) break;
        ::closedir(oldest->inner);
        oldest->inner = nullptr;
    }
    dir->inner = ::opendir((base + dir->path).c_str());
    if (!dir->inner) return false;
    for (long skipped = 0; skipped < dir->position; skipped++)
        if (!::readdir(dir->inner)) break;
    return true;
}

SharedFiles::Dir *SharedFiles::dirOpen(const char *path)
{
    std::lock_guard<std::mutex> guard(lock);
    dirs.emplace_back();
    Dir *dir = &dirs.back();
    dir->path = path;
    if (!ensureDir(dir)) {
        int error = errno;
        dirs.pop_back();
        errno = error;
        return nullptr;
    }
    return dir;
}

struct dirent *SharedFiles::dirRead(Dir *dir)
{
    std::lock_guard<std::mutex> guard(lock);
    if (!ensureDir(dir)) return nullptr;
    struct dirent *e = ::readdir(dir->inner);
    if (!e) return nullptr;
    dir->entry = *e;
    dir->position++;
    return &dir->entry;
}

long SharedFiles::dirTell(Dir *dir)
{
    std::lock_guard<std::mutex> guard(lock);
    return dir->position;
}

void SharedFiles::dirSeek(Dir *dir, long position)
{
    std::lock_guard<std::mutex> guard(lock);
    if (dir->inner) ::closedir(dir->inner);
    dir->inner = nullptr;   // reopened, and skipped to there, at the next read
    dir->position = position < 0 ? 0 : position;
}

int SharedFiles::dirClose(Dir *dir)
{
    std::lock_guard<std::mutex> guard(lock);
    int r = dir->inner ? ::closedir(dir->inner) : 0;
    for (auto it = dirs.begin(); it != dirs.end(); ++it)
        if (&*it == dir) {
            dirs.erase(it);
            break;
        }
    return r;
}

int SharedFiles::realDirsOpen()
{
    std::lock_guard<std::mutex> guard(lock);
    int open = 0;
    for (Dir &d : dirs) open += d.inner != nullptr;
    return open;
}

int SharedFiles::realOpen()
{
    std::lock_guard<std::mutex> guard(lock);
    int open = 0;
    for (Node &node : nodes) open += node.real >= 0;
    return open;
}

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "esp_vfs.h"
#include "esp_vfs_ops.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "cacheStats.h"
#include "response.h"
#include "ff.h"
#include "diskio.h"
#include <atomic>
#include <cstring>
#include <strings.h>

static const char *TAG = "cardFs";
static SharedFiles *files;
static std::string mountedAt;

// Directories, each a DIR of the VFS's wrapping one of the layer's.
struct VfsDir {
    DIR dir;      // first: the VFS sets its dd_vfs_idx
    SharedFiles::Dir *core;
};

static std::string below(const char *path)
{
    return std::string(CardFs::UNDER) + path;
}

// Every operation on the card, counted and timed, for "cache stats": each costs the device
// far more than it costs a computer (a folder searched from its start for each name, a FAT
// sector read for each cluster crossed), so a profile of a book's layout on the host says
// little about them. Misses count the calls; missBytes, the bytes read or written; us, the
// microseconds spent in them.
namespace {
CacheStats::Counter cOpen("card open"), cClose("card close"), cRead("card read"), cWrite("card write"),
    cSeek("card seek"), cFstat("card fstat"), cSync("card sync"), cFcntl("card fcntl"), cStat("card stat"),
    cUnlink("card unlink"), cRename("card rename"), cTruncate("card truncate"), cOpendir("card folder open"),
    cReaddir("card folder entry"), cDirSeek("card folder seek"), cClosedir("card folder close"),
    cMkdir("card mkdir"), cRmdir("card rmdir"), cAccess("card access"), cUtime("card utime");
// The kind of file each descriptor reads or writes, by its name, for the per-press accounts
// (response.h): which files the card's calls go to, and how many descriptors are open.
CardFs::KindTotals kindTotals[CardFs::KINDS];
uint8_t fdKind[CARD_OPENS];
std::atomic<int> openNow{0}, openPeak{0};

using Response::kindOf;

struct Timed {
    CacheStats::Counter &counter;
    int64_t from = esp_timer_get_time();
    size_t bytes = 0;
    int fd = -1;
    explicit Timed(CacheStats::Counter &counter, int fd = -1) : counter(counter), fd(fd) {}
    ~Timed()
    {
        int64_t spent = esp_timer_get_time() - from;
        counter.miss(bytes);
        counter.micros += spent;
        if (fd >= 0 && fd < CARD_OPENS) {
            CardFs::KindTotals &k = kindTotals[fdKind[fd]];
            k.calls++;
            k.bytes += bytes;
            k.us += spent;
        }
    }
};
}

CardFs::KindTotals CardFs::kindTotal(int kind) { return kindTotals[kind]; }
int CardFs::openPeakSince(bool reset)
{
    int peak = openPeak;
    if (reset) openPeak = openNow.load();
    return peak;
}
int CardFs::blockSize = 0;

static int vOpen(void *ctx, const char *path, int flags, int mode)
{
    Timed t(cOpen);
    int fd = static_cast<SharedFiles *>(ctx)->open(path, flags, mode);
    if (fd >= 0 && fd < CARD_OPENS) {
        fdKind[fd] = kindOf(path);
        int n = ++openNow;
        if (n > openPeak) openPeak = n;
    }
    return fd;
}
static int vClose(void *ctx, int fd)
{
    Timed t(cClose);
    int r = static_cast<SharedFiles *>(ctx)->close(fd);
    if (r == 0) openNow--;
    return r;
}
static ssize_t vRead(void *ctx, int fd, void *dst, size_t size) { Timed t(cRead, fd); ssize_t n = static_cast<SharedFiles *>(ctx)->read(fd, dst, size); if (n > 0) t.bytes = n; return n; }
static ssize_t vWrite(void *ctx, int fd, const void *src, size_t size) { Timed t(cWrite, fd); ssize_t n = static_cast<SharedFiles *>(ctx)->write(fd, src, size); if (n > 0) t.bytes = n; return n; }
static ssize_t vPread(void *ctx, int fd, void *dst, size_t size, off_t offset) { Timed t(cRead, fd); ssize_t n = static_cast<SharedFiles *>(ctx)->pread(fd, dst, size, offset); if (n > 0) t.bytes = n; return n; }
static ssize_t vPwrite(void *ctx, int fd, const void *src, size_t size, off_t offset) { Timed t(cWrite, fd); ssize_t n = static_cast<SharedFiles *>(ctx)->pwrite(fd, src, size, offset); if (n > 0) t.bytes = n; return n; }
static off_t vLseek(void *ctx, int fd, off_t offset, int whence) { Timed t(cSeek, fd); return static_cast<SharedFiles *>(ctx)->lseek(fd, offset, whence); }
static int vFstat(void *ctx, int fd, struct stat *st) { Timed t(cFstat); return static_cast<SharedFiles *>(ctx)->fstat(fd, st); }
static int vFsync(void *ctx, int fd) { Timed t(cSync); return static_cast<SharedFiles *>(ctx)->fsync(fd); }
static int vFcntl(void *ctx, int fd, int cmd, int arg) { Timed t(cFcntl); return static_cast<SharedFiles *>(ctx)->fcntl(fd, cmd, arg); }
static int vStat(void *ctx, const char *path, struct stat *st) { Timed t(cStat); return static_cast<SharedFiles *>(ctx)->stat(path, st); }
static int vUnlink(void *ctx, const char *path) { Timed t(cUnlink); return static_cast<SharedFiles *>(ctx)->unlink(path); }
static int vRename(void *ctx, const char *from, const char *to) { Timed t(cRename); return static_cast<SharedFiles *>(ctx)->rename(from, to); }
static int vTruncate(void *ctx, const char *path, off_t length) { Timed t(cTruncate); return static_cast<SharedFiles *>(ctx)->truncate(path, length); }
static int vFtruncate(void *ctx, int fd, off_t length) { Timed t(cTruncate); return static_cast<SharedFiles *>(ctx)->ftruncate(fd, length); }

static DIR *vOpendir(void *ctx, const char *name)
{
    Timed t(cOpendir);
    SharedFiles::Dir *core = static_cast<SharedFiles *>(ctx)->dirOpen(name);
    if (!core) return nullptr;
    VfsDir *dir = new (std::nothrow) VfsDir();
    if (!dir) {
        static_cast<SharedFiles *>(ctx)->dirClose(core);
        errno = ENOMEM;
        return nullptr;
    }
    dir->core = core;
    return &dir->dir;
}
static struct dirent *vReaddir(void *ctx, DIR *pdir) { Timed t(cReaddir); return static_cast<SharedFiles *>(ctx)->dirRead(reinterpret_cast<VfsDir *>(pdir)->core); }
static int vReaddirR(void *ctx, DIR *pdir, struct dirent *entry, struct dirent **out)
{
    Timed t(cReaddir);
    struct dirent *e = static_cast<SharedFiles *>(ctx)->dirRead(reinterpret_cast<VfsDir *>(pdir)->core);
    if (e) {
        *entry = *e;
        *out = entry;
    } else {
        *out = nullptr;
    }
    return 0;
}
static long vTelldir(void *ctx, DIR *pdir) { Timed t(cDirSeek); return static_cast<SharedFiles *>(ctx)->dirTell(reinterpret_cast<VfsDir *>(pdir)->core); }
static void vSeekdir(void *ctx, DIR *pdir, long offset) { Timed t(cDirSeek); static_cast<SharedFiles *>(ctx)->dirSeek(reinterpret_cast<VfsDir *>(pdir)->core, offset); }
static int vClosedir(void *ctx, DIR *pdir)
{
    Timed t(cClosedir);
    VfsDir *dir = reinterpret_cast<VfsDir *>(pdir);
    int r = static_cast<SharedFiles *>(ctx)->dirClose(dir->core);
    delete dir;
    return r;
}
static int vMkdir(void *ctx, const char *name, mode_t mode)
{
    Timed t(cMkdir);
    if (::mkdir(below(name).c_str(), mode) != 0) return -1;
    static_cast<SharedFiles *>(ctx)->changedBelow(name, false);
    return 0;
}
static int vRmdir(void *ctx, const char *name)
{
    Timed t(cRmdir);
    if (::rmdir(below(name).c_str()) != 0) return -1;
    static_cast<SharedFiles *>(ctx)->changedBelow(name, true);
    return 0;
}
static int vAccess(void *, const char *path, int amode) { Timed t(cAccess); return ::access(below(path).c_str(), amode); }
static int vUtime(void *ctx, const char *path, const struct utimbuf *times)
{
    Timed t(cUtime);
    if (::utime(below(path).c_str(), times) != 0) return -1;
    static_cast<SharedFiles *>(ctx)->changedBelow(path, false);   // its time, in its folder's listing
    return 0;
}

// A folder listed for the cache by FatFS directly: f_readdir gives each entry's size, time,
// and attributes as it reads the folder, made into what the VFS's stat makes of them.
static int fatDrive = -1;
static bool listFolder(const std::string &path, std::vector<SharedFiles::Listed> &out)
{
    if (fatDrive < 0) return false;
    std::string at = std::to_string(fatDrive) + ":" + path;
    FF_DIR dir;
    if (f_opendir(&dir, at.c_str()) != FR_OK) return false;
    FILINFO info;
    FRESULT res;
    while ((res = f_readdir(&dir, &info)) == FR_OK && info.fname[0]) {
        SharedFiles::Listed e;
        e.name = info.fname;
        memset(&e.st, 0, sizeof e.st);
        e.st.st_size = info.fsize;
        e.st.st_mode = S_IRWXU | S_IRWXG | S_IRWXO | ((info.fattrib & AM_DIR) ? S_IFDIR : S_IFREG);
        struct tm tm = {};
        tm.tm_mday = info.fdate & 0x1f;
        tm.tm_mon = ((info.fdate >> 5) & 0xf) - 1;
        tm.tm_year = (info.fdate >> 9) + 80;
        tm.tm_sec = (info.ftime & 0x1f) * 2;
        tm.tm_min = (info.ftime >> 5) & 0x3f;
        tm.tm_hour = info.ftime >> 11;
        tm.tm_isdst = -1;
        e.st.st_mtime = mktime(&tm);
        out.push_back(std::move(e));
    }
    f_closedir(&dir);
    return res == FR_OK;
}

static const esp_vfs_dir_ops_t dirOps = {
    .stat_p = vStat,
    .link_p = nullptr,
    .unlink_p = vUnlink,
    .rename_p = vRename,
    .opendir_p = vOpendir,
    .readdir_p = vReaddir,
    .readdir_r_p = vReaddirR,
    .telldir_p = vTelldir,
    .seekdir_p = vSeekdir,
    .closedir_p = vClosedir,
    .mkdir_p = vMkdir,
    .rmdir_p = vRmdir,
    .access_p = vAccess,
    .truncate_p = vTruncate,
    .ftruncate_p = vFtruncate,
    .utime_p = vUtime,
};

static const esp_vfs_fs_ops_t fsOps = {
    .write_p = vWrite,
    .lseek_p = vLseek,
    .read_p = vRead,
    .pread_p = vPread,
    .pwrite_p = vPwrite,
    .open_p = vOpen,
    .close_p = vClose,
    .fstat_p = vFstat,
    .fcntl_p = vFcntl,
    .ioctl_p = nullptr,
    .fsync_p = vFsync,
    .dir = &dirOps,
#ifdef CONFIG_VFS_SUPPORT_TERMIOS
    .termios = nullptr,
#endif
#if CONFIG_VFS_SUPPORT_SELECT
    .select = nullptr,
#endif
};

static void layerChanged(const std::string &path, bool removed);

bool CardFs::mount(const char *at, int pool, int maxOpens)
{
    if (!files) files = new SharedFiles(UNDER, pool, maxOpens);
    files->changed = layerChanged;
    esp_err_t err = esp_vfs_register_fs(at, &fsOps, ESP_VFS_FLAG_CONTEXT_PTR | ESP_VFS_FLAG_STATIC, files);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not register %s: %s", at, esp_err_to_name(err));
        return false;
    }
    mountedAt = at;
    return true;
}

void CardFs::unmount()
{
    closeAll();
    // A computer may change anything before the card comes back.
    if (files) files->cacheFolders(nullptr, 0);
    if (!mountedAt.empty()) esp_vfs_unregister(mountedAt.c_str());
    mountedAt.clear();
}

void CardFs::closeAll()
{
    if (files) files->closeAll();
}

// The layer's paths are below its mount point; the hook is given card paths.
static void (*changeHook)(const std::string &path, bool removed);
static void layerChanged(const std::string &path, bool removed)
{
    if (changeHook) changeHook(mountedAt + path, removed);
}

void CardFs::onChange(void (*hook)(const std::string &path, bool removed))
{
    changeHook = hook;
    if (files) files->changed = layerChanged;
}

static int drive = -1;

// The folder cache's budget: the fonts folder's listing takes about 75 KB.
static constexpr size_t FOLDER_CACHE_BYTES = 256 * 1024;

void CardFs::setDrive(int number)
{
    drive = number;
    fatDrive = number;
    // Without PSRAM, folders are not cached: a listing of a folder of fifty files is 7 KB in
    // one block, which such a heap often lacks; FatFs looks each name up instead.
    if (files) files->cacheFolders(BOARD_PSRAM ? listFolder : SharedFiles::Lister(), BOARD_PSRAM ? FOLDER_CACHE_BYTES : 0);
}

namespace {
// The volume's sectors through FatFS's disk layer. The SD host reaches only internal RAM by
// DMA, and reads into anything else a sector a command, so sectors pass through a buffer there.
struct VolumeDisk : CardCheck::Disk {
    static constexpr uint32_t BOUNCE = 32;
    BYTE pdrv;
    LBA_t base;
    uint8_t *bounce;
    bool read(uint32_t sector, uint32_t count, uint8_t *buffer) override
    {
        while (count) {
            uint32_t n = count < BOUNCE ? count : BOUNCE;
            if (disk_read(pdrv, bounce, base + sector, n) != RES_OK) return false;
            memcpy(buffer, bounce, n * 512);
            sector += n, count -= n, buffer += n * 512;
        }
        return true;
    }
    bool write(uint32_t sector, uint32_t count, const uint8_t *buffer) override
    {
        while (count) {
            uint32_t n = count < BOUNCE ? count : BOUNCE;
            memcpy(bounce, buffer, n * 512);
            if (disk_write(pdrv, bounce, base + sector, n) != RES_OK) return false;
            sector += n, count -= n, buffer += n * 512;
        }
        return true;
    }
};
}

bool CardFs::check(bool repair, CardCheck::Report &report, std::string &why)
{
    if (!files || drive < 0) {
        why = "no card";
        return false;
    }
    char path[3] = { (char)('0' + drive), ':', 0 };
    FATFS *fs;
    DWORD freeClusters;
    if (f_getfree(path, &freeClusters, &fs) != FR_OK) {
        why = "the card cannot be read";
        return false;
    }
    uint8_t *bounce = (uint8_t *)heap_caps_malloc(VolumeDisk::BOUNCE * 512, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!bounce) {
        why = "no memory";
        return false;
    }
    int64_t started = esp_timer_get_time();
    bool ok = files->exclusive([&] {
        // FatFS's own lock too, as free space is asked of it directly.
        if (!ff_mutex_take(fs->ldrv)) {
            why = "the card is busy";
            return false;
        }
        VolumeDisk disk;
        disk.pdrv = fs->pdrv;
        disk.base = fs->volbase;
        disk.bounce = bounce;
        bool done = false;
        // Write back the sector FatFS holds, and have it read whatever it next needs afresh.
        if (fs->wflag) {
            bool written = disk_write(fs->pdrv, fs->win, fs->winsect, 1) == RES_OK;
            if (written && fs->n_fats == 2 && fs->winsect - fs->fatbase < fs->fsize)
                written = disk_write(fs->pdrv, fs->win, fs->winsect + fs->fsize, 1) == RES_OK;
            if (!written) why = "the card cannot be written";
            else fs->wflag = 0;
        }
        fs->winsect = (LBA_t)-1;
        CardCheck::Layout layout;
        if (!fs->wflag && CardCheck::readLayout(disk, layout, why)) {
            if (layout.dataStart != fs->database - fs->volbase || layout.entries != fs->n_fatent) {
                why = "the card's layout is not FatFS's";
            } else {
                CardCheck::Options options;
                options.repair = repair;
                report = CardCheck::check(disk, layout, options);
                if (report.freed) fs->free_clst = report.free;
                done = true;
            }
        }
        ff_mutex_give(fs->ldrv);
        return done;
    });
    heap_caps_free(bounce);
    ESP_LOGI(TAG, "Card check: %s in %lld ms", ok ? "done" : why.c_str(), (esp_timer_get_time() - started) / 1000);
    return ok;
}
#endif
