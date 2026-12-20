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
// The simulator's networking. The computer is on its network already, so Wi-Fi reads as
// joined, and the network libraries fetch their catalogs and books through libcurl. The
// web server, Calibre's connection, and Bluetooth are not here yet: they read as stopped.
// On Windows, HTTP is WinHTTP's (host/winhttp.cpp), and the address Winsock's.
#include "bluetooth.h"
#include "device.h"
#include "sim.h"
#include "calibre.h"
#include "http.h"
#include "webServer.h"
#include "wifi.h"

#include <cstring>
#include <strings.h>
#include <unistd.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <curl/curl.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#endif

namespace Wifi {
static std::string failureText, given, access;
bool start() { return true; }
void stop() {}
bool running() { return true; }
std::vector<Network> scan() { return {}; }
bool startScan() { return true; }
bool scanResults(std::vector<Network> &networks) { networks.clear(); return true; }
Result connect(const std::string &, const std::string &, int, int) { return Result::Connected; }
bool connected() { return true; }
int rssi() { return -40; }
int signalLevel(int rssi) { return rssi > -55 ? 3 : rssi > -65 ? 2 : rssi > -75 ? 1 : 0; }
// The computer's first IPv4 address that is not its loopback.
std::string address()
{
#ifdef _WIN32
    // The first IPv4 address the computer's name resolves to.
    static bool started = false;
    if (!started) {
        WSADATA data;
        started = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }
    char name[256] = "";
    std::string found = "127.0.0.1";
    struct addrinfo hints = {}, *list = nullptr;
    hints.ai_family = AF_INET;
    if (gethostname(name, sizeof name) == 0 && getaddrinfo(name, nullptr, &hints, &list) == 0) {
        for (struct addrinfo *a = list; a; a = a->ai_next) {
            char text[INET_ADDRSTRLEN];
            inet_ntop(AF_INET, &reinterpret_cast<struct sockaddr_in *>(a->ai_addr)->sin_addr, text, sizeof text);
            if (strncmp(text, "127.", 4) != 0) {
                found = text;
                break;
            }
        }
        freeaddrinfo(list);
    }
    return found;
#else
    struct ifaddrs *list = nullptr;
    std::string found = "127.0.0.1";
    if (getifaddrs(&list) == 0) {
        for (struct ifaddrs *a = list; a; a = a->ifa_next)
            if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && strcmp(a->ifa_name, "lo") != 0) {
                char text[INET_ADDRSTRLEN];
                inet_ntop(AF_INET, &reinterpret_cast<struct sockaddr_in *>(a->ifa_addr)->sin_addr, text, sizeof text);
                found = text;
                break;
            }
        freeifaddrs(list);
    }
    return found;
#endif
}
bool setClock(int, std::string &server) { server = "the computer"; return true; }
void restoreClock() {}
bool clockKnown() { return true; }
void setClockFromComputer(time_t, const std::string &) {}
std::string clockSource() { return "the computer"; }
std::string failure() { return failureText; }
void clearFailure() { failureText.clear(); }
std::string networkTimeZone() { return ""; }
bool online() { return true; }
void setOnline(bool) {}
int lastRssi() { return -40; }
Result join(int, std::string *network) { if (network) *network = "the computer's network"; return Result::Connected; }
Result joinKnown(std::string &network, int) { network = "the computer's network"; return Result::Connected; }
bool mdnsAcquire() { return true; }
void mdnsRelease() {}
bool mdnsPoll() { return false; }
std::string hostname()
{
    char name[64] = "diptyx";
    gethostname(name, sizeof name);
    return name;
}
std::string deviceName() { return given; }
void setDeviceName(const std::string &name) { given = name; }
std::string accessPassword() { return access; }
void setAccessPassword(const std::string &password) { access = password; }
std::vector<KnownNetwork> knownNetworks() { return {{"the computer's network", ""}}; }
bool savedNetwork(std::string &ssid, std::string &password) { ssid = "the computer's network"; password.clear(); return true; }
bool knownPassword(const std::string &, std::string &password) { password.clear(); return true; }
void saveNetwork(const std::string &, const std::string &) {}
void forgetNetwork(const std::string &) {}
} // namespace Wifi

namespace WebServer {
bool start() { return false; }
void stop() {}
bool running() { return false; }
int64_t lastRequest() { return 0; }
std::vector<Change> takeChanges() { return {}; }
bool takeFontsChanged() { return false; }
bool takeActivity(std::string &) { return false; }
void publishLibrary(std::string) {}
void protect(const std::string &) {}
} // namespace WebServer

namespace Calibre {
void publishCard(std::vector<CardBook>) {}
bool start() { return false; }
void stop() {}
bool running() { return false; }
bool connected() { return false; }
std::string status() { return ""; }
bool statusChanged() { return false; }
std::vector<Change> takeChanges() { return {}; }
int64_t lastActivity() { return 0; }
void protect(const std::string &) {}
} // namespace Calibre

namespace Bluetooth {
void setEventHandler(void (*)(const KeyEvent &)) {}
// The computer's keyboard, typing into a note or a text box (host/window.cpp), and the
// console's "type" and "key": queued as a keyboard's keys are.
void deliver(const KeyEvent &event)
{
    Device::getInstance().queueKey(event.page, event.usage, event.modifiers, event.down);
}
int64_t lastKey() { return 0; }
void maintain() {}
int64_t nextDue() { return INT64_MAX; }
void setWakeHook(void (*)()) {}
void printHistory() {}
bool start() { return false; }
void stop() {}
bool running() { return false; }
// The computer's keyboard is one, unless the simulator shows the soft keyboard instead.
bool keyboardConnected() { return !Sim::softKeyboard; }
bool mediaRemote() { return false; }
bool keyHeld(uint16_t, uint16_t) { return false; }
std::string connectedName() { return ""; }
uint32_t changes() { return 0; }
bool scanning() { return false; }
std::vector<std::string> foundNames() { return {}; }
void connectFound(int) {}
std::vector<Paired> paired() { return {}; }
void forget(const std::string &) {}
bool takePasskey(uint32_t &) { return false; }
void scan(int) {}
void console(const char *) {}
} // namespace Bluetooth

#ifndef _WIN32
namespace Http {
namespace {
struct Transfer {
    const std::function<bool(const char *, size_t)> *sink;
    const Progress *progress;
    Response *response;
    bool stopped = false;
};

size_t written(char *data, size_t size, size_t n, void *context)
{
    Transfer *t = static_cast<Transfer *>(context);
    size_t bytes = size * n;
    t->response->received += bytes;
    if (!(*t->sink)(data, bytes)) {
        t->stopped = true;
        return 0;
    }
    return bytes;
}

size_t header(char *data, size_t size, size_t n, void *context)
{
    Transfer *t = static_cast<Transfer *>(context);
    std::string line(data, size * n);
    if (strncasecmp(line.c_str(), "WWW-Authenticate:", 17) == 0) {
        std::string value = line.substr(17);
        value.erase(0, value.find_first_not_of(" \t"));
        t->response->scheme = value.substr(0, value.find_first_of(" \t\r\n"));
    }
    return size * n;
}

int moved(void *context, curl_off_t total, curl_off_t now, curl_off_t, curl_off_t)
{
    Transfer *t = static_cast<Transfer *>(context);
    if (*t->progress) (*t->progress)(now, total > 0 ? total : -1);
    return 0;
}
} // namespace

Response get(const std::string &url, const std::function<bool(const char *, size_t)> &sink, int timeoutMs,
             const Progress &progress, const Credentials *credentials)
{
    Response response;
    Transfer transfer{&sink, &progress, &response};
    CURL *curl = curl_easy_init();
    if (!curl) {
        response.error = "libcurl could not start";
        return response;
    }
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, (long)timeoutMs);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Duodecimo simulator");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, written);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &transfer);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &transfer);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, moved);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &transfer);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, progress ? 0L : 1L);
    if (credentials && !credentials->user.empty()) {
        curl_easy_setopt(curl, CURLOPT_USERNAME, credentials->user.c_str());
        curl_easy_setopt(curl, CURLOPT_PASSWORD, credentials->password.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPAUTH, CURLAUTH_BASIC | CURLAUTH_DIGEST);
    }
    CURLcode result = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    response.status = (int)status;
    char *type = nullptr, *answered = nullptr;
    curl_easy_getinfo(curl, CURLINFO_CONTENT_TYPE, &type);
    curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &answered);
    if (type) response.type = type;
    response.url = answered ? answered : url;
    curl_off_t length = -1;
    curl_easy_getinfo(curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length);
    response.length = length;
    if (result != CURLE_OK && !transfer.stopped) response.error = curl_easy_strerror(result);
    curl_easy_cleanup(curl);
    return response;
}
} // namespace Http
#endif

namespace Http {
// Read whole, then handed to the reader as it asks: the feeds and descriptions are small.
Response getPulled(const std::string &url, const std::function<bool(const Read &read, const Response &response)> &pull,
                   int timeoutMs, const Progress &progress, const Credentials *credentials)
{
    std::string body;
    Response response = get(url, [&](const char *data, size_t n) { body.append(data, n); return true; }, timeoutMs, progress,
                            credentials);
    if (!response.ok()) return response;
    size_t at = 0;
    Read read = [&](char *buffer, size_t size) -> long {
        size_t n = std::min(size, body.size() - at);
        memcpy(buffer, body.data() + at, n);
        at += n;
        return (long)n;
    };
    pull(read, response);
    return response;
}

Response getText(const std::string &url, std::string &text, size_t limit, const Progress &progress, const Credentials *credentials)
{
    text.clear();
    return get(url, [&](const char *data, size_t n) {
        if (text.size() + n > limit) return false;
        text.append(data, n);
        return true;
    }, 30000, progress, credentials);
}
} // namespace Http
