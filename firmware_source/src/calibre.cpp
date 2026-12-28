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

#include "allocation.h"
#include "translation.h"
#include "bookHandler.h"
#include "cardFs.h"
#include "calibre.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <atomic>
#include <mutex>
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "jsonReader.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "hash.h"
#include "wifi.h"

// The protocol is calibre's src/calibre/devices/smart_device_app/driver.py. calibre is the
// server: it answers a broadcast with its port, the device connects, and calibre sends
// requests, each a JSON array [opcode, {arguments}] prefixed by its length in decimal, and
// reads the device's replies in the same form. Most requests take exactly one reply; some
// take none, and some more than one, and calibre waits without a timeout, so a reply too
// many or too few stops the session.

static const char *TAG = "CALIBRE";
static const char *ROOT = "/sdcard";                             // calibre's paths, lpaths, are within it
static const char *FOLDER = "calibre/";                          // where calibre's books once went, as an lpath's start
static const char *RECORDS = "/sdcard/book_data/calibre.json";   // what calibre knows of them
static const int BROADCAST_PORTS[] = {54982, 48123, 39001, 44044, 59678};
// A message is parsed as it arrives, only what is kept taking memory: strings longer than
// this (covers, comments) are dropped, and a message of more values ends the session.
static const JsonReader::Limits MESSAGE_LIMITS = {16 * 1024, 20000, 32};
// The records file: a value for each of a few keys of each of calibre's books.
static const JsonReader::Limits RECORDS_LIMITS = {16 * 1024, 1000000, 32};
static const int64_t SILENCE_US = 60 * 1000000LL;   // calibre sends a keepalive every few seconds
static const size_t PACKET = 4096;                  // book data is read and written in pieces this size

namespace Op {
enum {
    OK = 0,
    SET_CALIBRE_DEVICE_INFO = 1,
    SET_CALIBRE_DEVICE_NAME = 2,
    GET_DEVICE_INFORMATION = 3,
    TOTAL_SPACE = 4,
    FREE_SPACE = 5,
    GET_BOOK_COUNT = 6,
    SEND_BOOKLISTS = 7,
    SEND_BOOK = 8,
    GET_INITIALIZATION_INFO = 9,
    NOOP = 12,
    DELETE_BOOK = 13,
    GET_BOOK_FILE_SEGMENT = 14,
    SEND_BOOK_METADATA = 16,
    DISPLAY_MESSAGE = 17,
    CALIBRE_BUSY = 18,
    SET_LIBRARY_INFO = 19,
    ERROR = 20,
};
}

static std::mutex lock; // guards the members below, shared with the main loop
static std::string statusText;
static bool statusNew = false;
static std::vector<Calibre::Change> changes;
static std::string protectedPath;
static std::vector<Calibre::CardBook> cardBooks; // the device's library (publishCard)
static std::atomic<bool> active{false}, linked{false}, stopping{false};
static std::atomic<int64_t> activityTime{0};
static std::atomic<int> sessionSocket{-1};

static void setStatus(const std::string &text)
{
    std::lock_guard<std::mutex> guard(lock);
    statusText = text;
    statusNew = true;
    ESP_LOGI(TAG, "%s", text.c_str());
}

static void recordChange(const std::string &path, bool removed)
{
    std::lock_guard<std::mutex> guard(lock);
    changes.push_back({path, removed});
}

static bool isProtected(const std::string &path)
{
    std::lock_guard<std::mutex> guard(lock);
    return !protectedPath.empty() && strcasecmp(path.c_str(), protectedPath.c_str()) == 0;
}

// What the device keeps of calibre's books, and calibre's record of the device.
struct Records {
    cJSON *deviceInfo = nullptr; // as calibre last sent it (SET_CALIBRE_DEVICE_INFO)
    cJSON *books = nullptr;      // each of calibre's books' metadata, as far as kept (keep)
    // Every book as last listed to calibre, by its priKey (listBooks): calibre's by their
    // lpaths, described from the records when asked for, and the rest of the library's.
    struct Listed {
        std::string lpath;
        int card = -1;      // its index in listedCard, or -1 for one of calibre's
        off_t size = 0;     // a card book's file, as it was when listed
        time_t modified = 0;
    };
    std::vector<Listed> listing;
    std::vector<Calibre::CardBook> listedCard;

    Records()
    {
        // Read a value at a time rather than whole, as the file grows with calibre's library.
        cJSON *root = nullptr;
        if (FILE *f = fopen(RECORDS, "r")) {
            auto closeFile = Memory::onUnwind([&] { if (f) fclose(f); });
            JsonFileSource source(f);
            JsonReader reader(source, RECORDS_LIMITS);
            root = reader.parse();
            if (!root) ESP_LOGE(TAG, "%s: %s", RECORDS, reader.error());
            Memory::released(f, fclose);
        }
        bool withinCard = false;
        if (cJSON_IsObject(root)) {
            deviceInfo = cJSON_DetachItemFromObject(root, "device_info");
            books = cJSON_DetachItemFromObject(root, "books");
            withinCard = cJSON_IsTrue(cJSON_GetObjectItem(root, "lpathsWithinCard"));
        }
        cJSON_Delete(root);
        // Paths were once within /sdcard/calibre; now they are within the card.
        cJSON *book;
        if (!withinCard) cJSON_ArrayForEach(book, books) {
            const char *lpath = cJSON_GetStringValue(cJSON_GetObjectItem(book, "lpath"));
            if (lpath) cJSON_ReplaceItemInObject(book, "lpath", cJSON_CreateString((std::string(FOLDER) + lpath).c_str()));
        }
        if (!cJSON_IsObject(deviceInfo)) {
            cJSON_Delete(deviceInfo);
            deviceInfo = cJSON_CreateObject();
        }
        if (!cJSON_IsArray(books)) {
            cJSON_Delete(books);
            books = cJSON_CreateArray();
        }
    }
    ~Records()
    {
        cJSON_Delete(deviceInfo);
        cJSON_Delete(books);
    }

    // Written to a temporary file, then renamed, so a power cut leaves the old records or the new;
    // a book at a time, so that the text of all of them is never held at once.
    void save()
    {
        std::string temp = std::string(RECORDS) + ".tmp";
        FILE *f = fopen(temp.c_str(), "w");
        auto closeFile = Memory::onUnwind([&] { if (f) fclose(f); });
        auto put = [&](const cJSON *item) {
            char *text = cJSON_PrintUnformatted(item);
            bool written = text && fputs(text, f) >= 0;
            cJSON_free(text);
            return written;
        };
        bool ok = f && fputs("{\"device_info\":", f) >= 0 && put(deviceInfo) && fputs(",\"books\":[", f) >= 0;
        const cJSON *book;
        bool first = true;
        cJSON_ArrayForEach(book, books) {
            ok = ok && (first || fputc(',', f) != EOF) && put(book);
            first = false;
        }
        ok = ok && fputs("],\"lpathsWithinCard\":true}", f) >= 0;
        if (f) ok = Memory::released(f, fclose) == 0 && ok;
        f = nullptr;
        unlink(RECORDS);
        if (!ok || rename(temp.c_str(), RECORDS) != 0) {
            ESP_LOGE(TAG, "Could not write %s", RECORDS);
            unlink(temp.c_str());
        }
    }

    cJSON *find(const char *lpath, int *index = nullptr)
    {
        int i = 0;
        cJSON *book;
        cJSON_ArrayForEach(book, books) {
            const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(book, "lpath"));
            if (path && strcasecmp(path, lpath) == 0) {
                if (index) *index = i;
                return book;
            }
            i++;
        }
        return nullptr;
    }

    void remove(const char *lpath)
    {
        int index;
        if (find(lpath, &index)) cJSON_DeleteItemFromArray(books, index);
    }

    // Keep what calibre needs to recognize a book and to list it: its uuid, lpath, and
    // last_modified exactly as sent, and its title, authors, and so on. Covers are not kept.
    void keep(const cJSON *metadata, const char *lpath)
    {
        static const char *const KEYS[] = {"uuid", "last_modified", "size", "title", "authors", "author_sort",
                                           "tags", "series", "series_index"};
        cJSON *book = cJSON_CreateObject();
        for (const char *key : KEYS) {
            const cJSON *value = cJSON_GetObjectItem(metadata, key);
            cJSON_AddItemToObject(book, key, value ? cJSON_Duplicate(value, true) : cJSON_CreateNull());
        }
        cJSON_AddStringToObject(book, "lpath", lpath);
        int index;
        if (find(lpath, &index)) cJSON_ReplaceItemInArray(books, index, book);
        else cJSON_AddItemToArray(books, book);
    }

    // Records whose files are gone, deleted on the card or by the web page, are dropped.
    void dropMissing()
    {
        for (int i = cJSON_GetArraySize(books) - 1; i >= 0; i--) {
            const char *lpath = cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(books, i), "lpath"));
            struct stat st;
            if (!lpath || stat((std::string(ROOT) + "/" + lpath).c_str(), &st) != 0) cJSON_DeleteItemFromArray(books, i);
        }
    }
};

// A connection to calibre: framed JSON messages, and raw book data, over one socket.
class Session {
public:
    explicit Session(int socket) : sock(socket) {}

    // The next message, or false when the connection ended, was stopped, or fell silent, or
    // the message was malformed. It is parsed as it arrives (JsonReader), never held whole.
    bool receive(int &opcode, cJSON *&arguments)
    {
        arguments = nullptr;
        // Its length in decimal, counting from the '[' that follows.
        uint64_t length = 0;
        int c, digits = 0;
        while ((c = nextByte()) >= '0' && c <= '9' && digits < 18) {
            length = length * 10 + (c - '0');
            digits++;
        }
        if (c != '[' || digits == 0 || length == 0) {
            if (c >= 0) ESP_LOGE(TAG, "Bad message length");
            return false;
        }
        Frame frame(*this, length - 1);
        JsonReader reader(frame, MESSAGE_LIMITS);
        cJSON *message = reader.parse();
        auto deleteMessage = Memory::onUnwind([&] { cJSON_Delete(message); });
        if (reader.dropped()) ESP_LOGI(TAG, "%u long strings of a message left out", (unsigned)reader.dropped());
        // The rest of the frame, unread after the message, is passed over.
        while (frame.next() >= 0) {}
        cJSON *code = cJSON_GetArrayItem(message, 0);
        if (!frame.complete() || !cJSON_IsArray(message) || !cJSON_IsNumber(code)) {
            if (frame.complete()) ESP_LOGE(TAG, "Bad message: %s", reader.error() ? reader.error() : "not [opcode, {...}]");
            cJSON_Delete(message);
            message = nullptr;
            return false;
        }
        opcode = code->valueint;
        arguments = cJSON_DetachItemFromArray(message, 1);
        cJSON_Delete(message);
        message = nullptr;
        if (!cJSON_IsObject(arguments)) {
            cJSON_Delete(arguments);
            arguments = cJSON_CreateObject();
        }
        return true;
    }

    // Exactly length bytes of book data, given to sink a piece at a time.
    template <typename Sink> bool receiveRaw(uint64_t length, Sink sink)
    {
        while (length > 0) {
            if (start == buffer.size() && !fill()) return false;
            size_t piece = (size_t)std::min<uint64_t>(length, buffer.size() - start);
            if (!sink(buffer.data() + start, piece)) return false;
            start += piece;
            length -= piece;
        }
        return true;
    }

    bool send(int opcode, cJSON *arguments)
    {
        cJSON *message = cJSON_CreateArray();
        cJSON_AddItemToArray(message, cJSON_CreateNumber(opcode));
        cJSON_AddItemToArray(message, arguments ? arguments : cJSON_CreateObject());
        char *text = cJSON_PrintUnformatted(message);
        cJSON_Delete(message);
        if (!text) return false;
        std::string framed = std::to_string(strlen(text)) + text;
        cJSON_free(text);
        return sendRaw(framed.data(), framed.size());
    }

    bool sendRaw(const char *data, size_t length)
    {
        while (length > 0) {
            int sent = ::send(sock, data, length, 0);
            if (sent <= 0) {
                if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && !stopping) continue;
                return false;
            }
            data += sent;
            length -= sent;
        }
        return true;
    }

private:
    int sock;
    std::string buffer;  // what has arrived and is not yet read, from start
    size_t start = 0;

    // A message's bytes after its '[', ending with its length.
    class Frame : public JsonReader::Source {
    public:
        Frame(Session &session, uint64_t left) : session(session), left(left) {}
        int next() override
        {
            if (first) {
                first = false;
                return '[';
            }
            if (left == 0) return -1;
            int c = session.nextByte();
            if (c < 0) {
                ended = true;
                return -1;
            }
            left--;
            return c;
        }
        // Whether every byte of the frame arrived.
        bool complete() const { return left == 0 && !ended; }
    private:
        Session &session;
        uint64_t left;
        bool first = true, ended = false;
    };

    int nextByte()
    {
        if (start == buffer.size() && !fill()) return -1;
        return (unsigned char)buffer[start++];
    }

    // Read what has arrived, waiting a second at a time so stop() is noticed.
    bool fill()
    {
        int64_t since = esp_timer_get_time();
        char piece[PACKET];
        while (!stopping) {
            int got = recv(sock, piece, sizeof piece, 0);
            if (got > 0) {
                // What was read is dropped first, so the buffer holds a packet or two.
                buffer.erase(0, start);
                start = 0;
                buffer.append(piece, got);
                return true;
            }
            if (got == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) return false;
            if (esp_timer_get_time() - since > SILENCE_US) {
                ESP_LOGW(TAG, "calibre fell silent");
                return false;
            }
        }
        return false;
    }
};

// Find calibre: a datagram to each of its broadcast ports, of which it listens on the first
// free one, answered with "calibre wireless device client (on HOST);CONTENT_PORT,PORT" from
// calibre's address. Three rounds, three seconds each.
static bool discover(sockaddr_in &calibre, std::string &host)
{
    int udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (udp < 0) return false;
    int on = 1;
    setsockopt(udp, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
    timeval wait = {0, 250000};
    setsockopt(udp, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
    bool found = false;
    for (int round = 0; round < 3 && !found && !stopping; round++) {
        for (int port : BROADCAST_PORTS) {
            sockaddr_in to = {};
            to.sin_family = AF_INET;
            to.sin_port = htons(port);
            to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
            sendto(udp, "hello", 5, 0, (sockaddr *)&to, sizeof to);
        }
        int64_t until = esp_timer_get_time() + 3000000;
        while (!found && !stopping && esp_timer_get_time() < until) {
            char reply[200];
            sockaddr_in from = {};
            socklen_t fromLength = sizeof from;
            int got = recvfrom(udp, reply, sizeof reply - 1, 0, (sockaddr *)&from, &fromLength);
            if (got <= 0) continue;
            reply[got] = 0;
            static const char PREFIX[] = "calibre wireless device client (on ";
            const char *paren = strrchr(reply, ')'), *comma = strrchr(reply, ',');
            if (strncmp(reply, PREFIX, sizeof PREFIX - 1) != 0 || !paren || !comma || comma < paren) continue;
            int port = atoi(comma + 1);
            if (port <= 0 || port > 65535) continue;
            host.assign(reply + sizeof PREFIX - 1, paren - (reply + sizeof PREFIX - 1));
            calibre = from;
            calibre.sin_port = htons(port);
            found = true;
        }
    }
    close(udp);
    return found;
}

static std::string sha1Hex(const std::string &text)
{
    unsigned char digest[20];
    Hash::sha1(text.data(), text.size(), digest);
    std::string out;
    for (unsigned char byte : digest) {
        char digits[3];
        snprintf(digits, sizeof digits, "%02x", byte);
        out += digits;
    }
    return out;
}

// A path calibre gives for a book, within the card: relative, without a backslash or a
// drive, of a kind the device reads, and outside what is not books. The firmware's data
// (book_data, which holds Wi-Fi passwords and catalog logins), the fonts and hyphenation
// patterns (whose license files are plain text), hidden files and folders (beginning with
// "."), and Windows' System Volume Information are never listed, fetched, or deleted, as
// the library leaves them out too.
static bool validPath(const char *lpath)
{
    if (!lpath || !*lpath || lpath[0] == '/' || strchr(lpath, '\\') || strchr(lpath, ':')) return false;
    bool first = true;
    for (const char *part = lpath; part;) {
        const char *slash = strchr(part, '/');
        std::string name(part, slash ? (size_t)(slash - part) : strlen(part));
        if (name.empty() || name[0] == '.' || strcasecmp(name.c_str(), "System Volume Information") == 0 ||
            (first && (strcasecmp(name.c_str(), "book_data") == 0 || strcasecmp(name.c_str(), "fonts") == 0 ||
                       strcasecmp(name.c_str(), "hyphenation") == 0)))
            return false;
        first = false;
        part = slash ? slash + 1 : nullptr;
    }
    const char *dot = strrchr(lpath, '.');
    return dot && (strcasecmp(dot, ".epub") == 0 || strcasecmp(dot, ".cbz") == 0 || strcasecmp(dot, ".txt") == 0);
}

static bool makeFolders(const std::string &path)
{
    for (size_t slash = strlen(ROOT) + 1; (slash = path.find('/', slash)) != std::string::npos; slash++)
        if (mkdir(path.substr(0, slash).c_str(), 0777) != 0 && errno != EEXIST) return false;
    return true;
}

static uint64_t freeSpace()
{
    uint64_t total = 0, free = 0;
    esp_vfs_fat_info(CardFs::UNDER, &total, &free);
    return free;
}

static uint64_t totalSpace()
{
    uint64_t total = 0, free = 0;
    esp_vfs_fat_info(CardFs::UNDER, &total, &free);
    return total;
}

static double number(const cJSON *object, const char *key)
{
    const cJSON *item = cJSON_GetObjectItem(object, key);
    return cJSON_IsNumber(item) ? item->valuedouble : 0;
}

// calibre has sent a book: reply, then take its data into a temporary file, renamed when
// complete. A book that cannot be taken is refused before its data is sent.
static bool receiveBook(Session &session, Records &records, cJSON *arguments)
{
    // calibre's books go where its save template puts them, from the card's top, as calibre
    // puts them on the card connected over USB ("Connect to folder"), so a book lands in the
    // same place either way. calibre is told the path (the reply's lpath, which it records),
    // and gives it from then on. (Books sent before went in a calibre folder, and keep their
    // paths there.)
    const char *given = cJSON_GetStringValue(cJSON_GetObjectItem(arguments, "lpath"));
    std::string within = given ? given : "";
    const char *lpath = within.c_str();
    cJSON *metadata = cJSON_GetObjectItem(arguments, "metadata");
    uint64_t length = (uint64_t)number(arguments, "length");
    std::string path = std::string(ROOT) + "/" + within;
    std::string refusal;
    if (!given || !validPath(lpath) || !cJSON_IsObject(metadata)) refusal = "The Diptyx reads EPUB, CBZ, and plain text books.";
    else if (freeSpace() < length + 1024 * 1024) refusal = "The Diptyx's card is full.";
    else if (isProtected(path)) refusal = "That book is open on the Diptyx.";
    else if (!makeFolders(path)) refusal = "The Diptyx could not make a folder for it.";
    if (!refusal.empty()) {
        cJSON *reply = cJSON_CreateObject();
        cJSON_AddStringToObject(reply, "message", refusal.c_str());
        return session.send(Op::ERROR, reply);
    }
    int index = (int)number(arguments, "thisBook"), count = (int)number(arguments, "totalBooks");
    const char *title = cJSON_GetStringValue(cJSON_GetObjectItem(metadata, "title"));
    std::string name = title ? title : lpath;
    // TRANSLATORS: a book Calibre sends: its number, of how many, and its title.
    setStatus(count > 1 ? Translation::format(_("Receiving %1$s of %2$s, %3$s"), {std::to_string(index + 1), std::to_string(count), name})
                        : Translation::format(_("Receiving %s"), {name}));
    cJSON *accepted = cJSON_CreateObject();
    cJSON_AddStringToObject(accepted, "lpath", lpath);
    if (!session.send(Op::OK, accepted)) return false;
    std::string temp = path + ".part";
    FILE *f = fopen(temp.c_str(), "wb");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    bool written = f != nullptr;
    bool received = session.receiveRaw(length, [&](const char *data, size_t size) {
        if (written) written = fwrite(data, 1, size, f) == size;
        return true;
    });
    if (f) written = Memory::released(f, fclose) == 0 && written;
    if (!received || !written) {
        unlink(temp.c_str());
        if (received) ESP_LOGE(TAG, "Could not write %s", path.c_str());
        return received;
    }
    struct stat st;
    bool existed = stat(path.c_str(), &st) == 0;
    unlink(path.c_str());
    if (rename(temp.c_str(), path.c_str()) != 0) {
        ESP_LOGE(TAG, "Could not write %s", path.c_str());
        unlink(temp.c_str());
        return true;
    }
    // A replaced book is taken again, as the web server does with an upload.
    if (existed) recordChange(path, true);
    recordChange(path, false);
    records.keep(metadata, lpath);
    if (index + 1 >= count) records.save();
    return true;
}

// A book of the device's own, described as calibre describes books: its title and author
// as the library has them, its file's size and time, and a uuid made from its path, the
// same each time. calibre can fetch it, to add it to its library, and delete it.
static cJSON *cardBookMetadata(const Calibre::CardBook &card, const std::string &lpath, off_t size, time_t modifiedTime)
{
    unsigned char digest[20];
    Hash::sha1(lpath.data(), lpath.size(), digest);
    char uuid[37], modified[32];
    snprintf(uuid, sizeof uuid, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", digest[0], digest[1],
             digest[2], digest[3], digest[4], digest[5], digest[6], digest[7], digest[8], digest[9], digest[10], digest[11],
             digest[12], digest[13], digest[14], digest[15]);
    strftime(modified, sizeof modified, "%Y-%m-%dT%H:%M:%S+00:00", gmtime(&modifiedTime));
    cJSON *book = cJSON_CreateObject();
    cJSON_AddStringToObject(book, "uuid", uuid);
    cJSON_AddStringToObject(book, "lpath", lpath.c_str());
    cJSON_AddStringToObject(book, "last_modified", modified);
    cJSON_AddNumberToObject(book, "size", (double)size);
    // The whole title, read from the book where the library holds it cut (Book::TITLE_HELD).
    std::string title = Book::wholeTitle(card.path, card.title);
    cJSON_AddStringToObject(book, "title", title.empty() ? lpath.c_str() : title.c_str());
    cJSON *authors = cJSON_AddArrayToObject(book, "authors");
    if (!card.author.empty()) cJSON_AddItemToArray(authors, cJSON_CreateString(card.author.c_str()));
    if (card.sortAuthor.empty()) cJSON_AddNullToObject(book, "author_sort");
    else cJSON_AddStringToObject(book, "author_sort", card.sortAuthor.c_str());
    cJSON_AddArrayToObject(book, "tags");
    cJSON_AddNullToObject(book, "series");
    cJSON_AddNullToObject(book, "series_index");
    return book;
}

// The books the device has, for GET_BOOK_COUNT: calibre's, then the rest of the library,
// each by its key, and when calibre uses its metadata cache, only what identifies it;
// calibre then asks for the full metadata of those its cache lacks (NOOP priKey).
// A listed book's metadata, made as it is asked for: null for one of calibre's since removed.
static cJSON *listedMetadata(Records &records, size_t index)
{
    if (index >= records.listing.size()) return nullptr;
    const Records::Listed &listed = records.listing[index];
    if (listed.card >= 0)
        return cardBookMetadata(records.listedCard[listed.card], listed.lpath, listed.size, listed.modified);
    const cJSON *book = records.find(listed.lpath.c_str());
    return book ? cJSON_Duplicate(book, true) : nullptr;
}

static bool listBooks(Session &session, Records &records, bool cached)
{
    records.dropMissing();
    records.listing.clear();
    records.listedCard.clear();
    const cJSON *kept;
    cJSON_ArrayForEach(kept, records.books) {
        const char *lpath = cJSON_GetStringValue(cJSON_GetObjectItem(kept, "lpath"));
        if (lpath) records.listing.push_back({lpath});
    }
    {
        std::lock_guard<std::mutex> guard(lock);
        records.listedCard = cardBooks;
    }
    for (size_t i = 0; i < records.listedCard.size(); i++) {
        const Calibre::CardBook &book = records.listedCard[i];
        if (strncmp(book.path.c_str(), ROOT, strlen(ROOT)) != 0 || book.path.size() <= strlen(ROOT) + 1) continue;
        std::string lpath = book.path.substr(strlen(ROOT) + 1);
        struct stat st;
        if (!validPath(lpath.c_str()) || records.find(lpath.c_str()) || stat(book.path.c_str(), &st) != 0) continue;
        records.listing.push_back({lpath, (int)i, st.st_size, st.st_mtime});
    }
    int count = (int)records.listing.size();
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddNumberToObject(reply, "count", count);
    cJSON_AddBoolToObject(reply, "willStream", true);
    cJSON_AddBoolToObject(reply, "willScan", true);
    if (!session.send(Op::OK, reply)) return false;
    for (int i = 0; i < count; i++) {
        cJSON *book = listedMetadata(records, i), *entry;
        auto deleteBook = Memory::onUnwind([&] { cJSON_Delete(book); });
        if (cached) {
            entry = cJSON_CreateObject();
            cJSON_AddNumberToObject(entry, "priKey", i);
            for (const char *key : {"uuid", "lpath", "last_modified"}) {
                const cJSON *value = cJSON_GetObjectItem(book, key);
                cJSON_AddItemToObject(entry, key, value ? cJSON_Duplicate(value, true) : cJSON_CreateNull());
            }
        }
        else {
            entry = book;
            book = nullptr;
        }
        cJSON_Delete(book);
        book = nullptr;
        if (!session.send(Op::OK, entry)) return false;
    }
    return true;
}

static bool deleteBooks(Session &session, Records &records, cJSON *arguments)
{
    // One reply for the request, then one for each book, with its uuid.
    if (!session.send(Op::OK, nullptr)) return false;
    cJSON *lpath;
    cJSON_ArrayForEach(lpath, cJSON_GetObjectItem(arguments, "lpaths")) {
        const char *name = cJSON_GetStringValue(lpath);
        cJSON *book = name ? records.find(name) : nullptr, *made = nullptr;
        auto deleteMade = Memory::onUnwind([&] { cJSON_Delete(made); });
        if (!book && name)
            for (size_t i = 0; i < records.listing.size() && !made; i++)
                if (records.listing[i].card >= 0 && strcasecmp(records.listing[i].lpath.c_str(), name) == 0)
                    book = made = listedMetadata(records, i);
        const char *uuid = book ? cJSON_GetStringValue(cJSON_GetObjectItem(book, "uuid")) : nullptr;
        cJSON *reply = cJSON_CreateObject();
        cJSON_AddStringToObject(reply, "uuid", uuid ? uuid : "none");
        cJSON_Delete(made);
        made = nullptr;
        if (name && validPath(name)) {
            std::string path = std::string(ROOT) + "/" + name;
            if (!isProtected(path) && unlink(path.c_str()) == 0) recordChange(path, true);
            records.remove(name);
        }
        if (!session.send(Op::OK, reply)) return false;
    }
    records.save();
    setStatus(_("Calibre deleted books"));
    return true;
}

// Send a book's file to calibre, which asks when the reader copies it into the library.
static bool sendBook(Session &session, cJSON *arguments)
{
    const char *lpath = cJSON_GetStringValue(cJSON_GetObjectItem(arguments, "lpath"));
    std::string path = std::string(ROOT) + "/" + (lpath ? lpath : "");
    struct stat st;
    FILE *f = validPath(lpath) && stat(path.c_str(), &st) == 0 ? fopen(path.c_str(), "rb") : nullptr;
    if (!f) return session.send(Op::NOOP, nullptr); // calibre treats anything but OK as a failure
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddNumberToObject(reply, "fileLength", (double)st.st_size);
    bool ok = session.send(Op::OK, reply);
    char piece[PACKET];
    for (size_t n; ok && (n = fread(piece, 1, sizeof piece, f)) > 0;) ok = session.sendRaw(piece, n);
    fclose(f);
    return ok;
}

static cJSON *initializationInfo(cJSON *arguments, const std::string &password)
{
    cJSON *info = cJSON_CreateObject();
    const char *challenge = cJSON_GetStringValue(cJSON_GetObjectItem(arguments, "passwordChallenge"));
    std::string name = Wifi::deviceName().empty() ? "Diptyx" : Wifi::deviceName();
    const char *version = esp_app_get_description()->version;
    cJSON_AddBoolToObject(info, "versionOK", true);
    cJSON_AddNumberToObject(info, "maxBookContentPacketLen", PACKET);
    // The kinds the device reads, best first; calibre converts others to EPUB.
    cJSON *extensions = cJSON_AddArrayToObject(info, "acceptedExtensions");
    cJSON *lengths = cJSON_AddObjectToObject(info, "extensionPathLengths");
    for (const char *extension : {"epub", "cbz", "txt"}) {
        cJSON_AddItemToArray(extensions, cJSON_CreateString(extension));
        cJSON_AddNumberToObject(lengths, extension, strlen(extension));
    }
    for (const char *flag : {"canStreamBooks", "canStreamMetadata", "canReceiveBookBinary", "canDeleteMultipleBooks",
                             "canUseCachedMetadata", "cacheUsesLpaths", "canSendOkToSendbook"})
        cJSON_AddBoolToObject(info, flag, true);
    cJSON_AddBoolToObject(info, "canAcceptLibraryInfo", false);
    cJSON_AddBoolToObject(info, "useUuidFileNames", false);
    cJSON_AddNumberToObject(info, "coverHeight", 160);
    cJSON_AddStringToObject(info, "deviceKind", "Diptyx");
    cJSON_AddStringToObject(info, "deviceName", name.c_str());
    cJSON_AddStringToObject(info, "appName", "Diptyx");
    cJSON_AddStringToObject(info, "ccVersionNumber", version);
    cJSON_AddStringToObject(info, "passwordHash", challenge && *challenge ? sha1Hex(password + challenge).c_str() : "");
    return info;
}

// The session: answer what calibre asks until it disconnects or the session is stopped.
static void converse(Session &session, const std::string &host)
{
    Records records;
    std::string password = Wifi::accessPassword();
    bool asked = false; // calibre has asked for something, so the handshake succeeded
    while (!stopping) {
        int opcode;
        cJSON *arguments;
        if (!session.receive(opcode, arguments)) break;
        if (opcode != Op::NOOP) activityTime = esp_timer_get_time();
        bool ok = true, end = false;
        switch (opcode) {
        case Op::GET_INITIALIZATION_INFO:
            ok = session.send(Op::OK, initializationInfo(arguments, password));
            break;
        case Op::GET_DEVICE_INFORMATION: {
            const char *version = esp_app_get_description()->version;
            cJSON *reply = cJSON_CreateObject();
            cJSON_AddItemToObject(reply, "device_info", cJSON_Duplicate(records.deviceInfo, true));
            cJSON_AddStringToObject(reply, "version", version);
            cJSON_AddStringToObject(reply, "device_version", version);
            ok = session.send(Op::OK, reply);
            if (!asked) setStatus(Translation::format(_("Connected to Calibre on %s"), {host}));
            asked = true;
            break;
        }
        case Op::SET_CALIBRE_DEVICE_INFO:
            cJSON_Delete(records.deviceInfo);
            records.deviceInfo = cJSON_Duplicate(arguments, true);
            records.save();
            ok = session.send(Op::OK, nullptr);
            break;
        case Op::SET_CALIBRE_DEVICE_NAME: {
            const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(arguments, "name"));
            if (name) {
                cJSON_DeleteItemFromObject(records.deviceInfo, "device_name");
                cJSON_AddStringToObject(records.deviceInfo, "device_name", name);
                records.save();
            }
            ok = session.send(Op::OK, nullptr);
            break;
        }
        case Op::FREE_SPACE: {
            cJSON *reply = cJSON_CreateObject();
            cJSON_AddNumberToObject(reply, "free_space_on_device", (double)freeSpace());
            ok = session.send(Op::OK, reply);
            break;
        }
        case Op::TOTAL_SPACE: {
            cJSON *reply = cJSON_CreateObject();
            cJSON_AddNumberToObject(reply, "total_space_on_device", (double)totalSpace());
            ok = session.send(Op::OK, reply);
            break;
        }
        case Op::GET_BOOK_COUNT:
            ok = listBooks(session, records, cJSON_IsTrue(cJSON_GetObjectItem(arguments, "willUseCachedMetadata")));
            break;
        case Op::SEND_BOOKLISTS: // answered by nothing; the metadata follows
            break;
        case Op::SEND_BOOK_METADATA: { // answered by nothing
            cJSON *data = cJSON_GetObjectItem(arguments, "data");
            const char *lpath = cJSON_GetStringValue(cJSON_GetObjectItem(data, "lpath"));
            if (lpath && records.find(lpath)) records.keep(data, lpath);
            if (number(arguments, "index") + 1 >= number(arguments, "count")) records.save();
            break;
        }
        case Op::SEND_BOOK:
            ok = receiveBook(session, records, arguments);
            if (ok && number(arguments, "thisBook") + 1 >= number(arguments, "totalBooks"))
                setStatus(Translation::format(_("Connected to Calibre on %s"), {host}));
            break;
        case Op::DELETE_BOOK:
            ok = deleteBooks(session, records, arguments);
            break;
        case Op::GET_BOOK_FILE_SEGMENT:
            ok = sendBook(session, arguments);
            break;
        case Op::NOOP:
            // A keepalive is answered; "count" announces requests for metadata, and is not;
            // "priKey" asks for a book's metadata, which is the answer.
            if (cJSON_GetObjectItem(arguments, "count")) break;
            if (cJSON_GetObjectItem(arguments, "priKey")) {
                double key = number(arguments, "priKey");
                ok = session.send(Op::OK, key >= 0 ? listedMetadata(records, (size_t)key) : nullptr);
                break;
            }
            ok = session.send(Op::OK, nullptr);
            if (cJSON_GetObjectItem(arguments, "ejecting")) {
                setStatus(_("Calibre disconnected"));
                end = true;
            }
            break;
        case Op::DISPLAY_MESSAGE:
            ok = session.send(Op::OK, nullptr);
            if (number(arguments, "messageKind") == 1) {
                setStatus(password.empty() ? _("Calibre asks for a password: set it in Settings, Wi-Fi, Password")
                                           : _("Calibre refused the password"));
                end = true;
            }
            break;
        case Op::CALIBRE_BUSY: {
            const char *other = cJSON_GetStringValue(cJSON_GetObjectItem(arguments, "otherDevice"));
            setStatus(other ? Translation::format(_("Calibre is connected to %s"), {other})
                            : std::string(_("Calibre is connected to another device")));
            end = true;
            break;
        }
        default: // SET_LIBRARY_INFO, which is not asked for, and anything newer, wait for an answer
            ok = session.send(Op::OK, nullptr);
            break;
        }
        cJSON_Delete(arguments);
        if (end) return; // the status says why
        if (!ok) break;
    }
    if (!stopping && asked) setStatus(_("Calibre disconnected"));
}

static void sessionTaskBody(void * a0);
// A task, so nothing may be thrown back into FreeRTOS, nor may it return.
static void sessionTask(void * a0) noexcept
{
    Memory::guarded("calibre", [&] { sessionTaskBody(a0); });
    vTaskDelete(nullptr);   // a task may not return, even when its work threw
}

static void sessionTaskBody(void * a0)
{
    sockaddr_in calibre;
    std::string host;
    // Should the session throw, it ends as it would have: the socket closed, the menu told.
    int sock = -1;
    auto ended = Memory::onUnwind([&] {
        sessionSocket = -1;
        if (sock >= 0) close(sock);
        linked = false;
        active = false;
        std::lock_guard<std::mutex> guard(lock);
        statusNew = true;
    });
    setStatus(_("Looking for Calibre"));
    if (!discover(calibre, host)) {
        if (!stopping) setStatus(_("Calibre was not found: start its wireless device connection"));
    }
    else {
        sock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
        timeval wait = {1, 0};
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
        int on = 1;
        setsockopt(sock, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof on);
        sessionSocket = sock;
        char address[16];
        inet_ntoa_r(calibre.sin_addr, address, sizeof address);
        setStatus(Translation::format(_("Connecting to Calibre on %s"), {host}));
        if (sock >= 0 && connect(sock, (sockaddr *)&calibre, sizeof calibre) == 0) {
            ESP_LOGI(TAG, "Connected to %s:%d", address, ntohs(calibre.sin_port));
            linked = true;
            Session session(sock);
            converse(session, host);
        }
        else if (!stopping) setStatus(Translation::format(_("Calibre on %s did not answer"), {host}));
        sessionSocket = -1;
        if (sock >= 0) close(sock);
        sock = -1;
    }
    linked = false;
    active = false;
    // The status was set while the session still ran; announce its end too, so the menu,
    // which checks running() when the status changes, offers to connect again.
    {
        std::lock_guard<std::mutex> guard(lock);
        statusNew = true;
    }
    vTaskDelete(nullptr);
}

bool Calibre::start()
{
    if (active) return true;
    stopping = false;
    activityTime = esp_timer_get_time();
    active = true;
    // The task's stack is in internal RAM, as it writes the card and NVS.
    if (xTaskCreate(sessionTask, "calibre", 12288, nullptr, 5, nullptr) != pdPASS) {
        active = false;
        setStatus(_("The Calibre connection could not be started"));
        return false;
    }
    return true;
}

void Calibre::stop()
{
    if (!active) return;
    stopping = true;
    int sock = sessionSocket;
    if (sock >= 0) shutdown(sock, SHUT_RDWR);
    while (active) vTaskDelay(pdMS_TO_TICKS(50));
    setStatus(_("Disconnected from Calibre"));
}

bool Calibre::running()
{
    return active;
}

bool Calibre::connected()
{
    return linked;
}

std::string Calibre::status()
{
    std::lock_guard<std::mutex> guard(lock);
    return statusText;
}

bool Calibre::statusChanged()
{
    std::lock_guard<std::mutex> guard(lock);
    bool changed = statusNew;
    statusNew = false;
    return changed;
}

std::vector<Calibre::Change> Calibre::takeChanges()
{
    std::lock_guard<std::mutex> guard(lock);
    std::vector<Change> taken;
    taken.swap(changes);
    return taken;
}

int64_t Calibre::lastActivity()
{
    return activityTime;
}

void Calibre::publishCard(std::vector<CardBook> books)
{
    std::lock_guard<std::mutex> guard(lock);
    cardBooks.swap(books);
}

void Calibre::protect(const std::string &path)
{
    std::lock_guard<std::mutex> guard(lock);
    protectedPath = path;
}
