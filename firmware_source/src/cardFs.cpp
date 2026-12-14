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
    return ::fstat(node->real, st);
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

int SharedFiles::stat(const char *path, struct stat *st)
{
    std::lock_guard<std::mutex> guard(lock);
    if (::stat((base + path).c_str(), st) != 0) return -1;
    Node *node = find(keyOf(path));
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
    return ::unlink((base + path).c_str());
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
    return 0;
}

int SharedFiles::truncate(const char *path, off_t length)
{
    std::lock_guard<std::mutex> guard(lock);
    Node *node = find(keyOf(path));
    if (!node) return ::truncate((base + path).c_str(), length);
    if (!ensure(node, true)) return -1;
    node->at = -1;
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

static int vOpen(void *ctx, const char *path, int flags, int mode) { return static_cast<SharedFiles *>(ctx)->open(path, flags, mode); }
static int vClose(void *ctx, int fd) { return static_cast<SharedFiles *>(ctx)->close(fd); }
static ssize_t vRead(void *ctx, int fd, void *dst, size_t size) { return static_cast<SharedFiles *>(ctx)->read(fd, dst, size); }
static ssize_t vWrite(void *ctx, int fd, const void *src, size_t size) { return static_cast<SharedFiles *>(ctx)->write(fd, src, size); }
static ssize_t vPread(void *ctx, int fd, void *dst, size_t size, off_t offset) { return static_cast<SharedFiles *>(ctx)->pread(fd, dst, size, offset); }
static ssize_t vPwrite(void *ctx, int fd, const void *src, size_t size, off_t offset) { return static_cast<SharedFiles *>(ctx)->pwrite(fd, src, size, offset); }
static off_t vLseek(void *ctx, int fd, off_t offset, int whence) { return static_cast<SharedFiles *>(ctx)->lseek(fd, offset, whence); }
static int vFstat(void *ctx, int fd, struct stat *st) { return static_cast<SharedFiles *>(ctx)->fstat(fd, st); }
static int vFsync(void *ctx, int fd) { return static_cast<SharedFiles *>(ctx)->fsync(fd); }
static int vFcntl(void *ctx, int fd, int cmd, int arg) { return static_cast<SharedFiles *>(ctx)->fcntl(fd, cmd, arg); }
static int vStat(void *ctx, const char *path, struct stat *st) { return static_cast<SharedFiles *>(ctx)->stat(path, st); }
static int vUnlink(void *ctx, const char *path) { return static_cast<SharedFiles *>(ctx)->unlink(path); }
static int vRename(void *ctx, const char *from, const char *to) { return static_cast<SharedFiles *>(ctx)->rename(from, to); }
static int vTruncate(void *ctx, const char *path, off_t length) { return static_cast<SharedFiles *>(ctx)->truncate(path, length); }
static int vFtruncate(void *ctx, int fd, off_t length) { return static_cast<SharedFiles *>(ctx)->ftruncate(fd, length); }

static DIR *vOpendir(void *ctx, const char *name)
{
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
static struct dirent *vReaddir(void *ctx, DIR *pdir) { return static_cast<SharedFiles *>(ctx)->dirRead(reinterpret_cast<VfsDir *>(pdir)->core); }
static int vReaddirR(void *ctx, DIR *pdir, struct dirent *entry, struct dirent **out)
{
    struct dirent *e = static_cast<SharedFiles *>(ctx)->dirRead(reinterpret_cast<VfsDir *>(pdir)->core);
    if (e) {
        *entry = *e;
        *out = entry;
    } else {
        *out = nullptr;
    }
    return 0;
}
static long vTelldir(void *ctx, DIR *pdir) { return static_cast<SharedFiles *>(ctx)->dirTell(reinterpret_cast<VfsDir *>(pdir)->core); }
static void vSeekdir(void *ctx, DIR *pdir, long offset) { static_cast<SharedFiles *>(ctx)->dirSeek(reinterpret_cast<VfsDir *>(pdir)->core, offset); }
static int vClosedir(void *ctx, DIR *pdir)
{
    VfsDir *dir = reinterpret_cast<VfsDir *>(pdir);
    int r = static_cast<SharedFiles *>(ctx)->dirClose(dir->core);
    delete dir;
    return r;
}
static int vMkdir(void *, const char *name, mode_t mode) { return ::mkdir(below(name).c_str(), mode); }
static int vRmdir(void *, const char *name) { return ::rmdir(below(name).c_str()); }
static int vAccess(void *, const char *path, int amode) { return ::access(below(path).c_str(), amode); }
static int vUtime(void *, const char *path, const struct utimbuf *times) { return ::utime(below(path).c_str(), times); }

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
};

bool CardFs::mount(const char *at, int pool, int maxOpens)
{
    if (!files) files = new SharedFiles(UNDER, pool, maxOpens);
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
    if (!mountedAt.empty()) esp_vfs_unregister(mountedAt.c_str());
    mountedAt.clear();
}

void CardFs::closeAll()
{
    if (files) files->closeAll();
}
#endif
