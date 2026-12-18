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

#include "hash.h"

#include "esp_idf_version.h"

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
#include "psa/crypto.h"

// PSA's hashes, its library started on first use (starting it again does nothing).
static void hash(psa_algorithm_t algorithm, const void *data, size_t size, uint8_t *out, size_t outSize)
{
    size_t length = 0;
    if (psa_crypto_init() != PSA_SUCCESS ||
        psa_hash_compute(algorithm, (const uint8_t *)data, size, out, outSize, &length) != PSA_SUCCESS)
        for (size_t i = 0; i < outSize; i++) out[i] = 0;
}

void Hash::sha1(const void *data, size_t size, uint8_t out[20]) { hash(PSA_ALG_SHA_1, data, size, out, 20); }
void Hash::sha256(const void *data, size_t size, uint8_t out[32]) { hash(PSA_ALG_SHA_256, data, size, out, 32); }
#else
#include "mbedtls/sha1.h"
#include "mbedtls/sha256.h"

void Hash::sha1(const void *data, size_t size, uint8_t out[20]) { mbedtls_sha1((const unsigned char *)data, size, out); }
void Hash::sha256(const void *data, size_t size, uint8_t out[32]) { mbedtls_sha256((const unsigned char *)data, size, out, 0); }
#endif
