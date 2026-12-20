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
#include "webServer.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <map>
#include <mutex>
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_rom_md5.h"
#include "esp_timer.h"
#include "hash.h"
#include "mdns.h"
#include "wifi.h"

static const char *TAG = "WEB";
// The page's icon, diptyx.dev's (www.diptyx.dev/images/logo_ico.png).
extern const uint8_t favicon_start[] asm("_binary_favicon_png_start");
extern const uint8_t favicon_end[] asm("_binary_favicon_png_end");
static const char *ROOT = "/sdcard";
static const size_t CHUNK = 16384; // bytes read from the network, or the card, at a time

static httpd_handle_t server = nullptr;
static std::mutex lock;  // guards the members below, shared with the main loop
static std::vector<WebServer::Change> changes;
static std::string protectedPath;
static std::string library = "{}";
static volatile int64_t lastRequestTime = 0;

// The page: the library, grouped as the menu groups it, and the folders and files of the
// card, with a place to drop files to upload into the folder shown.
static const char PAGE[] = R"html(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>Diptyx</title>
<link rel="icon" type="image/png" href="/favicon.png">
<style>
body { font: 16px/1.4 system-ui, sans-serif; margin: 1em; color: #111; background: #fff; }
#filesView, #fontsView, #drop, #status { max-width: 48em; }
#groups { column-width: 20em; column-gap: 2em; } #groups details { break-inside: avoid; }
h1 { font-size: 1.4em; margin-bottom: .3em; } nav button { font: inherit; padding: .2em .8em; }
nav button.on { font-weight: bold; } table { width: 100%; border-collapse: collapse; }
td { padding: .3em .4em; border-bottom: 1px solid #ddd; vertical-align: top; } td.size { text-align: right; white-space: nowrap; color: #555; }
a { color: #0645ad; text-decoration: none; } button { font: inherit; } .by { color: #555; font-size: .9em; }
summary { padding: .3em 0; cursor: pointer; } details > table { margin: 0 0 .5em 1.2em; width: calc(100% - 1.2em); }
#drop { border: 2px dashed #999; padding: 1.2em; text-align: center; margin: 1em 0; }
#drop.over { background: #eef; } #status { min-height: 1.4em; } #bar { width: 100%; max-width: 48em; }
.pick { display: flex; gap: .6em; margin: .6em 0; cursor: pointer; } .pick strong, .pick .muted { display: block; }
.muted { color: #555; font-size: .9em; } .pick pre { max-height: 15em; overflow: auto; white-space: pre-wrap; font-size: .8em; }
</style></head><body>
<h1>Diptyx</h1>
<nav><button id="libraryTab" class="on">Library</button> <button id="filesTab">Files</button> <button id="fontsTab">Fonts and hyphenation</button></nav>
<div id="drop">Drop books or fonts here to send them to <span id="target">the card</span> (fonts go in the fonts folder), or <input type="file" id="files" multiple></div>
<div id="status"></div>
<progress id="bar" max="1" value="0" hidden></progress>
<section id="libraryView">
<p><label>Sort by <select id="sort"><option value="author">Author</option><option value="folder">Folder</option><option value="title">Title</option></select></label></p>
<div id="groups"></div>
</section>
<section id="filesView" hidden>
<div id="path"></div>
<p><button id="mkdir">New folder</button></p>
<table id="list"></table>
</section>
<section id="fontsView" hidden>
<p>Install collections of free fonts, and hyphenation for 81 languages (US and British English
are built in), on the card. This browser downloads them from the Diptyx's site, so it needs the
internet, and sends them to the card's fonts and hyphenation folders. The Diptyx adds new fonts a
few seconds after they arrive, while it shows its menus, and uses new hyphenation from the next
book it opens.</p>
<div id="collections"><p class="muted">Loading the collections…</p></div>
<p><button id="installFonts" disabled>Install the fonts</button></p>
</section>
<script>
let dir = "/", library = null;
const $ = id => document.getElementById(id);
const join = (d, n) => (d.endsWith("/") ? d : d + "/") + n;
const base = p => p.slice(p.lastIndexOf("/") + 1);
function esc(s) { return s.replace(/[&<>"]/g, c => ({"&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;"})[c]); }
function size(n) { return n < 1024 ? n + " B" : n < 1048576 ? (n / 1024).toFixed(0) + " KB" : (n / 1048576).toFixed(1) + " MB"; }
// Each file downloads under its own name.
function fileLink(path, text) {
  return '<a href="/api/file?path=' + encodeURIComponent(path) + '" download="' + esc(base(path)) + '">' + esc(text) + "</a>";
}
function deleteButton(path) { return '<button data-delete="' + encodeURIComponent(path) + '">Delete</button>'; }
function bookRows(books, showAuthor) {
  return "<table>" + books.map(b => "<tr><td>" + fileLink(b.path, b.title) +
    (showAuthor ? '<div class="by">' + esc(b.author) + "</div>" : "") + "</td><td>" + deleteButton(b.path) + "</td></tr>").join("") + "</table>";
}
function group(name, books, showAuthor, open) {
  return "<details" + (open ? " open" : "") + '><summary data-name="' + esc(name) + '">' + esc(name) + ' <span class="by">(' + books.length + ")</span></summary>" +
         bookRows(books, showAuthor) + "</details>";
}
// The library as the Diptyx's menu shows it: the favorites, then the groups of the chosen
// sort, each holding its books by title.
function showLibrary() {
  const sort = $("sort").value, open = new Set([...document.querySelectorAll("#groups details[open] summary")].map(s => s.dataset.name));
  let html = library.favorites.length ? group("Favorite Books", library.favorites, true, open.has("Favorite Books")) : "";
  html += library[sort].map(g => group(g.name, g.books, sort != "author", open.has(g.name))).join("");
  $("groups").innerHTML = html;
}
async function loadLibrary() {
  const r = await fetch("/api/library");
  const first = !library;
  library = await r.json();
  if (first && library.sort) $("sort").value = library.sort;
  showLibrary();
}
async function showFiles(d) {
  const r = await fetch("/api/list?path=" + encodeURIComponent(d));
  if (!r.ok) { $("status").textContent = await r.text(); return; }
  dir = d;
  $("target").textContent = d == "/" ? "the card" : d;
  const parts = d.split("/").filter(p => p);
  let html = '<a href="#" data-dir="/">SD card</a>', at = "";
  for (const p of parts) { at += "/" + p; html += ' / <a href="#" data-dir="' + encodeURIComponent(at) + '">' + esc(p) + "</a>"; }
  $("path").innerHTML = html;
  const entries = await r.json();
  entries.sort((a, b) => (b.dir - a.dir) || a.name.localeCompare(b.name));
  $("list").innerHTML = entries.map(e => {
    const p = join(d, e.name);
    const name = e.dir ? '<a href="#" data-dir="' + encodeURIComponent(p) + '">' + esc(e.name) + "/</a>" : fileLink(p, e.name);
    return "<tr><td>" + name + '</td><td class="size">' + (e.dir ? "" : size(e.size)) + "</td><td>" + deleteButton(p) + "</td></tr>";
  }).join("");
}
function tab(name) {
  for (const t of ["library", "files", "fonts"]) {
    $(t + "View").hidden = t != name;
    $(t + "Tab").classList.toggle("on", t == name);
  }
  $("drop").hidden = name == "fonts";
  if (name == "files") showFiles(dir);
  else if (name == "fonts") showFonts();
  else { $("target").textContent = dir == "/" ? "the card" : dir; loadLibrary(); }
}
$("libraryTab").onclick = () => tab("library");
$("filesTab").onclick = () => tab("files");
$("fontsTab").onclick = () => tab("fonts");
$("sort").onchange = showLibrary;
// The library changes on the Diptyx a moment after a file arrives or goes.
function refresh() { if ($("filesView").hidden) setTimeout(loadLibrary, 1500); else showFiles(dir); }
document.addEventListener("click", async ev => {
  const t = ev.target;
  if (t.dataset.dir) { ev.preventDefault(); showFiles(decodeURIComponent(t.dataset.dir)); }
  if (t.dataset.delete) {
    const p = decodeURIComponent(t.dataset.delete);
    if (!confirm("Delete " + p + "?")) return;
    const r = await fetch("/api/file?path=" + t.dataset.delete, {method: "DELETE"});
    $("status").textContent = r.ok ? "Deleted " + p : await r.text();
    refresh();
  }
});
// The Diptyx reads fonts from the card's fonts folder, not its subfolders, so fonts always
// go there; it indexes them a few seconds after they arrive, while it shows its menu.
const FONT = /\.(ttf|otf|otb|pfb|pfa)$/i;
// Each file is sent with XMLHttpRequest, as fetch cannot report how much it has sent.
function put(url, body, sent) {
  return new Promise(resolve => {
    const x = new XMLHttpRequest();
    x.open("PUT", url);
    x.upload.onprogress = ev => sent(ev.loaded);
    x.onload = () => resolve({ok: x.status >= 200 && x.status < 300, text: x.responseText});
    x.onerror = () => resolve({ok: false, text: "The connection to the Diptyx was lost."});
    x.send(body);
  });
}
let sending = false;
async function upload(files) {
  if (sending || !files.length) return;
  sending = true; $("files").disabled = true;
  const bar = $("bar"), total = files.reduce((n, f) => n + f.size, 0) || 1;
  bar.value = 0; bar.hidden = false;
  let fonts = 0, folderMade = false, done = 0, failed = "";
  for (const [i, f] of files.entries()) {
    const font = FONT.test(f.name), to = font ? "/fonts" : dir;
    if (to != dir && !folderMade) {
      await fetch("/api/mkdir?path=" + encodeURIComponent(to), {method: "POST"}); // refused when it exists
      folderMade = true;
    }
    $("status").textContent = "Sending " + f.name + " (" + size(f.size) + ")" +
      (files.length > 1 ? ", " + (i + 1) + " of " + files.length : "") + "…";
    const r = await put("/api/file?path=" + encodeURIComponent(join(to, f.name)), f, n => bar.value = (done + n) / total);
    if (!r.ok) { failed = f.name + ": " + r.text; break; }
    done += f.size; bar.value = done / total;
    if (font) fonts++;
  }
  bar.hidden = true; sending = false; $("files").disabled = false; $("files").value = "";
  if (failed) $("status").textContent = failed;
  else {
    let sent = "Sent " + files.length + (files.length == 1 ? " file" : " files");
    if (fonts) sent += ". The Diptyx adds the new fonts a few seconds after they arrive, while it shows its menu.";
    $("status").textContent = sent;
  }
  refresh();
}
$("files").onchange = () => upload([...$("files").files]);
const drop = $("drop");
drop.ondragover = ev => { ev.preventDefault(); drop.classList.add("over"); };
drop.ondragleave = () => drop.classList.remove("over");
drop.ondrop = ev => { ev.preventDefault(); drop.classList.remove("over"); upload([...ev.dataTransfer.files]); };
// The font collections: listed and unpacked by fonts-install.js from the project's site (or
// the copy given as ?site=URL), which this page imports when the Fonts tab first opens, and
// sent to the card as any upload is. The site's own host name, as duodecimo.org redirects.
const SITE = new URLSearchParams(location.search).get("site") || "https://www.duodecimo.org/";
let fontKit = null, collections = null;
function fontsChosen() { $("installFonts").disabled = sending || !collections || !collections.chosen().length; }
async function showFonts() {
  if (collections) return;
  try {
    fontKit = await import(SITE + "fonts-install.js");
    collections = await fontKit.chooser($("collections"), {onChange: fontsChosen});
  } catch (e) {
    $("collections").innerHTML = '<p class="muted">The collections could not be loaded from ' + esc(SITE) +
      " (" + esc(e.message) + "); this browser needs the internet to fetch them.</p>";
  }
}
$("installFonts").onclick = async () => {
  if (sending) return;
  sending = true; $("installFonts").disabled = true; $("files").disabled = true;
  const bar = $("bar"); bar.value = 0; bar.hidden = false;
  const made = new Set();
  const write = async (folder, name, data) => {
    // each folder of the path, from the top: /hyphenation, then /hyphenation/licenses
    const parts = folder.split("/");
    for (let i = 1; i <= parts.length; i++) {
      const d = "/" + parts.slice(0, i).join("/");
      if (!made.has(d)) { await fetch("/api/mkdir?path=" + encodeURIComponent(d), {method: "POST"}); made.add(d); } // refused when it exists
    }
    const r = await put("/api/file?path=" + encodeURIComponent("/" + folder + "/" + name), data, () => {});
    if (!r.ok) throw new Error(name + ": " + r.text);
  };
  try {
    const n = await fontKit.install(collections.chosen(), collections.index, write,
      {status: t => $("status").textContent = t, progress: f => bar.value = f});
    $("status").textContent = "Sent " + n + " files. The Diptyx adds new fonts a few seconds after they arrive, while it shows its menus, and uses new hyphenation from the next book it opens.";
  } catch (e) {
    $("status").textContent = e.message;
  } finally {
    bar.hidden = true; sending = false; $("files").disabled = false; fontsChosen();
  }
};
$("mkdir").onclick = async () => {
  const name = prompt("Folder name");
  if (!name) return;
  const r = await fetch("/api/mkdir?path=" + encodeURIComponent(join(dir, name)), {method: "POST"});
  if (!r.ok) $("status").textContent = await r.text();
  showFiles(dir);
};
loadLibrary();
</script></body></html>
)html";

static bool isBook(const std::string &path)
{
    size_t dot = path.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string extension = path.substr(dot + 1);
    for (char &c : extension) c = tolower((unsigned char)c);
    return extension == "epub" || extension == "cbz" || extension == "txt";
}

// A font in the card's fonts folder itself, where the firmware looks for them.
static bool isFont(const std::string &path)
{
    static const std::string folder = std::string(ROOT) + "/fonts/";
    if (strncasecmp(path.c_str(), folder.c_str(), folder.size()) != 0 || path.find('/', folder.size()) != std::string::npos) return false;
    size_t dot = path.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string extension = path.substr(dot + 1);
    for (char &c : extension) c = tolower((unsigned char)c);
    return extension == "ttf" || extension == "otf" || extension == "otb" || extension == "pfb" || extension == "pfa";
}

static bool fontsChanged = false;

// What the server is doing, for the menu: the latest file it began or finished, by name.
static std::string activity;
static bool activityChanged = false;

// What the server did to a file, shown on the device: a template (_("Sending %s")) and its path.
static void noteActivity(const char *what, const std::string &path)
{
    std::string text = Translation::format(what, {path.substr(path.find_last_of('/') + 1)});
    std::lock_guard<std::mutex> guard(lock);
    activity = text;
    activityChanged = true;
}

static void recordChange(const std::string &path, bool removed)
{
    if (isFont(path)) {
        std::lock_guard<std::mutex> guard(lock);
        fontsChanged = true;
    }
    if (!isBook(path)) return;
    std::lock_guard<std::mutex> guard(lock);
    changes.push_back({path, removed});
}

static esp_err_t fail(httpd_req_t *req, const char *status, const std::string &message)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, message.c_str());
}

static int hex(char c)
{
    return isdigit((unsigned char)c) ? c - '0' : (tolower((unsigned char)c) - 'a' + 10);
}

// The path named by the query's path parameter, on the card. A path is absolute within the
// card, without "." or ".." components, and outside the firmware's data.
static bool requestPath(httpd_req_t *req, std::string &path, std::string &error)
{
    size_t length = httpd_req_get_url_query_len(req);
    std::string query(length + 1, '\0');
    char encoded[1024];
    if (!length || httpd_req_get_url_query_str(req, &query[0], query.size()) != ESP_OK ||
        httpd_query_key_value(query.c_str(), "path", encoded, sizeof encoded) != ESP_OK) {
        error = "No path given";
        return false;
    }
    std::string decoded;
    for (const char *p = encoded; *p; p++) {
        if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
            decoded += (char)(hex(p[1]) * 16 + hex(p[2]));
            p += 2;
        }
        else decoded += *p == '+' ? ' ' : *p;
    }
    if (decoded.empty() || decoded[0] != '/') {
        error = "The path must begin with /";
        return false;
    }
    size_t start = 1;
    bool first = true;
    while (start <= decoded.size()) {
        size_t end = decoded.find('/', start);
        if (end == std::string::npos) end = decoded.size();
        std::string part = decoded.substr(start, end - start);
        if (part == "." || part == ".." || (first && part == "book_data")) {
            error = "That path is not available";
            return false;
        }
        first = false;
        start = end + 1;
    }
    while (decoded.size() > 1 && decoded.back() == '/') decoded.pop_back();
    path = decoded == "/" ? ROOT : ROOT + decoded;
    return true;
}

static bool isProtected(const std::string &path)
{
    std::lock_guard<std::mutex> guard(lock);
    return !protectedPath.empty() && strcasecmp(path.c_str(), protectedPath.c_str()) == 0;
}

static void touch()
{
    lastRequestTime = esp_timer_get_time();
}

// HTTP Digest authentication (RFC 7616), when the device has a password (Wifi::
// accessPassword): every request must carry it, under any user name. The password never
// crosses the network; the browser answers a challenge, a nonce, with a hash of it and the
// request, SHA-256 where it can, else MD5. What is transferred is not encrypted.
static const char *REALM = "Diptyx";
static const int64_t NONCE_LIFETIME_US = 10 * 60 * 1000000LL;
struct Nonce {
    std::string value;
    int64_t issued = 0;
    uint32_t highest = 0; // the highest request count seen with it
    uint64_t seen = 0;    // which of the 64 counts up to the highest were seen, bit 0 the highest
};
static Nonce nonces[8]; // the challenges given most recently, in use by browsers
static size_t nextNonce = 0;
static std::string opaque; // chosen as the server starts

static std::string randomHex(size_t bytes)
{
    std::string out;
    for (size_t i = 0; i < bytes; i++) {
        char digits[3];
        snprintf(digits, sizeof digits, "%02x", (unsigned)(esp_random() & 0xff));
        out += digits;
    }
    return out;
}

static std::string hashHex(bool sha256, const std::string &text)
{
    uint8_t digest[32];
    size_t length = 16;
    if (sha256) {
        Hash::sha256(text.data(), text.size(), digest);
        length = 32;
    }
    else {
        md5_context_t md5;
        esp_rom_md5_init(&md5);
        esp_rom_md5_update(&md5, text.data(), text.size());
        esp_rom_md5_final(digest, &md5);
    }
    std::string out;
    for (size_t i = 0; i < length; i++) {
        char digits[3];
        snprintf(digits, sizeof digits, "%02x", digest[i]);
        out += digits;
    }
    return out;
}

// The parameters of a Digest Authorization header, by name, with quoted values unescaped.
static std::map<std::string, std::string> digestParameters(const char *p)
{
    std::map<std::string, std::string> parameters;
    while (*p) {
        while (*p == ' ' || *p == ',') p++;
        const char *equals = strchr(p, '=');
        if (!equals) break;
        std::string name(p, equals - p), value;
        while (!name.empty() && name.back() == ' ') name.pop_back();
        p = equals + 1;
        if (*p == '"') {
            for (p++; *p && *p != '"'; p++) {
                if (*p == '\\' && p[1]) p++;
                value += *p;
            }
            if (*p) p++;
        }
        else {
            while (*p && *p != ',') value += *p++;
            while (!value.empty() && value.back() == ' ') value.pop_back();
        }
        for (char &c : name) c = tolower((unsigned char)c);
        parameters[name] = value;
    }
    return parameters;
}

// Compares in time that does not depend on where the texts differ.
static bool sameText(const std::string &a, const std::string &b)
{
    unsigned char differ = a.size() != b.size();
    for (size_t i = 0; i < a.size() && i < b.size(); i++) differ |= a[i] ^ b[i];
    return !differ;
}

// Whether the request carries a right answer to a challenge given, counted once. A right
// answer to an expired challenge is stale: the browser answers a new one without asking.
static bool authorized(httpd_req_t *req, const std::string &password, bool &stale)
{
    stale = false;
    size_t length = httpd_req_get_hdr_value_len(req, "Authorization");
    if (!length) return false;
    std::string header(length + 1, '\0');
    if (httpd_req_get_hdr_value_str(req, "Authorization", &header[0], header.size()) != ESP_OK) return false;
    header.resize(length);
    if (strncasecmp(header.c_str(), "Digest ", 7) != 0) return false;
    auto field = digestParameters(header.c_str() + 7);
    const std::string &algorithm = field["algorithm"];
    bool sha256 = strcasecmp(algorithm.c_str(), "SHA-256") == 0;
    if (!sha256 && !algorithm.empty() && strcasecmp(algorithm.c_str(), "MD5") != 0) return false;
    if (field["realm"] != REALM || field["qop"] != "auth" || field["opaque"] != opaque || field["uri"] != req->uri) return false;
    std::string ha1 = hashHex(sha256, field["username"] + ":" + REALM + ":" + password);
    std::string ha2 = hashHex(sha256, std::string(http_method_str((enum http_method)req->method)) + ":" + field["uri"]);
    std::string response = field["response"];
    for (char &c : response) c = tolower((unsigned char)c);
    if (!sameText(response, hashHex(sha256, ha1 + ":" + field["nonce"] + ":" + field["nc"] + ":" + field["cnonce"] + ":auth:" + ha2)))
        return false;
    Nonce *nonce = nullptr;
    for (Nonce &n : nonces)
        if (!n.value.empty() && n.value == field["nonce"]) nonce = &n;
    if (!nonce || esp_timer_get_time() - nonce->issued > NONCE_LIFETIME_US) {
        stale = true;
        return false;
    }
    // Each count is accepted once; browsers send requests in parallel, so counts may arrive
    // out of order, within 64 of the highest.
    uint32_t count = strtoul(field["nc"].c_str(), nullptr, 16);
    if (count == 0) return false;
    if (count > nonce->highest) {
        uint32_t shift = count - nonce->highest;
        nonce->seen = (shift >= 64 ? 0 : nonce->seen << shift) | 1;
        nonce->highest = count;
        return true;
    }
    uint32_t back = nonce->highest - count;
    if (back >= 64 || (nonce->seen >> back & 1)) return false;
    nonce->seen |= 1ULL << back;
    return true;
}

// Challenge the browser with a new nonce, offering SHA-256 first, then MD5, which every
// browser supports. A request with a body is answered before the body is read, and its
// connection closed rather than read to the end (returning ESP_FAIL), so a refused upload
// costs nothing; the browser sends it again with its answer.
static esp_err_t askForPassword(httpd_req_t *req, bool stale)
{
    bool answered = httpd_req_get_hdr_value_len(req, "Authorization") > 0;
    Nonce &nonce = nonces[nextNonce++ % (sizeof nonces / sizeof nonces[0])];
    nonce = {randomHex(16), esp_timer_get_time(), 0, 0};
    std::string common = std::string("realm=\"") + REALM + "\", qop=\"auth\", nonce=\"" + nonce.value + "\", opaque=\"" + opaque +
                         "\"" + (stale ? ", stale=true" : "");
    std::string sha256 = "Digest " + common + ", algorithm=SHA-256", md5 = "Digest " + common + ", algorithm=MD5";
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_hdr(req, "WWW-Authenticate", sha256.c_str());
    httpd_resp_set_hdr(req, "WWW-Authenticate", md5.c_str());
    httpd_resp_set_type(req, "text/plain");
    if (answered && !stale) vTaskDelay(pdMS_TO_TICKS(1000)); // each wrong answer costs a second
    httpd_resp_sendstr(req, "This Diptyx asks for its password.");
    return req->content_len ? ESP_FAIL : ESP_OK;
}

// Every handler is reached through this one, given the handler as its context.
static esp_err_t guardedBody(httpd_req_t *req);
// Called from C, so nothing may be thrown back into it.
static esp_err_t guarded(httpd_req_t *req) noexcept
{
    return Memory::guarded("webServer", (esp_err_t)(ESP_FAIL), [&] { return guardedBody(req); });
}

static esp_err_t guardedBody(httpd_req_t *req)
{
    std::string password = Wifi::accessPassword();
    bool stale = false;
    if (!password.empty() && !authorized(req, password, stale)) return askForPassword(req, stale);
    return reinterpret_cast<esp_err_t (*)(httpd_req_t *)>(req->user_ctx)(req);
}

static esp_err_t getPage(httpd_req_t *req)
{
    touch();
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, PAGE, sizeof PAGE - 1);
}

static esp_err_t getIcon(httpd_req_t *req)
{
    httpd_resp_set_type(req, "image/png");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return httpd_resp_send(req, (const char *)favicon_start, favicon_end - favicon_start);
}

static std::string jsonString(const std::string &text)
{
    std::string out = "\"";
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c < 0x20) { char escape[8]; snprintf(escape, sizeof escape, "\\u%04x", c); out += escape; }
        else out += c;
    }
    return out + "\"";
}

static esp_err_t getList(httpd_req_t *req)
{
    touch();
    std::string path, error;
    if (!requestPath(req, path, error)) return fail(req, "400 Bad Request", error);
    DIR *dir = opendir(path.c_str());
    auto unwind_dir = Memory::onUnwind([&] { if (dir) closedir(dir); });
    if (!dir) return fail(req, "404 Not Found", "No such folder");
    httpd_resp_set_type(req, "application/json");
    std::string out = "[";
    bool root = path == ROOT, first = true;
    struct dirent *entry;
    while ((entry = readdir(dir)) != nullptr) {
        std::string name = entry->d_name;
        if (name == "." || name == ".." || (root && (name == "book_data" || name == "System Volume Information"))) continue;
        std::string full = path + "/" + name;
        struct stat st;
        bool isDir = entry->d_type == DT_DIR;
        long size = 0;
        if (!isDir && stat(full.c_str(), &st) == 0) size = st.st_size;
        if (!first) out += ",";
        first = false;
        out += "{\"name\":" + jsonString(name) + ",\"dir\":" + (isDir ? "true" : "false") + ",\"size\":" + std::to_string(size) + "}";
        // Send the listing in pieces, so a large folder needs little memory.
        if (out.size() > 2048) {
            httpd_resp_send_chunk(req, out.data(), out.size());
            out.clear();
        }
    }
    Memory::released(dir, closedir);
    out += "]";
    httpd_resp_send_chunk(req, out.data(), out.size());
    return httpd_resp_send_chunk(req, nullptr, 0);
}

static esp_err_t getLibrary(httpd_req_t *req)
{
    touch();
    std::string json;
    {
        std::lock_guard<std::mutex> guard(lock);
        json = library;
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, json.data(), json.size());
}

static esp_err_t getFile(httpd_req_t *req)
{
    touch();
    std::string path, error;
    if (!requestPath(req, path, error)) return fail(req, "400 Bad Request", error);
    FILE *file = fopen(path.c_str(), "rb");
    auto unwind_file = Memory::onUnwind([&] { if (file) fclose(file); });
    if (!file) return fail(req, "404 Not Found", "No such file");
    char *buffer = (char *)Memory::allocate(CHUNK, MALLOC_CAP_SPIRAM);
    if (!buffer) { Memory::released(file, fclose); return fail(req, "500 Internal Server Error", "Out of memory"); }
    httpd_resp_set_type(req, "application/octet-stream");
    noteActivity(_("Sending %s"), path);
    // The file is saved under its own name, given in UTF-8, percent-encoded (RFC 6266).
    std::string disposition = "attachment; filename*=UTF-8''";
    for (unsigned char c : path.substr(path.find_last_of('/') + 1)) {
        if (isalnum(c) || strchr("-._~", c)) disposition += c;
        else { char escape[4]; snprintf(escape, sizeof escape, "%%%02X", c); disposition += escape; }
    }
    httpd_resp_set_hdr(req, "Content-Disposition", disposition.c_str());
    size_t length;
    esp_err_t result = ESP_OK;
    while ((length = fread(buffer, 1, CHUNK, file)) > 0) {
        touch();
        if ((result = httpd_resp_send_chunk(req, buffer, length)) != ESP_OK) break;
    }
    Memory::released(file, fclose);
    free(buffer);
    if (result == ESP_OK) result = httpd_resp_send_chunk(req, nullptr, 0);
    noteActivity(result == ESP_OK ? _("Sent %s") : _("Could not send %s"), path);
    return result;
}

// An upload is written beside its destination and renamed once complete, so the library
// never sees part of a file.
static esp_err_t putFile(httpd_req_t *req)
{
    touch();
    std::string path, error;
    if (!requestPath(req, path, error)) return fail(req, "400 Bad Request", error);
    if (path == ROOT) return fail(req, "400 Bad Request", "No file name given");
    if (isProtected(path)) return fail(req, "409 Conflict", "That book is open on the Diptyx");
    std::string partial = path + ".part";
    noteActivity(_("Receiving %s"), path);
    FILE *file = fopen(partial.c_str(), "wb");
    auto unwind_file = Memory::onUnwind([&] { if (file) fclose(file); });
    if (!file) return fail(req, "500 Internal Server Error", std::string("Cannot create the file: ") + strerror(errno));
    char *buffer = (char *)Memory::allocate(CHUNK, MALLOC_CAP_SPIRAM);
    if (!buffer) { Memory::released(file, fclose); remove(partial.c_str()); return fail(req, "500 Internal Server Error", "Out of memory"); }
    size_t remaining = req->content_len;
    bool ok = true;
    while (remaining > 0) {
        int received = httpd_req_recv(req, buffer, std::min(remaining, CHUNK));
        if (received == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (received <= 0 || fwrite(buffer, 1, received, file) != (size_t)received) { ok = false; break; }
        remaining -= received;
        touch();
    }
    free(buffer);
    if (Memory::released(file, fclose) != 0) ok = false;
    if (!ok) {
        remove(partial.c_str());
        ESP_LOGW(TAG, "Upload of %s failed", path.c_str());
        noteActivity(_("Could not receive %s"), path);
        return fail(req, "500 Internal Server Error", "The upload did not complete; the card may be full");
    }
    struct stat st;
    bool replaced = stat(path.c_str(), &st) == 0;
    if (replaced) remove(path.c_str());
    if (rename(partial.c_str(), path.c_str()) != 0) {
        remove(partial.c_str());
        return fail(req, "500 Internal Server Error", std::string("Cannot rename the file: ") + strerror(errno));
    }
    ESP_LOGI(TAG, "Received %s (%u bytes)%s", path.c_str(), (unsigned)req->content_len, replaced ? ", replacing it" : "");
    noteActivity(_("Received %s"), path);
    recordChange(path, false);
    return httpd_resp_sendstr(req, "OK");
}

static esp_err_t deleteFile(httpd_req_t *req)
{
    touch();
    std::string path, error;
    if (!requestPath(req, path, error)) return fail(req, "400 Bad Request", error);
    if (path == ROOT) return fail(req, "400 Bad Request", "The card itself cannot be deleted");
    if (isProtected(path)) return fail(req, "409 Conflict", "That book is open on the Diptyx");
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return fail(req, "404 Not Found", "No such file");
    if (S_ISDIR(st.st_mode)) {
        if (rmdir(path.c_str()) != 0) return fail(req, "409 Conflict", "Only an empty folder can be deleted");
    }
    else if (remove(path.c_str()) != 0) return fail(req, "500 Internal Server Error", std::string("Cannot delete the file: ") + strerror(errno));
    ESP_LOGI(TAG, "Deleted %s", path.c_str());
    noteActivity(_("Deleted %s"), path);
    recordChange(path, true);
    return httpd_resp_sendstr(req, "OK");
}

static esp_err_t makeFolder(httpd_req_t *req)
{
    touch();
    std::string path, error;
    if (!requestPath(req, path, error)) return fail(req, "400 Bad Request", error);
    if (mkdir(path.c_str(), 0777) != 0) return fail(req, "409 Conflict", std::string("Cannot make the folder: ") + strerror(errno));
    return httpd_resp_sendstr(req, "OK");
}

bool WebServer::start()
{
    if (server) return true;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    // Its stack lives in PSRAM, leaving internal RAM for Wi-Fi and Bluetooth. A task whose
    // stack is in PSRAM must never reach the flash, not even to read NVS (ESP-IDF asserts),
    // so the handlers use only the card, and the password is read here, from the main loop.
    config.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    Wifi::accessPassword();
    config.max_open_sockets = 4;
    config.max_uri_handlers = 12;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 30;
    config.send_wait_timeout = 30;
    if (httpd_start(&server, &config) != ESP_OK) {
        server = nullptr;
        ESP_LOGE(TAG, "Cannot start the server");
        return false;
    }
    const httpd_uri_t handlers[] = {
        {"/", HTTP_GET, getPage, nullptr},
        {"/favicon.png", HTTP_GET, getIcon, nullptr},
        {"/favicon.ico", HTTP_GET, getIcon, nullptr},
        {"/api/list", HTTP_GET, getList, nullptr},
        {"/api/library", HTTP_GET, getLibrary, nullptr},
        {"/api/file", HTTP_GET, getFile, nullptr},
        {"/api/file", HTTP_PUT, putFile, nullptr},
        {"/api/file", HTTP_DELETE, deleteFile, nullptr},
        {"/api/mkdir", HTTP_POST, makeFolder, nullptr},
    };
    opaque = randomHex(16);
    for (httpd_uri_t handler : handlers) {
        handler.user_ctx = reinterpret_cast<void *>(handler.handler);
        handler.handler = guarded;
        httpd_register_uri_handler(server, &handler);
    }
    if (Wifi::mdnsAcquire()) mdns_service_add(nullptr, "_http", "_tcp", 80, nullptr, 0);
    touch();
    ESP_LOGI(TAG, "Serving");
    return true;
}

void WebServer::stop()
{
    if (!server) return;
    httpd_stop(server);
    mdns_service_remove("_http", "_tcp");
    Wifi::mdnsRelease();
    server = nullptr;
    std::lock_guard<std::mutex> guard(lock);
    activity.clear();
    activityChanged = true;
    ESP_LOGI(TAG, "Stopped");
}

bool WebServer::running()
{
    return server != nullptr;
}

int64_t WebServer::lastRequest()
{
    return lastRequestTime;
}

std::vector<WebServer::Change> WebServer::takeChanges()
{
    std::lock_guard<std::mutex> guard(lock);
    std::vector<Change> taken;
    taken.swap(changes);
    return taken;
}

bool WebServer::takeActivity(std::string &text)
{
    std::lock_guard<std::mutex> guard(lock);
    if (!activityChanged) return false;
    activityChanged = false;
    text = activity;
    return true;
}

bool WebServer::takeFontsChanged()
{
    std::lock_guard<std::mutex> guard(lock);
    bool changed = fontsChanged;
    fontsChanged = false;
    return changed;
}

void WebServer::publishLibrary(std::string json)
{
    std::lock_guard<std::mutex> guard(lock);
    library.swap(json);
}

void WebServer::protect(const std::string &path)
{
    std::lock_guard<std::mutex> guard(lock);
    if (path != protectedPath) protectedPath = path;
}
