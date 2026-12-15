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
#include <stdint.h>
#include <functional>
#include <string>

// HTTP and HTTPS requests over Wi-Fi, which must be connected. Servers are checked against
// ESP-IDF's bundle of certificate authorities, which needs the clock set. Redirects are
// followed, and bodies are passed on in pieces as they arrive, so a large download needs
// little memory.
namespace Http {
    struct Response {
        int status = 0;          // the HTTP status, or 0 when no response arrived
        std::string error;       // why the request failed, or empty
        std::string type;        // the body's media type
        std::string url;         // the address answered, after redirects
        int64_t length = -1;     // the body's length when the server gave it
        int64_t received = 0;    // bytes passed to the sink
        std::string scheme;      // how the server asked for a login ("Basic" or "Digest"), if it did
        bool ok() const { return error.empty() && status >= 200 && status < 300; }
    };

    // How much of a body has arrived, and its length, or -1 when the server did not say.
    using Progress = std::function<void(int64_t received, int64_t length)>;

    // A login, given when a server asks for one (status 401), by HTTP Basic or Digest
    // authentication, as the server's challenge says, and the scheme the server accepted it
    // by before, if any. A Basic challenge over plain HTTP, which would send the password
    // readably, is answered only when the login was accepted by Basic before; a server
    // that took it by Digest, as calibre does over HTTP, and asks for Basic now may not be
    // the same server. Such a refusal is the response's error.
    struct Credentials {
        std::string user, password, scheme;
    };

    // Reads the body: fills buffer with up to size bytes and returns how many, 0 at its end,
    // or -1 when the connection failed (the response's error says how).
    using Read = std::function<long(char *buffer, size_t size)>;
    // Get url, letting pull read the body itself as it needs it, once the response's headers
    // (and its address, after redirects) are known; pull returns false to stop.
    Response getPulled(const std::string &url, const std::function<bool(const Read &read, const Response &response)> &pull,
                       int timeoutMs = 30000, const Progress &progress = nullptr, const Credentials *credentials = nullptr);
    // Get url, passing the body to sink as it arrives; sink returns false to stop.
    Response get(const std::string &url, const std::function<bool(const char *, size_t)> &sink, int timeoutMs = 30000,
                 const Progress &progress = nullptr, const Credentials *credentials = nullptr);
    // Get url into text, up to limit bytes.
    Response getText(const std::string &url, std::string &text, size_t limit = 4 << 20, const Progress &progress = nullptr,
                     const Credentials *credentials = nullptr);
}
