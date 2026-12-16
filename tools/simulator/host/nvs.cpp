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
// The simulator's NVS: each namespace's keys and values, kept in the state folder's nvs.bin
// and written at every commit, so settings last from one run to the next.
#include "nvs.h"
#include "paths.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace {
using Value = std::vector<uint8_t>;
std::map<std::string, std::map<std::string, Value>> spaces;
std::vector<std::string> handles; // a handle is an index + 1 into the namespaces opened
std::recursive_mutex lock;
bool loaded = false;

std::string file() { return Paths::state + "/nvs.bin"; }

// The file: per entry, the namespace, key, and value, each a 32-bit length and its bytes.
void load()
{
    if (loaded) return;
    loaded = true;
    FILE *f = fopen(file().c_str(), "rb");
    if (!f) return;
    auto read = [&](std::string &out) {
        uint32_t n;
        if (fread(&n, 4, 1, f) != 1 || n > (1u << 20)) return false;
        out.resize(n);
        return n == 0 || fread(out.data(), 1, n, f) == n;
    };
    std::string space, key, value;
    while (read(space) && read(key) && read(value)) spaces[space][key] = Value(value.begin(), value.end());
    fclose(f);
}

void save()
{
    std::string path = file(), part = path + ".part";
    FILE *f = fopen(part.c_str(), "wb");
    if (!f) return;
    auto write = [&](const void *data, uint32_t n) {
        fwrite(&n, 4, 1, f);
        fwrite(data, 1, n, f);
    };
    for (const auto &[space, keys] : spaces)
        for (const auto &[key, value] : keys) {
            write(space.data(), space.size());
            write(key.data(), key.size());
            write(value.data(), value.size());
        }
    fclose(f);
    rename(part.c_str(), path.c_str());
}

std::map<std::string, Value> *space(nvs_handle_t handle)
{
    if (handle == 0 || handle > handles.size()) return nullptr;
    return &spaces[handles[handle - 1]];
}

esp_err_t set(nvs_handle_t handle, const char *key, const void *data, size_t n)
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    auto *s = space(handle);
    if (!s) return ESP_ERR_INVALID_ARG;
    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    (*s)[key] = Value(bytes, bytes + n);
    return ESP_OK;
}

esp_err_t get(nvs_handle_t handle, const char *key, void *out, size_t n, bool exact)
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    auto *s = space(handle);
    if (!s) return ESP_ERR_INVALID_ARG;
    auto found = s->find(key);
    if (found == s->end()) return ESP_ERR_NVS_NOT_FOUND;
    if (exact ? found->second.size() != n : found->second.size() > n) return ESP_ERR_INVALID_SIZE;
    memcpy(out, found->second.data(), found->second.size());
    return ESP_OK;
}
} // namespace

esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *handle)
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    load();
    // As ESP-IDF's: read-only, a namespace nothing was written to is not there.
    if (mode == NVS_READONLY && !spaces.count(name)) return ESP_ERR_NVS_NOT_FOUND;
    for (size_t i = 0; i < handles.size(); i++)
        if (handles[i] == name) {
            *handle = i + 1;
            return ESP_OK;
        }
    handles.push_back(name);
    *handle = handles.size();
    return ESP_OK;
}

void nvs_close(nvs_handle_t) {}

esp_err_t nvs_commit(nvs_handle_t)
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    save();
    return ESP_OK;
}

esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key)
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    auto *s = space(handle);
    if (!s || !s->erase(key)) return ESP_ERR_NVS_NOT_FOUND;
    return ESP_OK;
}

esp_err_t nvs_erase_all(nvs_handle_t handle)
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    if (auto *s = space(handle)) s->clear();
    return ESP_OK;
}

esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *value) { return set(h, key, value, strlen(value) + 1); }

esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *out, size_t *length)
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    auto *s = space(handle);
    if (!s) return ESP_ERR_INVALID_ARG;
    auto found = s->find(key);
    if (found == s->end()) return ESP_ERR_NVS_NOT_FOUND;
    size_t n = found->second.size();
    if (!out) {
        *length = n;
        return ESP_OK;
    }
    if (*length < n) return ESP_ERR_INVALID_SIZE;
    memcpy(out, found->second.data(), n);
    *length = n;
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *value, size_t n) { return set(h, key, value, n); }

esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *out, size_t *length)
{
    std::lock_guard<std::recursive_mutex> guard(lock);
    auto *s = space(handle);
    if (!s) return ESP_ERR_INVALID_ARG;
    auto found = s->find(key);
    if (found == s->end()) return ESP_ERR_NVS_NOT_FOUND;
    size_t n = found->second.size();
    if (!out) {
        *length = n;
        return ESP_OK;
    }
    if (*length < n) return ESP_ERR_INVALID_SIZE;
    memcpy(out, found->second.data(), n);
    *length = n;
    return ESP_OK;
}

#define NUMBER(suffix, type) \
    esp_err_t nvs_set_##suffix(nvs_handle_t h, const char *key, type value) { return set(h, key, &value, sizeof value); } \
    esp_err_t nvs_get_##suffix(nvs_handle_t h, const char *key, type *out) { return get(h, key, out, sizeof *out, true); }
NUMBER(u8, uint8_t)
NUMBER(i8, int8_t)
NUMBER(i32, int32_t)
NUMBER(u32, uint32_t)
NUMBER(i64, int64_t)
