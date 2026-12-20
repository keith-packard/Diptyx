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

// What the X3 does not have yet, as the firmware asks for it: Wi-Fi and what runs over it
// (the web server, Calibre's connection, HTTP), Bluetooth, and USB's file serving (MTP and
// 9P, which its C3, without USB OTG, can never have). Each reads as stopped and offline, and
// asking one to start fails.
#include "bluetooth.h"
#include "calibre.h"
#include "device.h"
#include "http.h"
#include "mtp.h"
#include "ninep.h"
#include "webServer.h"
#include "wifi.h"

namespace Wifi {
bool start() { return false; }
void stop() {}
bool running() { return false; }
bool startScan() { return false; }
Result connect(const std::string &, const std::string &, int, int) { return Result::Failed; }
bool connected() { return false; }
int signalLevel(int) { return 0; }
std::string address() { return ""; }
bool setClock(int, std::string &server) { server.clear(); return false; }
bool clockKnown() { return false; }
std::string clockSource() { return ""; }
std::string failure() { return "This reader has no Wi-Fi yet"; }
void clearFailure() {}
std::string networkTimeZone() { return ""; }
bool online() { return false; }
void setOnline(bool) {}
int lastRssi() { return -100; }
Result join(int, std::string *network) { if (network) network->clear(); return Result::Failed; }
Result joinKnown(std::string &network, int) { network.clear(); return Result::Failed; }
bool mdnsAcquire() { return false; }
void mdnsRelease() {}
std::string hostname() { return "diptyx"; }
std::string deviceName() { return ""; }
void setDeviceName(const std::string &) {}
std::string accessPassword() { return ""; }
void setAccessPassword(const std::string &) {}
std::vector<KnownNetwork> knownNetworks() { return {}; }
bool savedNetwork(std::string &ssid, std::string &password) { ssid.clear(); password.clear(); return false; }
bool knownPassword(const std::string &, std::string &password) { password.clear(); return false; }
void saveNetwork(const std::string &, const std::string &) {}
void forgetNetwork(const std::string &) {}
}

namespace WebServer {
bool start() { return false; }
void stop() {}
bool running() { return false; }
void publishLibrary(std::string) {}
}

namespace Calibre {
void publishCard(std::vector<CardBook>) {}
bool start() { return false; }
void stop() {}
bool running() { return false; }
std::string status() { return ""; }
}

namespace Bluetooth {
// The console's "type" and "key" still reach the firmware, as a keyboard's keys.
void deliver(const KeyEvent &event)
{
    Device::getInstance().queueKey(event.page, event.usage, event.modifiers, event.down);
}
bool start() { return false; }
void stop() {}
bool running() { return false; }
bool keyboardConnected() { return false; }
bool keyHeld(uint16_t, uint16_t) { return false; }
std::string connectedName() { return ""; }
uint32_t changes() { return 0; }
bool scanning() { return false; }
std::vector<std::string> foundNames() { return {}; }
void connectFound(int) {}
std::vector<Paired> paired() { return {}; }
void forget(const std::string &) {}
void scan(int) {}
}

namespace Http {
static Response offline()
{
    Response r;
    r.error = "This reader has no Wi-Fi yet";
    return r;
}
Response get(const std::string &, const std::function<bool(const char *, size_t)> &, int, const Progress &, const Credentials *)
{
    return offline();
}
Response getPulled(const std::string &, const std::function<bool(const Read &, const Response &)> &, int, const Progress &,
                   const Credentials *)
{
    return offline();
}
Response getText(const std::string &, std::string &text, size_t, const Progress &, const Credentials *)
{
    text.clear();
    return offline();
}
}

bool Mtp::inUse() { return false; }
bool Ninep::inUse() { return false; }

// Startup's progress is the Diptyx's main.cpp's, for its startup deadline.
void Device::startupProgress(const char *) {}
