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
// The simulator's HTTP on Windows: WinHTTP, which follows redirects, speaks TLS by the
// system's certificates, and answers Basic and Digest logins, as libcurl does elsewhere.
#ifdef _WIN32
#include "http.h"

#include <windows.h>
#include <winhttp.h>
#include <string>
#include <vector>

namespace {
std::wstring wide(const std::string &text)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    std::wstring out(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, out.data(), n);
    return out;
}

std::string narrow(const std::wstring &text)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string out(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring header(HINTERNET request, DWORD what)
{
    DWORD size = 0;
    WinHttpQueryHeaders(request, what, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &size, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0) return L"";
    std::wstring value(size / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(request, what, WINHTTP_HEADER_NAME_BY_INDEX, value.data(), &size, WINHTTP_NO_HEADER_INDEX)) return L"";
    value.resize(size / sizeof(wchar_t));
    return value;
}

std::string lastError(const char *what)
{
    return std::string(what) + " failed (" + std::to_string(GetLastError()) + ")";
}
} // namespace

namespace Http {
Response get(const std::string &url, const std::function<bool(const char *, size_t)> &sink, int timeoutMs,
             const Progress &progress, const Credentials *credentials)
{
    Response response;
    response.url = url;
    std::wstring address = wide(url);
    URL_COMPONENTS parts = {};
    parts.dwStructSize = sizeof parts;
    wchar_t host[256], path[4096];
    parts.lpszHostName = host;
    parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = 4096;
    parts.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(address.c_str(), 0, 0, &parts)) {
        response.error = "not an address: " + url;
        return response;
    }
    std::wstring object = std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) +
                          (parts.lpszExtraInfo ? std::wstring(parts.lpszExtraInfo, parts.dwExtraInfoLength) : L"");
    HINTERNET session = WinHttpOpen(L"Duodecimo simulator", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET connection = session ? WinHttpConnect(session, std::wstring(host, parts.dwHostNameLength).c_str(), parts.nPort, 0) : nullptr;
    HINTERNET request = connection ? WinHttpOpenRequest(connection, L"GET", object.c_str(), nullptr, WINHTTP_NO_REFERER,
                                                        WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                        parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                                   : nullptr;
    auto close = [&] {
        if (request) WinHttpCloseHandle(request);
        if (connection) WinHttpCloseHandle(connection);
        if (session) WinHttpCloseHandle(session);
    };
    if (!request) {
        response.error = lastError("WinHTTP");
        close();
        return response;
    }
    WinHttpSetTimeouts(request, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
    // A login is given when the server asks, by the scheme it asks for (Digest before Basic).
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(request, nullptr)) {
            response.error = lastError("the request");
            close();
            return response;
        }
        DWORD status = 0, size = sizeof status;
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &size, WINHTTP_NO_HEADER_INDEX);
        response.status = (int)status;
        if (status != 401) break;
        std::wstring asked = header(request, WINHTTP_QUERY_WWW_AUTHENTICATE);
        response.scheme = narrow(asked.substr(0, asked.find(L' ')));
        DWORD schemes = 0, first = 0, target = 0;
        if (attempt > 0 || !credentials || credentials->user.empty() ||
            !WinHttpQueryAuthSchemes(request, &schemes, &first, &target))
            break;
        DWORD scheme = schemes & WINHTTP_AUTH_SCHEME_DIGEST ? WINHTTP_AUTH_SCHEME_DIGEST : WINHTTP_AUTH_SCHEME_BASIC;
        WinHttpSetCredentials(request, target, scheme, wide(credentials->user).c_str(), wide(credentials->password).c_str(), nullptr);
    }
    response.type = narrow(header(request, WINHTTP_QUERY_CONTENT_TYPE));
    std::wstring length = header(request, WINHTTP_QUERY_CONTENT_LENGTH);
    response.length = length.empty() ? -1 : _wtoi64(length.c_str());
    DWORD urlSize = 0;
    WinHttpQueryOption(request, WINHTTP_OPTION_URL, nullptr, &urlSize);
    if (urlSize) {
        std::wstring answered(urlSize / sizeof(wchar_t), L'\0');
        if (WinHttpQueryOption(request, WINHTTP_OPTION_URL, answered.data(), &urlSize)) {
            answered.resize(wcslen(answered.c_str()));
            response.url = narrow(answered);
        }
    }
    std::vector<char> buffer(16384);
    for (;;) {
        DWORD got = 0;
        if (!WinHttpReadData(request, buffer.data(), (DWORD)buffer.size(), &got)) {
            response.error = lastError("reading");
            break;
        }
        if (got == 0) break;
        response.received += got;
        if (progress) progress(response.received, response.length);
        if (!sink(buffer.data(), got)) break;
    }
    close();
    return response;
}
} // namespace Http
#endif
