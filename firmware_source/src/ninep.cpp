/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 * Copyright (c) 2019 Ha Thach (tinyusb.org)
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

// The SD card served as 9P2000.L on the second USB serial port (see ninep.h).
//
// One request at a time: the task reads a whole message (size[4] type[1] tag[2] ...), acts
// on it, and writes the reply before reading the next. Bytes are taken from TinyUSB only as
// a message needs them, so a slow card holds the host back through USB's own flow control
// instead of losing data. Error numbers in replies are Linux's, as v9fs expects, mapped from
// picolibc's where they differ.

#include "cardFs.h"
#include "device.h"
#include "ninep.h"
#include "mtp.h"

#include <algorithm>
#include <atomic>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tusb.h"
#include "device/usbd_pvt.h"

static void readAname(const std::string &aname);
static const char *TAG = "9P";
static const char *ROOT = "/sdcard";
static const uint8_t ITF_FILES_COMM = 2;     // the descriptor's second CDC function (main.cpp)
static const uint32_t MAX_MSIZE = 16384;
static const uint32_t NOFID = 0xffffffff;

// 9P2000.L message types
enum : uint8_t {
    Rlerror = 7, Tstatfs = 8, Tlopen = 12, Tlcreate = 14, Tsymlink = 16, Tmknod = 18,
    Trename = 20, Treadlink = 22, Tgetattr = 24, Tsetattr = 26, Txattrwalk = 30,
    Txattrcreate = 32, Treaddir = 40, Tfsync = 50, Tlock = 52, Tgetlock = 54, Tlink = 70,
    Tmkdir = 72, Trenameat = 74, Tunlinkat = 76, Tversion = 100, Tauth = 102, Tattach = 104,
    Tflush = 108, Twalk = 110, Tread = 116, Twrite = 118, Tclunk = 120, Tremove = 122,
};

// Linux's error numbers
enum : uint32_t {
    L_EPERM = 1, L_ENOENT = 2, L_EIO = 5, L_EBADF = 9, L_EACCES = 13, L_EBUSY = 16,
    L_EEXIST = 17, L_EXDEV = 18, L_ENOTDIR = 20, L_EISDIR = 21, L_EINVAL = 22, L_ENFILE = 23,
    L_EMFILE = 24, L_EFBIG = 27,
    L_ENOSPC = 28, L_EROFS = 30, L_ENAMETOOLONG = 36, L_ENOTEMPTY = 39, L_EPROTO = 71,
    L_EOPNOTSUPP = 95,
};

static uint32_t linuxErrno(int e)
{
    switch (e) {
    case EPERM: return L_EPERM;
    case ENOENT: return L_ENOENT;
    case EBADF: return L_EBADF;
    case EACCES: return L_EACCES;
    case EBUSY: return L_EBUSY;
    case ENFILE: return L_ENFILE;
    case EMFILE: return L_EMFILE;
    case EEXIST: return L_EEXIST;
    case EXDEV: return L_EXDEV;
    case ENOTDIR: return L_ENOTDIR;
    case EISDIR: return L_EISDIR;
    case EINVAL: return L_EINVAL;
    case EFBIG: return L_EFBIG;
    case ENOSPC: return L_ENOSPC;
    case EROFS: return L_EROFS;
    case ENAMETOOLONG: return L_ENAMETOOLONG;
    case ENOTEMPTY: return L_ENOTEMPTY;
    default: return L_EIO;
    }
}

// --- State shared with the main loop ---

static std::mutex lock;
static std::vector<Ninep::Change> changes;
static bool fontsChanged = false;
static std::atomic<int64_t> writtenAt{0};
static std::string protectedPath;
static volatile int64_t lastRequestTime = 0;
static volatile bool isAttached = false;
static volatile bool holdsFiles = false;     // whether the session has any fid open

const char *const Ninep::REPLACED_COPY = "/sdcard/book_data/replaced-open-book";
static std::string replacedPath;

// The open book's file, which a host may not change under the reader: once it has been moved
// aside, the name holds a new file, which it may.
static bool isProtected(const std::string &path)
{
    std::lock_guard<std::mutex> guard(lock);
    return !protectedPath.empty() && strcasecmp(path.c_str(), protectedPath.c_str()) == 0 &&
           strcasecmp(path.c_str(), replacedPath.c_str()) != 0;
}

// Writing over the open book moves it aside first. The card layer renames an open file and
// its openers follow it, so the reader goes on reading it; the main loop reopens the book
// once the new file is written.
static bool moveAside(const std::string &path)
{
    unlink(Ninep::REPLACED_COPY);
    if (rename(path.c_str(), Ninep::REPLACED_COPY) != 0) {
        ESP_LOGW(TAG, "could not move the open book aside: %s", strerror(errno));
        return false;
    }
    std::lock_guard<std::mutex> guard(lock);
    replacedPath = path;
    ESP_LOGI(TAG, "moved the open book aside to be replaced: %s", path.c_str());
    return true;
}

std::string Ninep::replaced()
{
    std::lock_guard<std::mutex> guard(lock);
    return replacedPath;
}

void Ninep::replacedDone()
{
    unlink(REPLACED_COPY);
    std::lock_guard<std::mutex> guard(lock);
    replacedPath.clear();
}

static bool isBook(const std::string &path)
{
    const char *dot = strrchr(path.c_str(), '.');
    return dot && (strcasecmp(dot, ".epub") == 0 || strcasecmp(dot, ".cbz") == 0 || strcasecmp(dot, ".txt") == 0);
}

static bool inFonts(const std::string &path)
{
    std::string fonts = std::string(ROOT) + "/fonts/";
    return strncasecmp(path.c_str(), fonts.c_str(), fonts.size()) == 0;
}

// Note a changed file, or every file under a changed folder
static void noteChange(const std::string &path, bool removed, bool isDir)
{
    if (isDir) {
        if (DIR *d = opendir(path.c_str())) {
            while (struct dirent *e = readdir(d))
                if (e->d_name[0] != '.') noteChange(path + "/" + e->d_name, removed, e->d_type == DT_DIR);
            closedir(d);
        }
        return;
    }
    std::lock_guard<std::mutex> guard(lock);
    writtenAt = esp_timer_get_time();
    if (inFonts(path)) fontsChanged = true;
    else if (isBook(path)) changes.push_back({path, removed});
}

// --- Paths ---

// Whether a name may be seen: not Windows' volume information, and not the firmware's own
// data (passwords and logins live there) at the card's top level. Names starting with a dot
// are ordinary files to a mounting system (rsync's temporary files, editors' backups, a
// desktop's trash), unlike over Wi-Fi, so they are shown; the library skips them anyway.
static bool visible(const std::string &dir, const char *name)
{
    if (!name[0] || !strcmp(name, ".") || !strcmp(name, "..") ||
        strcasecmp(name, "System Volume Information") == 0) return false;
    if (dir == ROOT && strcasecmp(name, "book_data") == 0) return false;
    return !strchr(name, '/') && !strchr(name, '\\');
}

static uint64_t pathHash(const std::string &path)
{
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : path) h = (h ^ c) * 1099511628211ULL;
    return h;
}

// The types private to this file are in unnamed namespaces: with inline methods, another
// file's types of the same names (mtp.cpp's In and Out) would be one to the linker.
namespace {
struct Qid {
    uint8_t type;
    uint32_t version;
    uint64_t path;
};
} // namespace

// FATFS cannot stat its own mount point, so the root is described here
static bool describe(const std::string &path, struct stat &st)
{
    if (path == ROOT) {
        memset(&st, 0, sizeof st);
        st.st_mode = S_IFDIR | 0755;
        return true;
    }
    return stat(path.c_str(), &st) == 0;
}

static Qid qidOf(const std::string &path, const struct stat &st)
{
    return {(uint8_t)(S_ISDIR(st.st_mode) ? 0x80 : 0), (uint32_t)st.st_mtime, pathHash(path)};
}

// --- Messages ---

namespace {
struct In {
    const uint8_t *p, *end;
    bool ok = true;
    bool need(size_t n) { if ((size_t)(end - p) < n) ok = false; return ok; }
    uint8_t u8() { if (!need(1)) return 0; return *p++; }
    uint16_t u16() { if (!need(2)) return 0; uint16_t v = p[0] | p[1] << 8; p += 2; return v; }
    uint32_t u32() { if (!need(4)) return 0; uint32_t v = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; p += 4; return v; }
    uint64_t u64() { uint64_t lo = u32(); return lo | (uint64_t)u32() << 32; }
    std::string str() { uint16_t n = u16(); if (!need(n)) return ""; std::string s((const char *)p, n); p += n; return s; }
    const uint8_t *bytes(size_t n) { if (!need(n)) return nullptr; const uint8_t *b = p; p += n; return b; }
};
} // namespace

namespace {
struct Out {
    uint8_t *buf;
    size_t pos = 0, cap;
    bool ok = true;
    void u8(uint8_t v) { if (pos + 1 > cap) { ok = false; return; } buf[pos++] = v; }
    void u16(uint16_t v) { u8(v); u8(v >> 8); }
    void u32(uint32_t v) { u16(v); u16(v >> 16); }
    void u64(uint64_t v) { u32(v); u32(v >> 32); }
    void str(const std::string &s) { u16(s.size()); bytes(s.data(), s.size()); }
    void bytes(const void *b, size_t n) { if (pos + n > cap) { ok = false; return; } memcpy(buf + pos, b, n); pos += n; }
    void qid(const Qid &q) { u8(q.type); u32(q.version); u64(q.path); }
};
} // namespace

// --- Fids ---

namespace {
struct Fid {
    std::string path;
    bool isDir = false;
    int fd = -1;
    DIR *dir = nullptr;
    uint64_t dirOffset = 0;      // entries returned so far from dir
    std::string pendingName;     // an entry read but not yet returned, as it did not fit
    uint8_t pendingType = 0;
    bool hasPending = false;
    bool wrote = false;
    uint32_t lateError = 0;      // a write acknowledged before it failed, reported next
    uint32_t owner = 0;          // the uid and gid it was attached as, which files are shown
    uint32_t group = NOFID;      // owned by (NOFID: no group, shown as nogroup)
};
} // namespace

static std::map<uint32_t, Fid> fids;
static uint32_t msize = 8192;

// The owner, group, and modes the mount gives every file, from the attach's aname (uid, gid,
// dmode, fmode), as vfat's mount options do. Every attach of a mount carries the same aname,
// so under access=client, where each user attaches as themselves and the client checks
// permissions by what the files report, everyone sees one owner and one set of modes, and a
// group-writable mount lets the group in. Without them, files are shown as the attaching
// user's, 0755 and 0644.
namespace {
struct Presented {
    uint32_t owner = NOFID, group = NOFID;  // NOFID: the attaching user's (Fid::owner, group)
    uint32_t dirMode = 0755, fileMode = 0644;
};
} // namespace
static Presented presented;

static void release(Fid &f)
{
    if (f.fd >= 0) close(f.fd);
    if (f.dir) closedir(f.dir);
    f.fd = -1;
    f.dir = nullptr;
    if (f.wrote) noteChange(f.path, false, false);
    f.wrote = false;
}

// FatFs keeps no locks here (CONFIG_FATFS_FS_LOCK is 0), and each open file caches its
// size, cluster chain, and directory entry, writing them back when closed. Truncating,
// removing, or renaming a file through its path while another handle has it open leaves
// that handle to write stale entries over the change, pointing the file at freed
// clusters. So a file open through some fid is truncated through that fid's handle, and
// is not removed or renamed until it is closed.
// The card layer (cardFs.h) opens any number of files over a few FatFS handles, up to
// CARD_OPENS in all, which the firmware shares: about ten of its own at once. The server
// keeps to its share, answering EMFILE past it, so the firmware's own opens never fail for
// want of room (they did when the host could take every handle: its fonts drew blanks).
static const int MAX_OPEN_FILES = 24;
static int openFiles()
{
    int count = 0;
    for (auto &[id, f] : fids) count += f.fd >= 0;
    return count;
}

static int openFd(const std::string &path)
{
    for (auto &[id, f] : fids)
        if (f.fd >= 0 && f.path == path) return f.fd;
    return -1;
}

// --- Card work alongside USB ---
//
// The card and USB each take about half of a bulk copy's time, so a second task does the
// card's part of reads and writes while this one moves messages. A write is acknowledged
// once handed over, and written while the next message arrives; a full read starts reading
// the next chunk while its reply goes out, and the next read takes it if it asks for exactly
// that. Every request first waits for the work in progress, so the card sees operations in
// the order they came. 9P acknowledges a write as accepted, not stored (Tfsync stores), so a
// write failing after its acknowledgment is reported by the file's next write, fsync, or
// clunk; with little space left, writes wait for the card instead, so a full card is
// reported at once.

namespace {
struct CardJob {
    bool busy = false, write = false;
    uint32_t fid = 0;
    int fd = -1;
    uint64_t offset = 0;
    uint32_t count = 0;
    int32_t result = 0;          // bytes done, or -errno
};
} // namespace

static const uint64_t LOW_SPACE = 4 << 20;
static CardJob job;
static uint8_t *jobBuf;
static SemaphoreHandle_t jobStart, jobDone;

static void cardWorker(void *)
{
    for (;;) {
        xSemaphoreTake(jobStart, portMAX_DELAY);
        int32_t r;
        if (lseek(job.fd, job.offset, SEEK_SET) < 0) r = -errno;
        else {
            ssize_t n = job.write ? write(job.fd, jobBuf, job.count) : read(job.fd, jobBuf, job.count);
            r = n < 0 ? -errno : (int32_t)n;
        }
        job.result = r;
        xSemaphoreGive(jobDone);
    }
}

// Wait for the card work in progress, if any, and return it (busy cleared).
static CardJob finishCardWork()
{
    CardJob done = job;
    if (job.busy) {
        xSemaphoreTake(jobDone, portMAX_DELAY);
        done = job;
        job.busy = false;
        done.busy = false;
        if (done.write) {
            auto it = fids.find(done.fid);
            if (it != fids.end() && done.result != (int32_t)done.count)
                it->second.lateError = done.result < 0 ? linuxErrno(-done.result) : L_ENOSPC;
        }
    }
    return done;
}

static void startCardWork(bool write, uint32_t fid, int fd, uint64_t offset, uint32_t count)
{
    job.busy = true;
    job.write = write;
    job.fid = fid;
    job.fd = fd;
    job.offset = offset;
    job.count = count;
    xSemaphoreGive(jobStart);
}

static bool roomToDefer(uint32_t count)
{
    uint64_t total = 0, free = 0;
    return esp_vfs_fat_info(CardFs::UNDER, &total, &free) == ESP_OK && free > LOW_SPACE + count;
}

static void resetSession()
{
    finishCardWork();
    for (auto &[id, f] : fids) release(f);
    fids.clear();
    holdsFiles = false;
    presented = Presented();
}

// --- Transport ---
//
// The port is a CDC ACM function to the host, but its endpoints are driven here, by a
// TinyUSB class driver of our own, rather than by TinyUSB's CDC class. The CDC class
// receives a packet (64 bytes) a transfer, as Linux sends no zero-length packet to end a
// transfer that fills its buffer, and each packet then waits for TinyUSB's task to store
// it and ask for the next: about 425 KB/s. 9P messages carry their length, so each receive
// here asks for what the message still needs, rounded up to whole packets: the transfer
// ends with the message's last packet, short or exactly filling it, never waiting for a
// zero-length packet. Replies go out as one transfer each.
//
// The controller's DMA reaches only internal RAM, so transfers go through internal bounce
// buffers and are copied to and from the PSRAM message buffers.

static const uint8_t PACKET = 64;
static const uint32_t CHUNK = 4096;                 // bytes a transfer, a multiple of PACKET

static uint8_t epOut, epIn, itfComm;
static std::atomic<uint32_t> generation;                // counts bus resets and configurations
static SemaphoreHandle_t received, sentSem;
static std::atomic<uint32_t> receivedBytes;
static uint8_t *rxBounce, *txBounce;
static uint8_t *inBuf, *outBuf;
static uint32_t inHave;                             // bytes of inBuf received so far
static cdc_line_coding_t lineCoding = {115200, 0, 0, 8};

static void driverInit() {}

static void driverReset(uint8_t)
{
    epOut = epIn = 0;
    isAttached = false;     // TinyUSB resets the drivers when the cable is pulled, and at a bus reset
    holdsFiles = false;
    Device::wake();         // the main loop looks at USB power
    generation++;
    if (received) xSemaphoreGive(received);
    if (sentSem) xSemaphoreGive(sentSem);
}

// Adapted from TinyUSB's cdcd_open (src/class/cdc/cdc_device.c), Ha Thach's, whose
// copyright is at the top of this file.
static uint16_t driverOpen(uint8_t rhport, const tusb_desc_interface_t *itf, uint16_t maxLen)
{
    // Claim the second CDC function only; the console's goes to TinyUSB's CDC class
    if (itf->bInterfaceClass != TUSB_CLASS_CDC || itf->bInterfaceNumber != ITF_FILES_COMM) return 0;
    uint16_t len = sizeof(tusb_desc_interface_t);
    const uint8_t *p = tu_desc_next(itf);
    while (tu_desc_type(p) == TUSB_DESC_CS_INTERFACE && len <= maxLen) {
        len += tu_desc_len(p);
        p = tu_desc_next(p);
    }
    if (tu_desc_type(p) == TUSB_DESC_ENDPOINT) {    // notifications: opened, never sent
        if (!usbd_edpt_open(rhport, (const tusb_desc_endpoint_t *)p)) return 0;
        len += tu_desc_len(p);
        p = tu_desc_next(p);
    }
    if (tu_desc_type(p) != TUSB_DESC_INTERFACE ||
        ((const tusb_desc_interface_t *)p)->bInterfaceClass != TUSB_CLASS_CDC_DATA) return 0;
    len += tu_desc_len(p);
    p = tu_desc_next(p);
    if (!usbd_open_edpt_pair(rhport, p, 2, TUSB_XFER_BULK, &epOut, &epIn)) return 0;
    len += 2 * sizeof(tusb_desc_endpoint_t);
    itfComm = itf->bInterfaceNumber;
    generation++;
    if (received) xSemaphoreGive(received);
    return len;
}

static bool driverControl(uint8_t rhport, uint8_t stage, const tusb_control_request_t *request)
{
    if (request->bmRequestType_bit.type != TUSB_REQ_TYPE_CLASS || request->wIndex != itfComm) return false;
    switch (request->bRequest) {
    case CDC_REQUEST_SET_LINE_CODING:
    case CDC_REQUEST_GET_LINE_CODING:
        if (stage == CONTROL_STAGE_SETUP) tud_control_xfer(rhport, request, &lineCoding, sizeof lineCoding);
        return true;
    case CDC_REQUEST_SET_CONTROL_LINE_STATE:
        if (stage == CONTROL_STAGE_SETUP) tud_control_status(rhport, request);
        return true;
    default:
        return false;
    }
}

static bool driverXfer(uint8_t, uint8_t ep, xfer_result_t, uint32_t bytes)
{
    if (ep == epOut) {
        receivedBytes = bytes;
        xSemaphoreGive(received);
    } else if (ep == epIn) {
        xSemaphoreGive(sentSem);
    }
    return true;
}

static const usbd_class_driver_t driver = {
    .name = "9P",
    .init = driverInit,
    .deinit = nullptr,
    .reset = driverReset,
    .open = driverOpen,
    .control_xfer_cb = driverControl,
    .xfer_cb = driverXfer,
    .sof = nullptr,
};

// TinyUSB's application drivers: this one, for the second configuration's 9P port, and
// MTP's, for the first configuration's MTP interface; each claims only its own interface.
extern "C" const usbd_class_driver_t *usbd_app_driver_get_cb(uint8_t *count)
{
    static const usbd_class_driver_t drivers[2] = {driver, *static_cast<const usbd_class_driver_t *>(Mtp::classDriver())};
    *count = 2;
    return drivers;
}

// Receive up to want bytes (a multiple of PACKET, at most CHUNK) into inBuf after what it
// holds. False when the bus was reset or the port closed, so the caller starts over.
static bool receive(uint32_t want, uint32_t gen)
{
    for (;;) {
        if (gen != generation || !epOut) return false;
        if (usbd_edpt_claim(0, epOut)) break;
        vTaskDelay(1);
    }
    xSemaphoreTake(received, 0);
    bool ok = usbd_edpt_xfer(0, epOut, rxBounce, want);
    usbd_edpt_release(0, epOut);
    if (!ok) return false;
    while (xSemaphoreTake(received, pdMS_TO_TICKS(1000)) != pdTRUE)
        if (gen != generation) return false;
    if (gen != generation) return false;
    uint32_t n = std::min<uint32_t>(receivedBytes.load(), want);
    memcpy(inBuf + inHave, rxBounce, n);
    inHave += n;
    return true;
}

// Read one whole message into inBuf, returning its size (0 when the bus was reset). Bytes
// past it (a host may send the next message in the same packet) stay for the next call.
static uint32_t readMessage(uint32_t gen)
{
    while (inHave < 4)
        if (!receive(PACKET, gen)) return 0;
    uint32_t size = inBuf[0] | inBuf[1] << 8 | inBuf[2] << 16 | (uint32_t)inBuf[3] << 24;
    if (size < 7 || size > MAX_MSIZE) return UINT32_MAX;
    while (inHave < size) {
        uint32_t want = (size - inHave + PACKET - 1) / PACKET * PACKET;
        // never past the buffer's end, whatever a misbehaving host might add
        want = std::min({want, CHUNK, (MAX_MSIZE + PACKET - inHave) / PACKET * PACKET});
        if (!receive(want, gen)) return 0;
    }
    return size;
}

static void consumeMessage(uint32_t size)
{
    memmove(inBuf, inBuf + size, inHave - size);
    inHave -= size;
}

// Send a reply. One whose length is a whole number of packets ends with a zero-length
// packet: Linux's CDC driver reads in requests of two packets, which complete only when
// full or ended by a short packet, so the reply's last packet would otherwise wait.
static bool send(const uint8_t *buf, uint32_t n, uint32_t gen)
{
    bool zlp = n % PACKET == 0;
    for (uint32_t sent = 0; sent < n || zlp; ) {
        uint32_t len = std::min(n - sent, CHUNK);
        if (!len) zlp = false;
        memcpy(txBounce, buf + sent, len);
        for (;;) {
            if (gen != generation || !epIn) return false;
            if (usbd_edpt_claim(0, epIn)) break;
            vTaskDelay(1);
        }
        xSemaphoreTake(sentSem, 0);
        bool ok = usbd_edpt_xfer(0, epIn, txBounce, len);
        usbd_edpt_release(0, epIn);
        if (!ok) return false;
        while (xSemaphoreTake(sentSem, pdMS_TO_TICKS(1000)) != pdTRUE)
            if (gen != generation) return false;
        if (gen != generation) return false;
        sent += len;
    }
    return true;
}

// --- Requests ---

static void begin(Out &o, uint8_t type, uint16_t tag)
{
    o.pos = 0;
    o.u32(0);
    o.u8(type);
    o.u16(tag);
}

static void error(Out &o, uint16_t tag, uint32_t ecode)
{
    begin(o, Rlerror, tag);
    o.u32(ecode);
}

static int localFlags(uint32_t l)
{
    int flags;
    switch (l & 3) {
    case 1: flags = O_WRONLY; break;
    case 2: flags = O_RDWR; break;
    default: flags = O_RDONLY; break;
    }
    if (l & 00100) flags |= O_CREAT;
    if (l & 00200) flags |= O_EXCL;
    if (l & 01000) flags |= O_TRUNC;
    if (l & 02000) flags |= O_APPEND;
    return flags;
}

static bool writes(uint32_t l) { return (l & 3) != 0 || (l & (01000 | 00100)); }

// Requests served, by type, and bytes read and written, for the console's "status".
static std::atomic<uint32_t> requestCounts[128];
static std::atomic<uint64_t> bytesRead, bytesWritten;

void Ninep::printStats()
{
    static const struct { uint8_t type; const char *name; } names[] = {
        {Twalk, "walk"}, {Tgetattr, "getattr"}, {Tlopen, "open"}, {Tread, "read"}, {Treaddir, "readdir"},
        {Tclunk, "clunk"}, {Twrite, "write"}, {Tlcreate, "create"}, {Tsetattr, "setattr"}, {Tmkdir, "mkdir"},
        {Trenameat, "rename"}, {Trename, "rename"}, {Tunlinkat, "unlink"}, {Tremove, "remove"}, {Tfsync, "fsync"},
        {Tstatfs, "statfs"}, {Tattach, "attach"}, {Txattrwalk, "xattrwalk"}, {Tlock, "lock"}, {Tgetlock, "getlock"},
    };
    printf("9p:");
    for (const auto &n : names)
        if (uint32_t count = requestCounts[n.type / 2 % 128]) printf(" %s %u", n.name, (unsigned)count);
    printf("; %llu bytes read, %llu written\n", (unsigned long long)bytesRead, (unsigned long long)bytesWritten);
}

static void handle(In &in, Out &o, uint8_t type, uint16_t tag)
{
    requestCounts[type / 2 % 128]++;
    CardJob done = finishCardWork();
    auto fidOf = [&](uint32_t id) -> Fid * {
        auto it = fids.find(id);
        return it == fids.end() ? nullptr : &it->second;
    };
    auto fail = [&](uint32_t e) { error(o, tag, e); };

    switch (type) {
    case Tversion: {
        uint32_t want = in.u32();
        std::string version = in.str();
        resetSession();
        msize = std::min(want, MAX_MSIZE);
        begin(o, type + 1, tag);
        o.u32(msize);
        o.str(version == "9P2000.L" ? "9P2000.L" : "unknown");
        return;
    }
    case Tattach: {
        uint32_t id = in.u32(), afid = in.u32();
        std::string uname = in.str(), aname = in.str();
        uint32_t uid = in.u32();
        (void)afid;
        if (!in.ok) return fail(L_EPROTO);
        // FAT keeps no owners, so the card's files are shown as the attaching user's. Linux
        // names that user in n_uname for each user's own attach (access=user), with no
        // group; with one attach for a single user (access=UID), it sends no uid, and the
        // mount's uname option carries the user's uid and group as "UID:GID".
        uint32_t gid = NOFID;
        if (uid == NOFID) {
            char *end;
            unsigned long named = strtoul(uname.c_str(), &end, 10);
            bool number = !uname.empty() && end != uname.c_str() && named < NOFID;
            uid = 0;
            if (number && *end == ':') {
                char *groupEnd;
                unsigned long group = strtoul(end + 1, &groupEnd, 10);
                if (groupEnd != end + 1 && !*groupEnd && group < NOFID) uid = named, gid = group;
            }
            else if (number && !*end) uid = named;
        }
        Fid f;
        f.path = ROOT;
        f.isDir = true;
        f.owner = uid;
        f.group = gid;
        fids[id] = f;
        struct stat st;
        describe(ROOT, st);
        readAname(aname);
        isAttached = true;
        Device::wake();   // the attach answers the USB question, and sets the clock
        ESP_LOGI(TAG, "attached as %s (%u)", uname.c_str(), (unsigned)uid);
        begin(o, type + 1, tag);
        o.qid(qidOf(ROOT, st));
        return;
    }
    case Twalk: {
        uint32_t id = in.u32(), newid = in.u32();
        uint16_t n = in.u16();
        Fid *f = fidOf(id);
        if (!f) return fail(L_EBADF);
        if (newid != id && fids.count(newid)) return fail(L_EBADF);
        std::string path = f->path;
        std::vector<Qid> qids;
        bool isDir = f->isDir;
        for (uint16_t i = 0; i < n; i++) {
            std::string name = in.str();
            if (!in.ok) return fail(L_EPROTO);
            std::string next;
            if (name == "..") next = path == ROOT ? path : path.substr(0, path.rfind('/'));
            else if (!visible(path, name.c_str())) break;
            else next = path + "/" + name;
            struct stat st;
            if (!describe(next, st)) break;
            path = next;
            isDir = S_ISDIR(st.st_mode);
            qids.push_back(qidOf(path, st));
        }
        if (n && qids.empty()) return fail(L_ENOENT);
        if (qids.size() == n) {
            Fid nf;
            nf.path = path;
            nf.isDir = isDir;
            nf.owner = f->owner;
            nf.group = f->group;
            if (newid == id) release(*f);
            fids[newid] = nf;
        }
        begin(o, type + 1, tag);
        o.u16(qids.size());
        for (auto &q : qids) o.qid(q);
        return;
    }
    case Tgetattr: {
        Fid *f = fidOf(in.u32());
        if (!f) return fail(L_EBADF);
        struct stat st;
        if (!describe(f->path, st)) return fail(linuxErrno(errno));
        bool dir = S_ISDIR(st.st_mode);
        begin(o, type + 1, tag);
        o.u64(0x7ff);                               // the basic fields
        o.qid(qidOf(f->path, st));
        o.u32(dir ? 0040000 | presented.dirMode : 0100000 | presented.fileMode);
        o.u32(presented.owner != NOFID ? presented.owner : f->owner);
        o.u32(presented.group != NOFID ? presented.group : f->group);
        o.u64(dir ? 2 : 1);                         // nlink
        o.u64(0);                                   // rdev
        o.u64(st.st_size);
        o.u64(4096);                                // blksize
        o.u64((st.st_size + 511) / 512);            // blocks
        for (int t = 0; t < 3; t++) { o.u64(st.st_mtime); o.u64(0); } // atime, mtime, ctime
        o.u64(0); o.u64(0);                         // btime
        o.u64(0);                                   // gen
        o.u64(0);                                   // data_version
        return;
    }
    case Tsetattr: {
        Fid *f = fidOf(in.u32());
        uint32_t valid = in.u32();
        in.u32(); in.u32(); in.u32();               // mode, uid, gid: FAT keeps none of them
        uint64_t size = in.u64();
        uint64_t atime = in.u64(); in.u64();
        uint64_t mtime = in.u64(); in.u64();
        if (!f) return fail(L_EBADF);
        if (!in.ok) return fail(L_EPROTO);
        // Truncating the open book moves it aside, as writing over it does; its times alone
        // stay as they are.
        bool moved = false;
        if (isProtected(f->path)) {
            if (!(valid & 0x8) && (valid & 0x20)) return fail(L_EBUSY);
            if ((valid & 0x8) && !(moved = moveAside(f->path))) return fail(L_EBUSY);
        }
        if (moved) close(open(f->path.c_str(), O_WRONLY | O_CREAT, 0644));   // the name's new file
        if (valid & 0x8) {
            int fd = openFd(f->path);
            if ((fd >= 0 ? ftruncate(fd, size) : truncate(f->path.c_str(), size)) != 0)
                return fail(linuxErrno(errno));
            f->wrote = true;
        }
        if (valid & 0x20) {
            struct utimbuf times;
            time_t now = time(nullptr);
            times.actime = (valid & 0x80) ? atime : now;
            times.modtime = (valid & 0x100) ? mtime : now;
            utime(f->path.c_str(), &times);
        }
        begin(o, type + 1, tag);
        return;
    }
    case Tlopen: {
        Fid *f = fidOf(in.u32());
        uint32_t flags = in.u32();
        if (!f) return fail(L_EBADF);
        if (f->fd >= 0 || f->dir) return fail(L_EINVAL);
        struct stat st;
        if (!describe(f->path, st)) return fail(linuxErrno(errno));
        if (f->isDir) {
            if (!(f->dir = opendir(f->path.c_str()))) return fail(linuxErrno(errno));
            f->dirOffset = 0;
            f->hasPending = false;
        } else {
            bool moved = false;
            if (writes(flags) && isProtected(f->path) && !(moved = moveAside(f->path))) return fail(L_EBUSY);
            if (openFiles() >= MAX_OPEN_FILES) return fail(L_EMFILE);
            f->fd = open(f->path.c_str(), (localFlags(flags) & ~(O_CREAT | O_EXCL)) | (moved ? O_CREAT : 0), 0644);
            if (f->fd < 0) return fail(linuxErrno(errno));
            if (flags & 01000) f->wrote = true;
        }
        begin(o, type + 1, tag);
        o.qid(qidOf(f->path, st));
        o.u32(msize - 24);
        return;
    }
    case Tlcreate: {
        Fid *f = fidOf(in.u32());
        std::string name = in.str();
        uint32_t flags = in.u32();
        in.u32(); in.u32();                         // mode, gid
        if (!f) return fail(L_EBADF);
        if (!in.ok) return fail(L_EPROTO);
        if (!f->isDir || f->fd >= 0 || f->dir) return fail(L_EINVAL);
        if (!visible(f->path, name.c_str())) return fail(L_EACCES);
        std::string path = f->path + "/" + name;
        if (isProtected(path) && !moveAside(path)) return fail(L_EBUSY);
        if (openFiles() >= MAX_OPEN_FILES) return fail(L_EMFILE);
        int fd = open(path.c_str(), localFlags(flags) | O_CREAT, 0644);
        if (fd < 0) return fail(linuxErrno(errno));
        struct stat st;
        fstat(fd, &st);
        st.st_mode = S_IFREG | 0644;
        f->path = path;
        f->isDir = false;
        f->fd = fd;
        f->wrote = true;
        begin(o, type + 1, tag);
        o.qid(qidOf(path, st));
        o.u32(msize - 24);
        return;
    }
    case Tread: {
        uint32_t id = in.u32();
        Fid *f = fidOf(id);
        uint64_t offset = in.u64();
        uint32_t count = in.u32();
        if (!f || f->fd < 0) return fail(L_EBADF);
        count = std::min(count, msize - 11);
        begin(o, type + 1, tag);
        size_t at = o.pos;
        o.u32(0);
        ssize_t n;
        if (!done.write && done.fid == id && done.fd == f->fd && done.offset == offset &&
            done.count == count && done.result >= 0) {
            n = done.result;                        // read ahead while the last reply went out
            memcpy(o.buf + o.pos, jobBuf, n);
        } else {
            if (lseek(f->fd, offset, SEEK_SET) < 0) return fail(linuxErrno(errno));
            n = read(f->fd, o.buf + o.pos, count);
            if (n < 0) return fail(linuxErrno(errno));
        }
        o.pos += n;
        bytesRead += n;
        uint8_t *c = o.buf + at;
        c[0] = n; c[1] = n >> 8; c[2] = n >> 16; c[3] = n >> 24;
        if (n == (ssize_t)count && count) startCardWork(false, id, f->fd, offset + n, count);
        return;
    }
    case Twrite: {
        uint32_t id = in.u32();
        Fid *f = fidOf(id);
        uint64_t offset = in.u64();
        uint32_t count = in.u32();
        const uint8_t *data = in.bytes(count);
        if (!f || f->fd < 0) return fail(L_EBADF);
        if (!data) return fail(L_EPROTO);
        if (uint32_t e = f->lateError) {
            f->lateError = 0;
            return fail(e);
        }
        bytesWritten += count;
        writtenAt = esp_timer_get_time();
        if (count && roomToDefer(count)) {
            memcpy(jobBuf, data, count);
            startCardWork(true, id, f->fd, offset, count);
            f->wrote = true;
            begin(o, type + 1, tag);
            o.u32(count);
            return;
        }
        if (lseek(f->fd, offset, SEEK_SET) < 0) return fail(linuxErrno(errno));
        ssize_t n = write(f->fd, data, count);
        if (n < 0) return fail(linuxErrno(errno));
        f->wrote = true;
        begin(o, type + 1, tag);
        o.u32(n);
        return;
    }
    case Treaddir: {
        Fid *f = fidOf(in.u32());
        uint64_t offset = in.u64();
        uint32_t count = in.u32();
        if (!f || !f->dir) return fail(L_EBADF);
        count = std::min(count, msize - 11);
        if (offset != f->dirOffset) {
            // Start again and skip to the entry asked for
            rewinddir(f->dir);
            f->dirOffset = 0;
            f->hasPending = false;
            while (f->dirOffset < offset) {
                struct dirent *e = readdir(f->dir);
                if (!e) break;
                if (visible(f->path, e->d_name)) f->dirOffset++;
            }
        }
        begin(o, type + 1, tag);
        size_t at = o.pos;
        o.u32(0);
        size_t start = o.pos;
        while (true) {
            std::string name;
            uint8_t dtype;
            if (f->hasPending) {
                name = f->pendingName;
                dtype = f->pendingType;
            } else {
                struct dirent *e = readdir(f->dir);
                if (!e) break;
                if (!visible(f->path, e->d_name)) continue;
                name = e->d_name;
                dtype = e->d_type == DT_DIR ? 4 : 8;
            }
            size_t need = 13 + 8 + 1 + 2 + name.size();
            if (o.pos - start + need > count) {
                f->pendingName = name;
                f->pendingType = dtype;
                f->hasPending = true;
                break;
            }
            f->hasPending = false;
            std::string path = f->path + "/" + name;
            o.qid({(uint8_t)(dtype == 4 ? 0x80 : 0), 0, pathHash(path)});
            o.u64(++f->dirOffset);
            o.u8(dtype);
            o.str(name);
        }
        uint32_t n = o.pos - start;
        uint8_t *c = o.buf + at;
        c[0] = n; c[1] = n >> 8; c[2] = n >> 16; c[3] = n >> 24;
        return;
    }
    case Tclunk:
    case Tremove: {
        uint32_t id = in.u32();
        Fid *f = fidOf(id);
        if (!f) return fail(L_EBADF);
        std::string path = f->path;
        bool isDir = f->isDir;
        uint32_t late = f->lateError;
        release(*f);
        fids.erase(id);
        if (late) return fail(late);
        if (type == Tremove) {
            if (path == ROOT) return fail(L_EACCES);
            if (isProtected(path) || openFd(path) >= 0) return fail(L_EBUSY);
            if ((isDir ? rmdir(path.c_str()) : unlink(path.c_str())) != 0) return fail(linuxErrno(errno));
            noteChange(path, true, false);
        }
        begin(o, type + 1, tag);
        return;
    }
    case Tstatfs: {
        if (!fidOf(in.u32())) return fail(L_EBADF);
        uint64_t total = 0, free = 0;
        esp_vfs_fat_info(CardFs::UNDER, &total, &free);
        begin(o, type + 1, tag);
        o.u32(0x01021997);                          // V9FS_MAGIC
        o.u32(4096);
        o.u64(total / 4096);
        o.u64(free / 4096);
        o.u64(free / 4096);
        o.u64(0); o.u64(0); o.u64(0);               // files, ffree, fsid
        o.u32(255);
        return;
    }
    case Tfsync: {
        Fid *f = fidOf(in.u32());
        if (!f) return fail(L_EBADF);
        if (f->fd >= 0 && fsync(f->fd) != 0) return fail(linuxErrno(errno));
        if (uint32_t e = f->lateError) {
            f->lateError = 0;
            return fail(e);
        }
        begin(o, type + 1, tag);
        return;
    }
    case Tmkdir: {
        Fid *f = fidOf(in.u32());
        std::string name = in.str();
        if (!f) return fail(L_EBADF);
        if (!f->isDir) return fail(L_ENOTDIR);
        if (!visible(f->path, name.c_str())) return fail(L_EACCES);
        std::string path = f->path + "/" + name;
        if (mkdir(path.c_str(), 0755) != 0) return fail(linuxErrno(errno));
        struct stat st;
        describe(path, st);
        begin(o, type + 1, tag);
        o.qid(qidOf(path, st));
        return;
    }
    case Trename:
    case Trenameat: {
        std::string from, to;
        if (type == Trename) {
            Fid *f = fidOf(in.u32()), *d = fidOf(in.u32());
            std::string name = in.str();
            if (!f || !d) return fail(L_EBADF);
            if (!visible(d->path, name.c_str())) return fail(L_EACCES);
            from = f->path;
            to = d->path + "/" + name;
        } else {
            Fid *od = fidOf(in.u32());
            std::string oldname = in.str();
            Fid *nd = fidOf(in.u32());
            std::string newname = in.str();
            if (!od || !nd) return fail(L_EBADF);
            if (!visible(od->path, oldname.c_str()) || !visible(nd->path, newname.c_str())) return fail(L_EACCES);
            from = od->path + "/" + oldname;
            to = nd->path + "/" + newname;
        }
        if (!in.ok) return fail(L_EPROTO);
        if (isProtected(from) || openFd(from) >= 0 || openFd(to) >= 0) return fail(L_EBUSY);
        if (isProtected(to) && !moveAside(to)) return fail(L_EBUSY);
        struct stat st;
        if (!describe(from, st)) return fail(linuxErrno(errno));
        bool dir = S_ISDIR(st.st_mode);
        if (dir) noteChange(from, true, true);
        // FATFS will not rename over an existing file, as POSIX rename does
        struct stat existing;
        if (!dir && stat(to.c_str(), &existing) == 0 && !S_ISDIR(existing.st_mode)) {
            if (unlink(to.c_str()) != 0) return fail(linuxErrno(errno));
            noteChange(to, true, false);
        }
        if (rename(from.c_str(), to.c_str()) != 0) return fail(linuxErrno(errno));
        if (dir) noteChange(to, false, true);
        else { noteChange(from, true, false); noteChange(to, false, false); }
        if (type == Trename)
            for (auto &[id, f] : fids) if (f.path == from) f.path = to;
        begin(o, type + 1, tag);
        return;
    }
    case Tunlinkat: {
        Fid *d = fidOf(in.u32());
        std::string name = in.str();
        uint32_t flags = in.u32();
        if (!d) return fail(L_EBADF);
        if (!in.ok) return fail(L_EPROTO);
        if (!visible(d->path, name.c_str())) return fail(L_ENOENT);
        std::string path = d->path + "/" + name;
        if (isProtected(path) || openFd(path) >= 0) return fail(L_EBUSY);
        if (((flags & 0x200) ? rmdir(path.c_str()) : unlink(path.c_str())) != 0) return fail(linuxErrno(errno));
        noteChange(path, true, false);
        begin(o, type + 1, tag);
        return;
    }
    case Tlock: {
        begin(o, type + 1, tag);
        o.u8(0);                                    // granted: the card has one user at a time
        return;
    }
    case Tgetlock: {
        in.u32();
        in.u8();
        uint64_t start = in.u64(), length = in.u64();
        uint32_t proc = in.u32();
        std::string client = in.str();
        begin(o, type + 1, tag);
        o.u8(2);                                    // F_UNLCK: nothing holds it
        o.u64(start);
        o.u64(length);
        o.u32(proc);
        o.str(client);
        return;
    }
    case Tflush:
        begin(o, type + 1, tag);
        return;
    default:
        return fail(L_EOPNOTSUPP);
    }
}

static void serve(void *)
{
    uint32_t gen = generation;
    for (;;) {
        if (gen != generation) {
            // The bus was reset or the host configured the device again: a new session
            gen = generation;
            inHave = 0;
            resetSession();
        }
        if (!epOut) {
            // Until a computer configures the port: the driver's open (and a bus reset) gives
            // this. It looked every 100 ms, which woke the chip from light sleep ten times a
            // second on battery, with no computer to look for.
            xSemaphoreTake(received, portMAX_DELAY);
            continue;
        }
        uint32_t size = readMessage(gen);
        if (!size) continue;
        if (size == UINT32_MAX) {
            // Not a 9P message: drop what has arrived and wait for the host to start again
            ESP_LOGW(TAG, "bad message size; resynchronizing");
            inHave = 0;
            resetSession();
            continue;
        }
        lastRequestTime = esp_timer_get_time();
        In in{inBuf + 7, inBuf + size};
        uint8_t type = inBuf[4];
        uint16_t tag = inBuf[5] | inBuf[6] << 8;
        Out out{outBuf, 0, MAX_MSIZE};
        handle(in, out, type, tag);
        if (holdsFiles != !fids.empty()) {
            holdsFiles = !fids.empty();
            Device::wake();   // the status line's USB mark changes
        }
        consumeMessage(size);
        if (!out.ok) error(out, tag, L_EIO);
        uint32_t n = out.pos;
        outBuf[0] = n; outBuf[1] = n >> 8; outBuf[2] = n >> 16; outBuf[3] = n >> 24;
        send(outBuf, n, gen);
    }
}

void Ninep::start()
{
    received = xSemaphoreCreateBinary();
    sentSem = xSemaphoreCreateBinary();
    inBuf = (uint8_t *)heap_caps_malloc(MAX_MSIZE + PACKET, MALLOC_CAP_SPIRAM);
    outBuf = (uint8_t *)heap_caps_malloc(MAX_MSIZE, MALLOC_CAP_SPIRAM);
    rxBounce = (uint8_t *)heap_caps_aligned_alloc(4, CHUNK, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    txBounce = (uint8_t *)heap_caps_aligned_alloc(4, CHUNK, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!received || !sentSem || !inBuf || !outBuf || !rxBounce || !txBounce) {
        ESP_LOGE(TAG, "no memory for the 9P server");
        return;
    }
    jobStart = xSemaphoreCreateBinary();
    jobDone = xSemaphoreCreateBinary();
    jobBuf = (uint8_t *)heap_caps_malloc(MAX_MSIZE, MALLOC_CAP_SPIRAM);
    if (!jobStart || !jobDone || !jobBuf) {
        ESP_LOGE(TAG, "no memory for the 9P server");
        return;
    }
    // Stacks are internal RAM: these used at most 1.6 KB and 2.8 KB walking and reading the card.
    xTaskCreatePinnedToCore(cardWorker, "9p-card", 3072, nullptr, 4, nullptr, 1);
    xTaskCreatePinnedToCore(serve, "9p", 4608, nullptr, 4, nullptr, 0);
    ESP_LOGI(TAG, "serving the card on the second USB serial port");
}

bool Ninep::attached() { return isAttached; }

static portMUX_TYPE clockLock = portMUX_INITIALIZER_UNLOCKED;
static bool clockOffered = false;
static time_t offeredTime = 0;
static std::string offeredZone;

bool Ninep::takeClock(time_t &seconds, std::string &zone)
{
    portENTER_CRITICAL(&clockLock);
    bool offered = clockOffered;
    clockOffered = false;
    portEXIT_CRITICAL(&clockLock);
    if (!offered) return false;
    // The 9P task writes these only before it sets clockOffered again, for the next attach.
    seconds = offeredTime;
    zone = offeredZone;
    return true;
}

static int hexDigit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

// The aname's key=value pairs, separated by ";", each value percent-encoded (so a time zone
// rule's commas survive the comma-separated mount options): time and tz set the clock; uid,
// gid (decimal), dmode, and fmode (octal) give every file its owner and modes (Presented).
// Unknown keys are ignored.
static void readAname(const std::string &aname)
{
    time_t seconds = 0;
    std::string zone;
    size_t at = 0;
    while (at < aname.size()) {
        size_t end = aname.find(';', at);
        if (end == std::string::npos) end = aname.size();
        std::string pair = aname.substr(at, end - at), key, value;
        at = end + 1;
        size_t equals = pair.find('=');
        if (equals == std::string::npos) continue;
        key = pair.substr(0, equals);
        for (size_t i = equals + 1; i < pair.size(); i++) {
            int high, low;
            if (pair[i] == '%' && i + 2 < pair.size() + 0 && (high = hexDigit(pair[i + 1])) >= 0 && (low = hexDigit(pair[i + 2])) >= 0) {
                value += (char)(high * 16 + low);
                i += 2;
            }
            else value += pair[i];
        }
        if (key == "time") seconds = (time_t)strtoll(value.c_str(), nullptr, 10);
        else if (key == "tz") zone = value;
        else if (key == "uid" || key == "gid" || key == "dmode" || key == "fmode") {
            char *end;
            unsigned long number = strtoul(value.c_str(), &end, key == "uid" || key == "gid" ? 10 : 8);
            if (value.empty() || *end) continue;
            if (key == "uid" && number < NOFID) presented.owner = number;
            else if (key == "gid" && number < NOFID) presented.group = number;
            else if (key == "dmode" && number <= 0777) presented.dirMode = number;
            else if (key == "fmode" && number <= 0777) presented.fileMode = number;
        }
    }
    // A time before 2026 is no computer's clock.
    if (seconds < 1767225600) return;
    portENTER_CRITICAL(&clockLock);
    bool pending = clockOffered;
    portEXIT_CRITICAL(&clockLock);
    if (pending) return;   // the last not yet taken; this one is moments later
    offeredTime = seconds;
    offeredZone = zone;
    portENTER_CRITICAL(&clockLock);
    clockOffered = true;
    portEXIT_CRITICAL(&clockLock);
}
bool Ninep::inUse() { return holdsFiles; }

int64_t Ninep::lastRequest() { return lastRequestTime; }

std::vector<Ninep::Change> Ninep::takeChanges()
{
    std::lock_guard<std::mutex> guard(lock);
    std::vector<Change> taken;
    taken.swap(changes);
    return taken;
}

int64_t Ninep::lastWrite()
{
    return writtenAt;
}

bool Ninep::takeFontsChanged()
{
    std::lock_guard<std::mutex> guard(lock);
    bool changed = fontsChanged;
    fontsChanged = false;
    return changed;
}

void Ninep::protect(const std::string &path)
{
    std::lock_guard<std::mutex> guard(lock);
    protectedPath = path;
}

bool Ninep::visible(const std::string &dir, const char *name) { return ::visible(dir, name); }
void Ninep::noteChange(const std::string &path, bool removed, bool isDir) { ::noteChange(path, removed, isDir); }
bool Ninep::isProtected(const std::string &path) { return ::isProtected(path); }
bool Ninep::moveAside(const std::string &path) { return ::moveAside(path); }
