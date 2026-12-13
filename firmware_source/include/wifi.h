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
#include <ctime>
#include <stdint.h>
#include <string>
#include <vector>

// Wi-Fi in station mode. The radio is started only while a Wi-Fi feature is in use and
// stopped afterward, freeing its memory, so it costs nothing the rest of the time. To the
// reader, the device stays connected from joining a network until disconnecting from it
// (online()); a feature that needs the network calls join() to bring the radio up and
// join the strongest network it knows, and stop() when done.
namespace Wifi {
    struct Network {
        std::string ssid;
        int rssi;      // dBm; about -40 is strong, -80 weak
        int channel;
        bool open;     // no password needed
    };

    enum class Result {
        Connected,
        WrongPassword,
        NotFound,
        Failed,
    };

    // Start the radio in station mode; this returns false if it cannot be started.
    bool start();
    // Stop the radio and release the driver's memory, disconnecting first if connected.
    void stop();
    bool running();
    // Scan every channel, strongest networks first, starting the radio if needed.
    std::vector<Network> scan();
    // The same, without waiting: start the scan, then call scanResults until it returns
    // true, with the networks found.
    bool startScan();
    bool scanResults(std::vector<Network> &networks);

    // Join a network, starting the radio if needed, and wait for an address from DHCP.
    // channel, when known from a scan, is where the network was seen.
    Result connect(const std::string &ssid, const std::string &password, int channel = 0, int timeoutMs = 20000);
    bool connected();
    // The signal of the network joined, in dBm, or 0 when not connected.
    int rssi();
    // How strong a signal is, from 0 to 3, with the thresholds the Wi-Fi menu names:
    // weak below -80 dBm, fair, good from -70, and strong from -60.
    int signalLevel(int rssi);
    std::string address();
    // Set the clock by SNTP, from the NTP server DHCP offered (option 42), or else
    // pool.ntp.org. This returns false if no server answered within the timeout; server
    // names the one that did.
    bool setClock(int timeoutMs, std::string &server);
    // Set the clock no earlier than the last time it was set, as the clock does not survive
    // the device turning off: file times and certificate checks want a plausible time.
    // Called at boot, before anything else sets the clock.
    void restoreClock();
    // Whether the clock holds the real time (kept through the last reset, or set by NTP
    // since), not only the lower bound restoreClock gives after the device was off.
    bool clockKnown();
    // Set the clock from a computer that mounted the card (Ninep::takeClock), marking it
    // known as NTP does, with the computer's time zone rule, if it gave one, as the one
    // Automatic uses (as a network's is).
    void setClockFromComputer(time_t seconds, const std::string &zone);
    // What last set the clock: an NTP server's name, or "the computer"; empty if nothing has.
    std::string clockSource();
    // Why the last attempt to start the radio, scan, or join a network failed, short enough
    // for a menu line, such as "Wrong password for keithp"; empty once a join succeeds.
    std::string failure();
    // Forget it, as when the reader chooses to disconnect, which is no failure.
    void clearFailure();
    // The POSIX TZ rule of the time zone a network last gave by DHCP, as a rule (option
    // 100) or a time zone database name in TIME_ZONES (option 101), or an empty string.
    std::string networkTimeZone();

    // Whether the reader has chosen to be connected, saved in NVS.
    bool online();
    void setOnline(bool online);
    // The signal of the network last joined, in dBm: live while connected, else as it was
    // when the radio last stopped.
    int lastRssi();
    // Bring the radio up and join the strongest known network in range (joinKnown), if
    // online and not yet connected. network, when given, names the network joined, or the
    // strongest one that failed.
    Result join(int timeoutMs = 20000, std::string *network = nullptr);
    // Join the strongest known network in range, trying the others in range when it fails,
    // and save the one joined as the last. NotFound means no known network is in range.
    Result joinKnown(std::string &network, int timeoutMs = 20000);

    // mDNS, started while anything uses it: the web server, which announces the device, and
    // the search for libraries on the network.
    bool mdnsAcquire();
    void mdnsRelease();
    // The device answers to the name the reader gave it, as a host name, or to diptyx.local;
    // when another device has the name, mDNS renames this one (diptyx-2). Called by the main
    // loop, this returns true when that happened, for what shows the name.
    bool mdnsPoll();
    // The name the device answers to, without .local.
    std::string hostname();
    // The name the reader gave the device, saved in NVS, or empty for the automatic one;
    // setting it renames the device at once.
    std::string deviceName();
    void setDeviceName(const std::string &name);
    // The password the web page asks for, and calibre's wireless connection answers with,
    // saved in NVS; empty leaves both open.
    std::string accessPassword();
    void setAccessPassword(const std::string &password);

    // The networks joined before, each with its password, most recently joined first:
    // as many as the card holds, in /sdcard/book_data/wifi-networks.json, which the web
    // server does not serve. NVS holds the last one too, for use without the card.
    struct KnownNetwork {
        std::string ssid, password;
    };
    std::vector<KnownNetwork> knownNetworks();
    // The network last joined.
    bool savedNetwork(std::string &ssid, std::string &password);
    // The password saved for a network.
    bool knownPassword(const std::string &ssid, std::string &password);
    // Save a network as the one last joined.
    void saveNetwork(const std::string &ssid, const std::string &password);
    // Forget a network; forgetting the last one joined also leaves it (setOnline(false)).
    void forgetNetwork(const std::string &ssid);
}
