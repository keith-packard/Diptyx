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
#include "http.h"
#include <algorithm>
#include <climits>
#include <string.h>
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "http_parser.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "opds.h"
#include <strings.h>

static const char *TAG = "HTTP";
static const size_t CHUNK = 8192; // bytes read at a time, in PSRAM
static const int REDIRECTS = 10;

// Response headers are seen only through the client's events; esp_http_client_get_header
// reads the request's.
struct Headers {
    std::string type, location, authenticate;
};

static esp_err_t onEventBody(esp_http_client_event_t *event);
// Called from C, so nothing may be thrown back into it.
static esp_err_t onEvent(esp_http_client_event_t *event) noexcept
{
    return Memory::guarded("httpEvent", (esp_err_t)(ESP_FAIL), [&] { return onEventBody(event); });
}

static esp_err_t onEventBody(esp_http_client_event_t *event)
{
    if (event->event_id != HTTP_EVENT_ON_HEADER || !event->user_data) return ESP_OK;
    Headers *headers = (Headers *)event->user_data;
    if (strcasecmp(event->header_key, "Content-Type") == 0) headers->type = event->header_value;
    else if (strcasecmp(event->header_key, "Location") == 0) headers->location = event->header_value;
    else if (strcasecmp(event->header_key, "WWW-Authenticate") == 0 && headers->authenticate.empty())
        headers->authenticate = event->header_value;
    return ESP_OK;
}

Http::Response Http::get(const std::string &url, const std::function<bool(const char *, size_t)> &sink, int timeoutMs,
                         const Progress &progress, const Credentials *credentials)
{
    char *buffer = (char *)Memory::allocate(CHUNK, MALLOC_CAP_SPIRAM);
    auto freeBuffer = Memory::onUnwind([&] { free(buffer); });
    if (!buffer) {
        Response response;
        response.url = url;
        response.error = "Out of memory";
        return response;
    }
    Response response = getPulled(url, [&](const Read &read, const Response &) {
        for (long n; (n = read(buffer, CHUNK)) > 0;)
            if (!sink(buffer, n)) return false;
        return true;
    }, timeoutMs, progress, credentials);
    free(buffer);
    return response;
}

Http::Response Http::getPulled(const std::string &url, const std::function<bool(const Read &, const Response &)> &pull,
                               int timeoutMs, const Progress &progress, const Credentials *credentials)
{
    Response response;
    response.url = url;
    esp_http_client_config_t config = {};
    config.url = url.c_str();
    config.timeout_ms = timeoutMs;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.user_agent = "Diptyx";
    config.buffer_size = 4096;
    config.buffer_size_tx = 2048;
    Headers headers;
    config.event_handler = onEvent;
    config.user_data = &headers;
    // An address the client cannot parse fails its init as running out of memory does; it
    // is told apart first, so a mistyped catalog address does not say memory ran out.
    http_parser_url parsed;
    http_parser_url_init(&parsed);
    if (http_parser_parse_url(url.c_str(), url.size(), 0, &parsed) != 0 || !(parsed.field_set & (1 << UF_HOST))) {
        response.error = "That is not a web address";
        return response;
    }
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        response.error = "Out of memory";
        return response;
    }
    // Should reading the body throw (a feed made as it arrives, out of memory), the client
    // and the radio's power saving are put back as on the usual path.
    auto unwindClient = Memory::onUnwind([&] {
        esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
    });
    char drain[256];   // for the bodies of redirects and login challenges, which are dropped
    // The radio's power saving sleeps between beacons, holding each burst of the transfer
    // back; it is off while the request runs.
    esp_wifi_set_ps(WIFI_PS_NONE);
    // Each redirect, and a server's request for the login, is followed by hand, as the
    // client follows them only in its non-streaming perform().
    bool authorized = false;
    for (int hop = 0;; hop++) {
        headers = Headers();
        esp_err_t err = esp_http_client_open(client, 0);
        if (err != ESP_OK) {
            response.error = std::string("Cannot connect: ") + esp_err_to_name(err);
            break;
        }
        response.length = esp_http_client_fetch_headers(client);
        response.status = esp_http_client_get_status_code(client);
        bool redirect = response.status == 301 || response.status == 302 || response.status == 303 ||
                        response.status == 307 || response.status == 308;
        if (redirect && hop < REDIRECTS && !headers.location.empty()) {
            // The body of a redirect is read and dropped, so the connection can be reused.
            while (esp_http_client_read(client, drain, sizeof drain) > 0) {}
            esp_http_client_close(client);
            response.url = Opds::resolve(response.url, headers.location);
            ESP_LOGI(TAG, "redirected to %s", response.url.c_str());
            if (esp_http_client_set_url(client, response.url.c_str()) != ESP_OK) {
                response.error = "Cannot follow the redirect";
                break;
            }
            continue;
        }
        if (response.status == 401) {
            const std::string &challenge = headers.authenticate;
            response.scheme = strncasecmp(challenge.c_str(), "Digest", 6) == 0 ? "Digest"
                            : strncasecmp(challenge.c_str(), "Basic", 5) == 0 ? "Basic" : "";
        }
        if (response.status == 401 && credentials && !authorized && response.scheme == "Basic" &&
            strncasecmp(response.url.c_str(), "http:", 5) == 0 && !credentials->scheme.empty() && credentials->scheme != "Basic") {
            response.error = "It asks for the password unencrypted, which it did not before, so it was not sent";
            break;
        }
        if (response.status == 401 && credentials && !authorized) {
            // The challenge the server gave, Basic or Digest, chooses how the login is sent;
            // the client reads it only before the body is read.
            esp_http_client_set_username(client, credentials->user.c_str());
            esp_http_client_set_password(client, credentials->password.c_str());
            esp_http_client_add_auth(client);
            while (esp_http_client_read(client, drain, sizeof drain) > 0) {}
            esp_http_client_close(client);
            authorized = true;
            continue;
        }
        response.type = headers.type;
        if (response.status < 200 || response.status >= 300) break;
        bool ended = false;
        Read read = [&](char *out, size_t size) -> long {
            if (ended) return 0;
            int n = esp_http_client_read(client, out, (int)std::min<size_t>(size, INT32_MAX));
            if (n < 0) {
                response.error = "The connection failed";
                ended = true;
                return -1;
            }
            if (n == 0) {
                if (!esp_http_client_is_complete_data_received(client) && response.length > 0)
                    response.error = "The connection closed early";
                ended = true;
                return response.error.empty() ? 0 : -1;
            }
            response.received += n;
            if (progress) progress(response.received, response.length > 0 ? response.length : -1);
            return n;
        };
        if (!pull(read, response) && response.error.empty()) response.error = "Stopped";
        break;
    }
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    ESP_LOGI(TAG, "%s: %d, %lld bytes%s%s", response.url.c_str(), response.status, (long long)response.received,
             response.error.empty() ? "" : ", ", response.error.c_str());
    return response;
}

Http::Response Http::getText(const std::string &url, std::string &text, size_t limit, const Progress &progress,
                             const Credentials *credentials)
{
    text.clear();
    Response response = get(url, [&](const char *data, size_t length) {
        if (text.size() + length > limit) return false;
        text.append(data, length);
        return true;
    }, 30000, progress, credentials);
    if (response.error == "Stopped") response.error = "The response is too large";
    return response;
}
