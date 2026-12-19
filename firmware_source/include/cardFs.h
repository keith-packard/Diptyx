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

#include <cstdint>
#include <functional>
#include <list>
#include <mutex>
#include <string>
#include <vector>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "cardCheck.h"

// The card as every task sees it. FatFS keeps a file's size and clusters in each open
// handle, so two handles on one file each save their own picture of it, and the card is
// left pointing a file at freed clusters; and its open handles are few and fixed. This layer
// sits at /sdcard over FatFS at /fat and gives every task one view of each file:
//
// - Every open of a file shares one FatFS handle, each opener with its own position, so a
//   reader sees a writer's data and size at once, as on Unix.
// - Any number of files may be open: at most `pool` FatFS handles are, the one used least
//   recently closed (writing back what was written) and reopened when next used.
// - stat gives an open file's size as written so far.
// - An open file cannot be removed (EBUSY), as FatFS cannot keep a removed file's clusters
//   for those reading it; it can be renamed, and its openers follow it (the open book is
//   moved aside so a new copy may be written in its place).
//
// - Directories are shared the same way: any number open over a few FatFS directories, the
//   one read least recently closed, and reopened when next read, past the entries it had
//   returned. FatFS counts open directories with open files (FF_FS_LOCK), and a host's
//   parallel find over 9P held dozens.
class SharedFiles {
public:
    SharedFiles(const std::string &under, int pool, int maxOpens, int dirPool = 8);
    int open(const char *path, int flags, int mode);
    int close(int fd);
    ssize_t read(int fd, void *dst, size_t size);
    ssize_t write(int fd, const void *src, size_t size);
    ssize_t pread(int fd, void *dst, size_t size, off_t offset);
    ssize_t pwrite(int fd, const void *src, size_t size, off_t offset);
    off_t lseek(int fd, off_t offset, int whence);
    int fstat(int fd, struct stat *st);
    int fsync(int fd);
    int ftruncate(int fd, off_t length);
    int fcntl(int fd, int cmd, int arg);
    int stat(const char *path, struct stat *st);
    int unlink(const char *path);
    int rename(const char *from, const char *to);
    int truncate(const char *path, off_t length);
    // Close every FatFS handle, writing back what was written; the files stay open, reopened
    // when next used. Before the card is unmounted.
    void closeAll();
    // FatFS handles open now, for tests.
    int realOpen();
    // Run f with the layer locked and every FatFS handle closed (written back), so FatFS has
    // nothing in hand and no task reaches the card through the layer until f returns. The
    // files stay open, reopened when next used.
    template <class F> auto exclusive(F f)
    {
        std::lock_guard<std::mutex> guard(lock);
        for (Node &node : nodes) closeReal(&node);
        return f();
    }
    // An open directory. Its entries are copied into it, so another task taking its FatFS
    // directory leaves the entry just read whole. dirOpen returns null (errno set) when the
    // directory cannot be opened.
    struct Dir {
        std::string path;
        DIR *inner = nullptr;   // its FatFS directory, while it holds one
        long position = 0;      // entries returned
        uint32_t used = 0;
        struct dirent entry;
    };
    Dir *dirOpen(const char *path);
    struct dirent *dirRead(Dir *dir);
    long dirTell(Dir *dir);
    void dirSeek(Dir *dir, long position);
    int dirClose(Dir *dir);
    // FatFS directories open now, for tests.
    int realDirsOpen();
    // The path under the layer: the FatFS path of a card path.
    std::string under(const char *path) const { return base + path; }
    // Called, by the task making it, with each change to the card through the layer: a file
    // written (at its last close) or truncated, a folder made, either renamed (its old path
    // removed, its new one changed), or removed. The path is the layer's (as given to open);
    // the hook is called with the layer locked, so it must not use the card.
    using ChangeHook = void (*)(const std::string &path, bool removed);
    ChangeHook changed = nullptr;
    // A change, with the layer locked: the folders cached for it are dropped, and the hook told.
    void notify(const std::string &path, bool removed)
    {
        forget(path);
        if (changed) changed(path, removed);
    }
    // A change made below the layer (a folder made or removed, a file's time set), told as one
    // made through it, the layer locked for it.
    void changedBelow(const std::string &path, bool removed)
    {
        std::lock_guard<std::mutex> guard(lock);
        notify(path, removed);
    }

    // The folder cache. Finding a name, FatFS reads its folder from the start, every time,
    // from the card: in the fonts folder (859 entries) a stat took 58 ms and 107 sector reads.
    // So a folder's entries are listed once, sizes, times, and kinds with them, and later stats
    // of names in it (found or not) are answered from the list, until a change through the
    // layer in that folder drops it. A file open through the layer is stat'ed afresh, as its
    // folder's entry may lag what has been written to it. Folders are kept within a budget of
    // bytes, the one used least recently dropped first.
    struct Listed {
        std::string name;
        struct stat st;
    };
    // Lists a folder (the layer's path, such as "/fonts") whole, or returns false.
    using Lister = std::function<bool(const std::string &path, std::vector<Listed> &out)>;
    void cacheFolders(Lister list, size_t budget)
    {
        std::lock_guard<std::mutex> guard(lock);
        lister = std::move(list);
        folderBudget = budget;
        folders.clear();
        folderBytes = 0;
    }
    // Stats answered from the cache, and folders listed for it, since the layer was made.
    uint32_t folderHits = 0, folderLists = 0;

private:
    struct Node {
        std::string path, key;
        int real = -1;          // the FatFS handle, or -1 while it is closed
        bool writable = false;  // it was opened for writing
        off_t at = -1;          // where the FatFS handle is, or -1 if not known
        int refs = 0, writers = 0;
        int error = 0;          // a write-back that failed while it was closed for room
        bool changed = false;   // made, written, or truncated since it was opened
        uint32_t used = 0;
    };
    struct Handle {
        Node *node = nullptr;
        off_t offset = 0;
        int flags = 0;
    };
    std::string base;
    int pool, maxOpens, dirPool;
    std::list<Dir> dirs;        // stable addresses
    std::list<Node> nodes;      // stable addresses
    std::vector<Handle> handles;
    std::mutex lock;
    uint32_t clock = 0;
    struct Folder {
        std::string key;              // its path, without case
        std::vector<Listed> entries;  // by name without case (Listed::name holds the key)
        size_t bytes = 0;
        uint32_t used = 0;
    };
    Lister lister;
    std::list<Folder> folders;
    size_t folderBytes = 0, folderBudget = 0;
    Folder *folderOf(const std::string &path);
    void forget(const std::string &path);

    static std::string keyOf(const char *path);
    Node *find(const std::string &key);
    Handle *handle(int fd);
    bool makeRoom(Node *keep);
    bool ensure(Node *node, bool write);
    bool seekTo(Node *node, off_t offset);
    void closeReal(Node *node);
    ssize_t readAt(Handle *h, void *dst, size_t size, off_t offset);
    ssize_t writeAt(Handle *h, const void *src, size_t size, off_t offset);
    bool ensureDir(Dir *dir);
};

// FatFS handles the layer keeps open at most, and files open through it at most (the VFS
// numbers 64 descriptors in all, sockets and the console's among them).
static constexpr int CARD_HANDLES = 12;
static constexpr int CARD_OPENS = 40;

namespace CardFs {
// FatFS's own mount point, under the layer; its own calls (free space) name it.
static constexpr const char *UNDER = "/fat";
// Register the layer at `at` over FatFS mounted at UNDER.
bool mount(const char *at, int pool, int maxOpens);
void unmount();
void closeAll();
// Call hook with each change any task makes to the card, its path a card path (/sdcard/...).
void onChange(void (*hook)(const std::string &path, bool removed));
// The FatFS drive the card is, once mounted.
void setDrive(int drive);
// The card's calls by the kind of file they go to (by its name), and the most descriptors
// open at once since the last reset, for the per-press accounts (response.h).
static constexpr int KINDS = 5;   // Response::Kind's
struct KindTotals {
    uint32_t calls = 0;
    uint64_t bytes = 0, us = 0;
};
KindTotals kindTotal(int kind);
int openPeakSince(bool reset);
// The block size fstat reports, which stdio sizes each file's buffer by at its first read
// or write; 0 leaves FatFS's (CONFIG_FATFS_VFS_FSTAT_BLKSIZE, whose 0 gives picolibc's
// 128 bytes). The console's "card blksize N" sets it, for measuring.
extern int blockSize;
// Check the card (cardCheck.h) with every task kept off it, freeing lost clusters if repair.
// False, with why, when it could not be checked at all.
bool check(bool repair, CardCheck::Report &report, std::string &why);
}
