#include "webServer.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <mutex>
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "mdns.h"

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
#filesView, #drop, #status { max-width: 48em; }
#groups { column-width: 20em; column-gap: 2em; } #groups details { break-inside: avoid; }
h1 { font-size: 1.4em; margin-bottom: .3em; } nav button { font: inherit; padding: .2em .8em; }
nav button.on { font-weight: bold; } table { width: 100%; border-collapse: collapse; }
td { padding: .3em .4em; border-bottom: 1px solid #ddd; vertical-align: top; } td.size { text-align: right; white-space: nowrap; color: #555; }
a { color: #0645ad; text-decoration: none; } button { font: inherit; } .by { color: #555; font-size: .9em; }
summary { padding: .3em 0; cursor: pointer; } details > table { margin: 0 0 .5em 1.2em; width: calc(100% - 1.2em); }
#drop { border: 2px dashed #999; padding: 1.2em; text-align: center; margin: 1em 0; }
#drop.over { background: #eef; } #status { min-height: 1.4em; color: #555; }
</style></head><body>
<h1>Diptyx</h1>
<nav><button id="libraryTab" class="on">Library</button> <button id="filesTab">Files</button></nav>
<div id="drop">Drop books or fonts here to send them to <span id="target">the card</span> (fonts go in the fonts folder), or <input type="file" id="files" multiple></div>
<div id="status"></div>
<section id="libraryView">
<p><label>Sort by <select id="sort"><option value="author">Author</option><option value="folder">Folder</option><option value="title">Title</option></select></label></p>
<div id="groups"></div>
</section>
<section id="filesView" hidden>
<div id="path"></div>
<p><button id="mkdir">New folder</button></p>
<table id="list"></table>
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
function tab(files) {
  $("filesView").hidden = !files; $("libraryView").hidden = files;
  $("filesTab").classList.toggle("on", files); $("libraryTab").classList.toggle("on", !files);
  if (files) showFiles(dir); else { $("target").textContent = dir == "/" ? "the card" : dir; loadLibrary(); }
}
$("libraryTab").onclick = () => tab(false);
$("filesTab").onclick = () => tab(true);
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
// The Diptyx reads fonts from the card's fonts folder, not its subfolders, when it starts,
// so fonts always go there.
const FONT = /\.(ttf|otf|otb|pfb|pfa)$/i;
async function upload(files) {
  let fonts = 0, folderMade = false;
  for (const f of files) {
    const font = FONT.test(f.name), to = font ? "/fonts" : dir;
    if (to != dir && !folderMade) {
      await fetch("/api/mkdir?path=" + encodeURIComponent(to), {method: "POST"}); // refused when it exists
      folderMade = true;
    }
    $("status").textContent = "Sending " + f.name + " (" + size(f.size) + ")…";
    const r = await fetch("/api/file?path=" + encodeURIComponent(join(to, f.name)), {method: "PUT", body: f});
    if (!r.ok) { $("status").textContent = f.name + ": " + await r.text(); return; }
    if (font) fonts++;
  }
  let sent = "Sent " + files.length + (files.length == 1 ? " file" : " files");
  if (fonts) sent += ". The Diptyx finds new fonts in the fonts folder when it next starts.";
  $("status").textContent = sent;
  refresh();
}
$("files").onchange = () => upload([...$("files").files]);
const drop = $("drop");
drop.ondragover = ev => { ev.preventDefault(); drop.classList.add("over"); };
drop.ondragleave = () => drop.classList.remove("over");
drop.ondrop = ev => { ev.preventDefault(); drop.classList.remove("over"); upload([...ev.dataTransfer.files]); };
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

static void recordChange(const std::string &path, bool removed)
{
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
    closedir(dir);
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
    if (!file) return fail(req, "404 Not Found", "No such file");
    char *buffer = (char *)heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM);
    if (!buffer) { fclose(file); return fail(req, "500 Internal Server Error", "Out of memory"); }
    httpd_resp_set_type(req, "application/octet-stream");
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
    fclose(file);
    free(buffer);
    if (result == ESP_OK) result = httpd_resp_send_chunk(req, nullptr, 0);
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
    FILE *file = fopen(partial.c_str(), "wb");
    if (!file) return fail(req, "500 Internal Server Error", std::string("Cannot create the file: ") + strerror(errno));
    char *buffer = (char *)heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM);
    if (!buffer) { fclose(file); remove(partial.c_str()); return fail(req, "500 Internal Server Error", "Out of memory"); }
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
    if (fclose(file) != 0) ok = false;
    if (!ok) {
        remove(partial.c_str());
        ESP_LOGW(TAG, "Upload of %s failed", path.c_str());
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
    for (const httpd_uri_t &handler : handlers) httpd_register_uri_handler(server, &handler);
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set("diptyx");
        mdns_instance_name_set("Diptyx e-reader");
        mdns_service_add(nullptr, "_http", "_tcp", 80, nullptr, 0);
    }
    touch();
    ESP_LOGI(TAG, "Serving");
    return true;
}

void WebServer::stop()
{
    if (!server) return;
    httpd_stop(server);
    mdns_free();
    server = nullptr;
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
