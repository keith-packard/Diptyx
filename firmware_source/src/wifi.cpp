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
#include "wifi.h"
#include <ctype.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <algorithm>
#include <mutex>
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "esp_system.h"
#include "esp_attr.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "lwip/ip_addr.h"
#include "nvs.h"
#include "lwip/pbuf.h"
#include "device.h"
#include "mdns.h"
#include "esp_timer.h"
#include "cJSON.h"
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *TAG = "WIFI";
static const char *NVS_NAMESPACE = "wifi";
static const char *NETWORKS_PATH = "/sdcard/book_data/wifi-networks.json";
static bool started = false;
static bool isConnected = false;
static bool sntpStarted = false;
static std::string lastClockSource;   // what last set the clock (Wifi::clockSource)
// Whether the clock holds the real time, set by NTP since the device was last off. The RTC
// keeps the time, and this mark, through every reset but a power-on (or a brownout); after
// one, the time restored from NVS is only a lower bound, which later resets would keep too.
static const uint32_t CLOCK_KNOWN = 0x7153c10c;
static RTC_NOINIT_ATTR uint32_t clockMark;
static volatile bool clockKnown = false;
static void markClockKnown()
{
    clockKnown = true;
    clockMark = CLOCK_KNOWN;
}
static int mdnsUsers = 0; // what uses mDNS (Wifi::mdnsAcquire)
static std::string hostName = "diptyx"; // what mDNS answers to, with .local
static int64_t nameCheckedAt = 0;
static volatile bool scanning = false, scanFinished = false;
static esp_netif_t *station = nullptr;
static EventGroupHandle_t events = nullptr;
static const EventBits_t CONNECTED = BIT0;
static const EventBits_t FAILED = BIT1;
static volatile int disconnectReason = 0;
// Why the last attempt to start the radio, scan, or join failed, for the Wi-Fi status; empty
// once a join succeeds.
static std::string lastFailure;
static void failed(const std::string &why)
{
    lastFailure = why;
    ESP_LOGW(TAG, "%s", why.c_str());
}
// The time zone options of the last DHCP reply, in lwIP's thread: a POSIX TZ rule (option
// 100) and a time zone database name (option 101), RFC 4833.
static char offeredRule[64], offeredName[64];
static esp_ip4_addr_t ip = {};

static void logMemory(const char *when)
{
    ESP_LOGI(TAG, "%s: %u internal, %u PSRAM free", when,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static void onEventBody(void * a0, esp_event_base_t base, int32_t id, void *data);
// Called from C, so nothing may be thrown back into it.
static void onEvent(void * a0, esp_event_base_t base, int32_t id, void *data) noexcept
{
    Memory::guarded("wifiEvent", [&] { onEventBody(a0, base, id, data); });
}

static void onEventBody(void * a0, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) scanFinished = true;
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        disconnectReason = static_cast<wifi_event_sta_disconnected_t *>(data)->reason;
        isConnected = false;
        xEventGroupSetBits(events, FAILED);
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip = static_cast<ip_event_got_ip_t *>(data)->ip_info.ip;
        isConnected = true;
        xEventGroupSetBits(events, CONNECTED);
    }
}

// lwIP calls this with each option of a DHCP reply that it does not handle itself
// (CONFIG_LWIP_HOOK_DHCP_EXTRA_OPTION_CUSTOM, as ESP-IDF's weak default does not compile). Servers
// send options 100 and 101 only when configured to always send them, as lwIP does not ask.
extern "C" void lwip_dhcp_on_extra_option(struct dhcp *dhcp, uint8_t state, uint8_t option, uint8_t len,
                                          struct pbuf *p, uint16_t offset)
{
    char *into = option == 100 ? offeredRule : option == 101 ? offeredName : nullptr;
    if (!into) return;
    size_t length = std::min<size_t>(len, sizeof offeredRule - 1);
    length = pbuf_copy_partial(p, into, length, offset);
    into[length] = 0;
}

// Keep the time zone a network gave, as a POSIX TZ rule, for the clock's Automatic zone.
static void saveOfferedTimeZone()
{
    std::string rule = offeredRule;
    if (rule.empty() && offeredName[0]) {
        std::string name = offeredName;
        for (int i = 1; i < TIME_ZONE_COUNT && rule.empty(); i++) {
            std::string names = std::string(" ") + TIME_ZONES[i].names + " ";
            if (names.find(" " + name + " ") != std::string::npos) rule = TIME_ZONES[i].rule;
        }
        if (rule.empty()) ESP_LOGW(TAG, "The network's time zone %s is not one the clock knows", offeredName);
    }
    if (rule.empty()) return;
    ESP_LOGI(TAG, "The network's time zone: %s%s%s", rule.c_str(), offeredName[0] ? " from " : "", offeredName);
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) return;
    nvs_set_str(nvs, "zone", rule.c_str());
    nvs_commit(nvs);
    nvs_close(nvs);
}

std::string Wifi::networkTimeZone()
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) return "";
    char rule[64];
    size_t length = sizeof rule;
    bool found = nvs_get_str(nvs, "zone", rule, &length) == ESP_OK;
    nvs_close(nvs);
    return found ? rule : "";
}

bool Wifi::start()
{
    if (started) return true;
    // The network interface layer, the default event loop, and the event handlers are set
    // up once, and kept.
    if (!station) {
        if (esp_netif_init() != ESP_OK) return false;
        esp_err_t err = esp_event_loop_create_default();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return false;
        station = esp_netif_create_default_wifi_sta();
        esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_SCAN_DONE, onEvent, nullptr);
        events = xEventGroupCreate();
        esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, onEvent, nullptr);
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, onEvent, nullptr);
    }
    logMemory("before starting");
    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&config);
    if (err == ESP_OK) err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) err = esp_wifi_start();
    if (err != ESP_OK) {
        // Out of memory is the likely cause: the driver needs about 50 KB of internal RAM.
        unsigned internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024;
        failed(err == ESP_ERR_NO_MEM ? Translation::format(_("Out of memory (%s KB free)"), {std::to_string(internal)})
                                     : Translation::format(_("Radio failed: %s"), {esp_err_to_name(err)}));
        esp_wifi_deinit();
        return false;
    }
    started = true;
    logMemory("started");
    return true;
}

void Wifi::stop()
{
    if (!started) return;
    if (mdnsUsers) {
        mdns_free();
        mdnsUsers = 0;
    }
    // The signal shown while the radio is off is the one it last saw.
    if (isConnected && online()) setOnline(true);
    if (sntpStarted) {
        esp_netif_sntp_deinit();
        sntpStarted = false;
    }
    esp_wifi_disconnect();
    esp_wifi_stop();
    esp_wifi_deinit();
    started = false;
    isConnected = false;
    logMemory("stopped");
}

bool Wifi::running()
{
    return started;
}

std::vector<Wifi::Network> Wifi::scan()
{
    std::vector<Network> networks;
    if (!startScan()) return networks;
    while (!scanResults(networks)) vTaskDelay(pdMS_TO_TICKS(50));
    return networks;
}

bool Wifi::startScan()
{
    if (!start()) return false;
    scanFinished = false;
    esp_err_t err = esp_wifi_scan_start(nullptr, false);
    if (err != ESP_OK) {
        failed(Translation::format(_("Scan failed: %s"), {esp_err_to_name(err)}));
        return false;
    }
    scanning = true;
    return true;
}

bool Wifi::scanResults(std::vector<Network> &networks)
{
    networks.clear();
    if (!scanning) return true;
    if (!scanFinished) return false;
    scanning = false;
    uint16_t count = 0;
    esp_wifi_scan_get_ap_num(&count);
    std::vector<wifi_ap_record_t> records(count);
    if (count && esp_wifi_scan_get_ap_records(&count, records.data()) != ESP_OK) count = 0;
    for (int i = 0; i < count; i++) {
        std::string ssid = (const char *)records[i].ssid;
        // A network seen on several channels or access points is listed once, strongest.
        auto same = std::find_if(networks.begin(), networks.end(), [&](const Network &n) { return n.ssid == ssid; });
        if (same == networks.end())
            networks.push_back({ssid, records[i].rssi, records[i].primary, records[i].authmode == WIFI_AUTH_OPEN});
        else if (records[i].rssi > same->rssi)
            *same = {ssid, records[i].rssi, records[i].primary, records[i].authmode == WIFI_AUTH_OPEN};
    }
    std::sort(networks.begin(), networks.end(), [](const Network &a, const Network &b) { return a.rssi > b.rssi; });
    return true;
}

Wifi::Result Wifi::connect(const std::string &ssid, const std::string &password, int channel, int timeoutMs)
{
    if (!start()) return Result::Failed;
    if (isConnected) esp_wifi_disconnect();
    // SNTP is started before DHCP runs, so the DHCP request asks for NTP servers (option
    // 42). pool.ntp.org is the first server, and a server DHCP offers is put after it; the
    // list from the first DHCP-provided slot on is replaced at each new address.
    if (!sntpStarted) {
        esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
        config.server_from_dhcp = true;
        config.renew_servers_after_new_IP = true;
        config.ip_event_to_renew = IP_EVENT_STA_GOT_IP;
        config.index_of_first_server = 1;
        config.sync_cb = [](struct timeval *) { markClockKnown(); }; // and at each later sync
        sntpStarted = esp_netif_sntp_init(&config) == ESP_OK;
    }
    wifi_config_t config = {};
    strlcpy((char *)config.sta.ssid, ssid.c_str(), sizeof config.sta.ssid);
    strlcpy((char *)config.sta.password, password.c_str(), sizeof config.sta.password);
    config.sta.threshold.authmode = password.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_PSK;
    config.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    config.sta.pmf_cfg.capable = true;
    // The driver's own scan stops at the first channel where the network answers, and can
    // miss a weak one; scan them all, starting from where it was seen, and try twice.
    config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    config.sta.channel = channel;
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &config);
    if (err != ESP_OK) {
        failed(Translation::format(_("Setup failed: %s"), {esp_err_to_name(err)}));
        return Result::Failed;
    }
    EventBits_t bits = 0;
    for (int attempt = 0; attempt < 2; attempt++) {
        xEventGroupClearBits(events, CONNECTED | FAILED);
        disconnectReason = 0;
        offeredRule[0] = offeredName[0] = 0;
        err = esp_wifi_connect();
        if (err != ESP_OK) {
            failed(Translation::format(_("Connect failed: %s"), {esp_err_to_name(err)}));
            return Result::Failed;
        }
        bits = xEventGroupWaitBits(events, CONNECTED | FAILED, pdTRUE, pdFALSE, pdMS_TO_TICKS(timeoutMs));
        if ((bits & CONNECTED) || disconnectReason != WIFI_REASON_NO_AP_FOUND) break;
        ESP_LOGI(TAG, "%s was not found; looking again", ssid.c_str());
    }
    if (bits & CONNECTED) {
        ESP_LOGI(TAG, "Connected to %s as " IPSTR, ssid.c_str(), IP2STR(&ip));
        saveOfferedTimeZone();
        lastFailure.clear();
        return Result::Connected;
    }
    // Disconnecting reports a disconnection of its own, with another reason.
    int reason = disconnectReason;
    esp_wifi_disconnect();
    ESP_LOGW(TAG, "Could not connect to %s: reason %d", ssid.c_str(), reason);
    switch (reason) {
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
        failed(Translation::format(_("Wrong password for %s"), {ssid}));
        return Result::WrongPassword;
    case WIFI_REASON_NO_AP_FOUND:
        failed(Translation::format(_("%s not found"), {ssid}));
        return Result::NotFound;
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
        failed(Translation::format(_("%s too weak"), {ssid}));
        return Result::NotFound;
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
        failed(Translation::format(_("%s: unsupported security"), {ssid}));
        return Result::Failed;
    case 0:
        // No disconnection reported: it joined but got no address in time
        failed(Translation::format(_("No address from %s"), {ssid}));
        return Result::Failed;
    case WIFI_REASON_BEACON_TIMEOUT:
        failed(Translation::format(_("Lost %s"), {ssid}));
        return Result::Failed;
    default:
        failed(Translation::format(_("%1$s refused (reason %2$s)"), {ssid, std::to_string(reason)}));
        return Result::Failed;
    }
}

bool Wifi::connected()
{
    return isConnected;
}

// The reader's choice to be connected, and the last signal, cached from NVS.
static int onlineState = -1;
static int savedRssi = -70;

static void readOnline()
{
    if (onlineState >= 0) return;
    onlineState = 0;
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) return;
    uint8_t on = 0;
    int8_t rssi = -70;
    nvs_get_u8(nvs, "online", &on);
    nvs_get_i8(nvs, "rssi", &rssi);
    nvs_close(nvs);
    onlineState = on;
    savedRssi = rssi;
}

static void writeOnline()
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) return;
    nvs_set_u8(nvs, "online", onlineState);
    nvs_set_i8(nvs, "rssi", savedRssi);
    nvs_commit(nvs);
    nvs_close(nvs);
}

bool Wifi::online()
{
    readOnline();
    return onlineState;
}

void Wifi::setOnline(bool online)
{
    readOnline();
    int rssi = Wifi::rssi();
    if (onlineState == online && (!rssi || rssi == savedRssi)) return;
    onlineState = online;
    if (rssi) savedRssi = rssi;
    writeOnline();
}

int Wifi::lastRssi()
{
    readOnline();
    return isConnected ? rssi() : savedRssi;
}

Wifi::Result Wifi::join(int timeoutMs, std::string *network)
{
    std::string ssid, password;
    savedNetwork(ssid, password);
    if (network) *network = ssid;
    if (isConnected) return Result::Connected;
    if (!online()) return Result::NotFound;
    Result result = joinKnown(ssid, timeoutMs);
    if (network) *network = ssid;
    // The device stops claiming to be online once no known network is in range, or the
    // strongest refuses its password; a timeout may pass, so it leaves the claim alone.
    if (result == Result::Connected) setOnline(true);
    else if (result == Result::NotFound || result == Result::WrongPassword) setOnline(false);
    return result;
}

Wifi::Result Wifi::joinKnown(std::string &network, int timeoutMs)
{
    std::vector<KnownNetwork> known = knownNetworks();
    if (known.empty()) {
        failed(_("No saved networks"));
        return Result::NotFound;
    }
    // With one network known, the scan would only delay joining it.
    std::vector<Network> candidates;
    lastFailure.clear(); // so a failed scan's reason stands
    if (known.size() == 1) candidates.push_back({known[0].ssid, 0, 0, false});
    else
        for (const Network &seen : scan())
            if (std::any_of(known.begin(), known.end(), [&](const KnownNetwork &k) { return k.ssid == seen.ssid; }))
                candidates.push_back(seen);
    if (candidates.empty()) {
        if (lastFailure.empty()) failed(_("No saved network in range"));
        return Result::NotFound;
    }
    // The strongest first; the first failure is the one reported.
    Result first = Result::NotFound;
    for (size_t i = 0; i < candidates.size(); i++) {
        const KnownNetwork &k = *std::find_if(known.begin(), known.end(), [&](const KnownNetwork &k) { return k.ssid == candidates[i].ssid; });
        Result result = connect(k.ssid, k.password, candidates[i].channel, timeoutMs);
        if (result == Result::Connected) {
            network = k.ssid;
            saveNetwork(k.ssid, k.password);
            return result;
        }
        if (i == 0) {
            network = k.ssid;
            first = result;
        }
    }
    return first;
}

int Wifi::rssi()
{
    wifi_ap_record_t ap;
    if (!isConnected || esp_wifi_sta_get_ap_info(&ap) != ESP_OK) return 0;
    return ap.rssi;
}

int Wifi::signalLevel(int rssi)
{
    return rssi >= -60 ? 3 : rssi >= -70 ? 2 : rssi >= -80 ? 1 : 0;
}

std::string Wifi::address()
{
    if (!isConnected) return "";
    char text[16];
    snprintf(text, sizeof text, IPSTR, IP2STR(&ip));
    return text;
}

// The clock is saved, in seconds since 1970, whenever it is set, as a lower bound.
static void saveClock(time_t now)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) return;
    nvs_set_i64(nvs, "time", (int64_t)now);
    nvs_commit(nvs);
    nvs_close(nvs);
}

// An SNTP server slot, by name or address, or an empty string when it is unset.
static std::string serverIn(int index)
{
    const char *name = esp_sntp_getservername(index);
    if (name) return name;
    const ip_addr_t *address = esp_sntp_getserver(index);
    if (!address || ip_addr_isany(address)) return "";
    return std::string(ipaddr_ntoa(address)) + " (from DHCP)";
}

bool Wifi::setClock(int timeoutMs, std::string &server)
{
    if (!isConnected || !sntpStarted) return false;
    for (int i = 0; i < CONFIG_LWIP_SNTP_MAX_SERVERS; i++)
        ESP_LOGI(TAG, "NTP server %d: %s", i, serverIn(i).empty() ? "(none)" : serverIn(i).c_str());
    // A server the network offers is tried first, before pool.ntp.org.
    const ip_addr_t *offered = esp_sntp_getserver(1);
    if (!esp_sntp_getservername(1) && offered && !ip_addr_isany(offered)) {
        ip_addr_t address = *offered;
        esp_sntp_setserver(0, &address);
        esp_sntp_setservername(1, "pool.ntp.org");
        esp_sntp_restart();
    }
    // The first request goes out as the address arrives, often before the server's MAC
    // address is known, and is lost; lwIP waits 15 seconds before trying again. Ask again
    // every 3 seconds instead.
    bool set = false;
    for (int waited = 0; !set && waited < timeoutMs; waited += 3000) {
        set = esp_netif_sntp_sync_wait(pdMS_TO_TICKS(std::min(3000, timeoutMs - waited))) == ESP_OK;
        if (!set) esp_sntp_restart();
    }
    if (!set) {
        ESP_LOGW(TAG, "No NTP server answered");
        return false;
    }
    // The server that answered is the one SNTP has heard from.
    server = serverIn(0);
    for (int i = 0; i < CONFIG_LWIP_SNTP_MAX_SERVERS; i++)
        if (esp_sntp_getreachability(i)) {
            server = serverIn(i);
            break;
        }
    markClockKnown();
    time_t now = time(nullptr);
    saveClock(now);
    char text[32];
    strftime(text, sizeof text, "%Y-%m-%d %H:%M:%S", gmtime(&now));
    ESP_LOGI(TAG, "The clock is set by %s: %s UTC", server.c_str(), text);
    lastClockSource = server;
    return true;
}

std::string Wifi::clockSource()
{
    return lastClockSource;
}

void Wifi::setClockFromComputer(time_t seconds, const std::string &zone)
{
    struct timeval now = {seconds, 0};
    settimeofday(&now, nullptr);
    markClockKnown();
    saveClock(seconds);
    lastClockSource = "the computer";
    if (!zone.empty()) {
        nvs_handle_t nvs;
        if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) == ESP_OK) {
            nvs_set_str(nvs, "zone", zone.c_str());
            nvs_commit(nvs);
            nvs_close(nvs);
        }
    }
    char text[32];
    strftime(text, sizeof text, "%Y-%m-%d %H:%M:%S", gmtime(&seconds));
    ESP_LOGI(TAG, "The clock is set by the computer: %s UTC%s%s", text, zone.empty() ? "" : ", time zone ", zone.c_str());
}

std::string Wifi::failure()
{
    return lastFailure;
}

void Wifi::clearFailure()
{
    lastFailure.clear();
}

bool Wifi::clockKnown()
{
    return ::clockKnown;
}

void Wifi::restoreClock()
{
    esp_reset_reason_t reason = esp_reset_reason();
    if (reason == ESP_RST_POWERON || reason == ESP_RST_BROWNOUT || reason == ESP_RST_UNKNOWN) clockMark = 0;
    ::clockKnown = clockMark == CLOCK_KNOWN && time(nullptr) >= 1700000000;
    ESP_LOGI(TAG, "The clock is %s", ::clockKnown ? "kept from before the reset" : "not known since the device was off");
    nvs_handle_t nvs;
    int64_t saved = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) return;
    nvs_get_i64(nvs, "time", &saved);
    nvs_close(nvs);
    if (saved > time(nullptr)) {
        struct timeval tv = {(time_t)saved, 0};
        settimeofday(&tv, nullptr);
    }
}

// The network last joined, from NVS, which needs no card.
static bool nvsNetwork(std::string &ssid, std::string &password)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) return false;
    char buffer[65];
    size_t length = sizeof buffer;
    bool found = nvs_get_str(nvs, "ssid", buffer, &length) == ESP_OK;
    if (found) {
        ssid = buffer;
        length = sizeof buffer;
        password = nvs_get_str(nvs, "password", buffer, &length) == ESP_OK ? buffer : "";
    }
    nvs_close(nvs);
    return found;
}

static void setNvsNetwork(const std::string *ssid, const std::string *password)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) return;
    if (ssid) {
        nvs_set_str(nvs, "ssid", ssid->c_str());
        nvs_set_str(nvs, "password", password->c_str());
    }
    else {
        nvs_erase_key(nvs, "ssid");
        nvs_erase_key(nvs, "password");
    }
    nvs_commit(nvs);
    nvs_close(nvs);
}

// The list on the card: [{"ssid": ..., "password": ...}, ...], most recently joined first.
static bool readNetworks(std::vector<Wifi::KnownNetwork> &networks)
{
    FILE *f = fopen(NETWORKS_PATH, "r");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    if (!f) return false;
    std::string text;
    char buffer[512];
    for (size_t n; (n = fread(buffer, 1, sizeof buffer, f)) > 0;) text.append(buffer, n);
    Memory::released(f, fclose);
    cJSON *root = cJSON_Parse(text.c_str());
    auto unwind_root = Memory::onUnwind([&] { if (root) cJSON_Delete(root); });
    if (!cJSON_IsArray(root)) {
        ESP_LOGE(TAG, "%s is not a list of networks", NETWORKS_PATH);
        Memory::released(root, cJSON_Delete);
        return false;
    }
    cJSON *entry;
    cJSON_ArrayForEach(entry, root) {
        const char *ssid = cJSON_GetStringValue(cJSON_GetObjectItem(entry, "ssid"));
        const char *password = cJSON_GetStringValue(cJSON_GetObjectItem(entry, "password"));
        if (ssid && *ssid) networks.push_back({ssid, password ? password : ""});
    }
    Memory::released(root, cJSON_Delete);
    return true;
}

// Written to a temporary file, then renamed, so a power cut leaves the old list or the new.
static void writeNetworks(const std::vector<Wifi::KnownNetwork> &networks)
{
    cJSON *root = cJSON_CreateArray();
    for (const Wifi::KnownNetwork &network : networks) {
        cJSON *entry = cJSON_CreateObject();
        cJSON_AddStringToObject(entry, "ssid", network.ssid.c_str());
        cJSON_AddStringToObject(entry, "password", network.password.c_str());
        cJSON_AddItemToArray(root, entry);
    }
    char *text = cJSON_Print(root);
    cJSON_Delete(root);
    if (!text) return;
    mkdir("/sdcard/book_data", 0777);
    std::string temp = std::string(NETWORKS_PATH) + ".tmp";
    FILE *f = fopen(temp.c_str(), "w");
    auto unwind_f = Memory::onUnwind([&] { if (f) fclose(f); });
    bool ok = f && fputs(text, f) >= 0 && fputc('\n', f) != EOF;
    ok = f && Memory::released(f, fclose) == 0 && ok;
    cJSON_free(text);
    unlink(NETWORKS_PATH);
    if (!ok || rename(temp.c_str(), NETWORKS_PATH) != 0) {
        ESP_LOGE(TAG, "Could not write %s", NETWORKS_PATH);
        unlink(temp.c_str());
    }
}

// The card's list, with the network NVS holds first: it was the last joined, even if the
// card was elsewhere then.
std::vector<Wifi::KnownNetwork> Wifi::knownNetworks()
{
    std::vector<KnownNetwork> networks;
    readNetworks(networks);
    KnownNetwork last;
    if (nvsNetwork(last.ssid, last.password)) {
        networks.erase(std::remove_if(networks.begin(), networks.end(), [&](const KnownNetwork &k) { return k.ssid == last.ssid; }),
                       networks.end());
        networks.insert(networks.begin(), last);
    }
    return networks;
}

bool Wifi::savedNetwork(std::string &ssid, std::string &password)
{
    return nvsNetwork(ssid, password);
}

bool Wifi::knownPassword(const std::string &ssid, std::string &password)
{
    for (const KnownNetwork &network : knownNetworks())
        if (network.ssid == ssid) {
            password = network.password;
            return true;
        }
    return false;
}

void Wifi::saveNetwork(const std::string &ssid, const std::string &password)
{
    std::vector<KnownNetwork> networks = knownNetworks();
    networks.erase(std::remove_if(networks.begin(), networks.end(), [&](const KnownNetwork &k) { return k.ssid == ssid; }),
                   networks.end());
    networks.insert(networks.begin(), {ssid, password});
    setNvsNetwork(&ssid, &password);
    writeNetworks(networks);
}

void Wifi::forgetNetwork(const std::string &ssid)
{
    std::vector<KnownNetwork> networks = knownNetworks();
    if (networks.empty()) return;
    bool last = networks[0].ssid == ssid;
    networks.erase(std::remove_if(networks.begin(), networks.end(), [&](const KnownNetwork &k) { return k.ssid == ssid; }),
                   networks.end());
    if (last) {
        setOnline(false);
        if (networks.empty()) setNvsNetwork(nullptr, nullptr);
        else setNvsNetwork(&networks[0].ssid, &networks[0].password);
    }
    writeNetworks(networks);
}

// A host name from the reader's name for the device: lowercase letters and digits, with a
// hyphen for each run of anything else, as DNS names allow.
static std::string hostNameFor(const std::string &name)
{
    std::string host;
    for (unsigned char c : name) {
        if (isalnum(c) && c < 0x80) host += (char)tolower(c);
        else if (!host.empty() && host.back() != '-') host += '-';
    }
    while (!host.empty() && host.back() == '-') host.pop_back();
    return host.substr(0, MDNS_NAME_BUF_LEN - 1);
}

static void claimHostName(const std::string &name, const std::string &instance)
{
    hostName = name;
    mdns_hostname_set(name.c_str());
    mdns_instance_name_set(instance.c_str());
    nameCheckedAt = esp_timer_get_time();
    ESP_LOGI(TAG, "Announced as %s.local (%s)", name.c_str(), instance.c_str());
}

// Whether another device answers to a name; a responder answers a query for its own name
// within 120 ms (RFC 6762, section 6).
static bool nameTaken(const std::string &name)
{
    esp_ip4_addr_t other = {};
    return mdns_query_a(name.c_str(), 300, &other) == ESP_OK && other.addr != ip.addr;
}

// The device answers to the name the reader gave it, as given, or else to diptyx.local, or
// diptyx-2, diptyx-3, and so on, the first no other device answers to. mDNS's own probing
// is not relied on: ESP-IDF's settles a conflict by comparing addresses, as for two devices
// probing at once, so it can share a name another device already holds.
static void claimName()
{
    std::string given = Wifi::deviceName();
    if (!hostNameFor(given).empty()) {
        claimHostName(hostNameFor(given), given);
        return;
    }
    std::string name = "diptyx";
    for (int n = 2; nameTaken(name) && n < 100; n++) name = "diptyx-" + std::to_string(n);
    claimHostName(name, name == "diptyx" ? "Diptyx e-reader" : "Diptyx e-reader (" + name.substr(7) + ")");
}

bool Wifi::mdnsAcquire()
{
    if (mdnsUsers == 0) {
        if (mdns_init() != ESP_OK) return false;
        claimName();
    }
    mdnsUsers++;
    return true;
}

// Notice when mDNS has renamed the device, checking once a second.
bool Wifi::mdnsPoll()
{
    if (!mdnsUsers || esp_timer_get_time() - nameCheckedAt < 1000000) return false;
    nameCheckedAt = esp_timer_get_time();
    char name[MDNS_NAME_BUF_LEN];
    if (mdns_hostname_get(name) != ESP_OK || hostName == name) return false;
    ESP_LOGI(TAG, "%s.local is taken; mDNS renamed the device %s.local", hostName.c_str(), name);
    hostName = name;
    return true;
}

std::string Wifi::deviceName()
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) return "";
    char buffer[MDNS_NAME_BUF_LEN];
    size_t length = sizeof buffer;
    std::string name = nvs_get_str(nvs, "name", buffer, &length) == ESP_OK ? buffer : "";
    nvs_close(nvs);
    return name;
}

void Wifi::setDeviceName(const std::string &name)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) return;
    if (hostNameFor(name).empty()) nvs_erase_key(nvs, "name");
    else nvs_set_str(nvs, "name", name.substr(0, MDNS_NAME_BUF_LEN - 1).c_str());
    nvs_commit(nvs);
    nvs_close(nvs);
    if (mdnsUsers) claimName();
}

// The password is kept in RAM once read, as the web server asks for it on every request from
// a task whose stack is in PSRAM, which must not read the flash. WebServer::start reads it
// first, from the main loop.
static std::mutex accessLock;
static std::string accessCached;
static bool accessKnown = false;

std::string Wifi::accessPassword()
{
    std::lock_guard<std::mutex> guard(accessLock);
    if (!accessKnown) {
        nvs_handle_t nvs;
        if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) == ESP_OK) {
            char buffer[65];
            size_t length = sizeof buffer;
            accessCached = nvs_get_str(nvs, "access", buffer, &length) == ESP_OK ? buffer : "";
            nvs_close(nvs);
        }
        accessKnown = true;
    }
    return accessCached;
}

void Wifi::setAccessPassword(const std::string &password)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) return;
    if (password.empty()) nvs_erase_key(nvs, "access");
    else nvs_set_str(nvs, "access", password.substr(0, 64).c_str());
    nvs_commit(nvs);
    nvs_close(nvs);
    std::lock_guard<std::mutex> guard(accessLock);
    accessCached = password.substr(0, 64);
    accessKnown = true;
}

// While mDNS runs, the name it answers to; otherwise the name it would claim.
std::string Wifi::hostname()
{
    if (mdnsUsers) return hostName;
    std::string given = hostNameFor(deviceName());
    return given.empty() ? "diptyx" : given;
}

void Wifi::mdnsRelease()
{
    if (mdnsUsers > 0 && --mdnsUsers == 0) mdns_free();
}
