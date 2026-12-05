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

    // Get url, passing the body to sink as it arrives; sink returns false to stop.
    Response get(const std::string &url, const std::function<bool(const char *, size_t)> &sink, int timeoutMs = 30000,
                 const Progress &progress = nullptr, const Credentials *credentials = nullptr);
    // Get url into text, up to limit bytes.
    Response getText(const std::string &url, std::string &text, size_t limit = 4 << 20, const Progress &progress = nullptr,
                     const Credentials *credentials = nullptr);
}
