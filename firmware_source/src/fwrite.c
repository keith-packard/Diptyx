/*
 * SPDX-License-Identifier: BSD-3-Clause AND MIT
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


/* Copyright (c) 2002, Joerg Wunsch
   All rights reserved.

   Redistribution and use in source and binary forms, with or without
   modification, are permitted provided that the following conditions are met:

   * Redistributions of source code must retain the above copyright
     notice, this list of conditions and the following disclaimer.
   * Redistributions in binary form must reproduce the above copyright
     notice, this list of conditions and the following disclaimer in
     the documentation and/or other materials provided with the
     distribution.
   * Neither the name of the copyright holders nor the names of
     contributors may be used to endorse or promote products derived
     from this software without specific prior written permission.

  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
  AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
  ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
  LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
  CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
  SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
  INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
  CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
  ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
  POSSIBILITY OF SUCH DAMAGE.
*/

/*
 * picolibc 1.8.10, the toolchain's C library, can leave a file's buffer completely full after
 * an fwrite (its fast path checks for a full buffer before copying, not after), while putc,
 * and so fprintf, assume it never is: the next character is stored one past the buffer's
 * end, and only then is the buffer flushed. A buffer allocated with its FILE, or by setvbuf's
 * caller, ends where the next heap block's header begins, so that byte overwrote the header
 * of the block after, and a later malloc or free asserted "block must be free"
 * (picolibc's issue 1374, fixed on its main branch with 036919b76d, after 1.8.11, with two
 * more fixes to fwrite: a chunk whose flush fails is not counted, and a failure sets the
 * error flag, not every flag). The library index, written as fwrite of each record then
 * fputc('\n') through a 32 KB buffer, did this whenever a record ended exactly at the
 * buffer's end. Until the toolchain's picolibc has these, every fwrite is picolibc's current
 * one, under its notice above (-Wl,--wrap=fwrite), allocating the buffer at first use as
 * Espressif's picolibc does.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdio-bufio.h>

/* What picolibc's own stdio_private.h gives its fwrite and the installed headers do not. */
static inline ssize_t bufio_write(struct __file_bufio *bf, const void *buf, size_t count)
{
    if (!(bf->bflags & __BFPTR)) return (bf->write_int)((int)(intptr_t)bf->ptr, buf, count);
    return (bf->write_ptr)((void *)bf->ptr, buf, count);
}

static inline bool mul_overflow(size_t a, size_t b, size_t *product)
{
    return __builtin_mul_overflow(a, b, product);
}

/* picolibc's fwrite (libc/stdio/fwrite.c) as of its fixes after 1.8.10: the buffer is flushed
   once a write fills it, a chunk whose flush fails is not counted as written, and a failure
   sets the error flag rather than every flag. The FILE's lock (__flockfile there) is the
   public flockfile here; bufio's own lock is compiled out when stdio locks (as here). */
size_t __wrap_fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream)
{
    size_t i, j;
    const uint8_t *cp = (const uint8_t *)ptr;

    flockfile(stream);
    if ((stream->flags & __SWR) == 0 || size == 0) {
        funlockfile(stream);
        return 0;
    }

    size_t bytes;
    struct __file_bufio *bf = (struct __file_bufio *)stream;

    if ((stream->flags & __SBUF) != 0 && (bf->bflags & __BLBF) == 0 && !mul_overflow(size, nmemb, &bytes) && bytes > 0) {
        __bufio_lock(stream);
        __bufio_setdir_locked(stream, __SWR);
        /* Espressif's picolibc allocates the buffer at first use, as its fwrite does here. */
        if (bf->buf == NULL && __bufio_buffer_allocate_locked(bf) != 0) {
            __bufio_unlock(stream);
            funlockfile(stream);
            return 0;
        }

        if (bytes < (unsigned)bf->size) {
            /* Small writes go through the buffer. */
            while (bytes) {
                int this_time = bf->size - bf->len;
                if ((unsigned)this_time > bytes) this_time = bytes;
                memcpy(bf->buf + bf->len, cp, this_time);
                bf->len += this_time;
                cp += this_time;
                bytes -= this_time;
                if (bf->len >= bf->size) {
                    int ret = __bufio_flush_locked(stream);
                    if (ret) {
                        /* Undo the write */
                        cp -= this_time;
                        stream->flags |= __SERR;
                        break;
                    }
                }
            }
        } else {
            /* Large writes go direct. */
            if (__bufio_flush_locked(stream) >= 0) {
                while (bytes) {
                    ssize_t len = bufio_write(bf, cp, bytes);
                    if (len <= 0) {
                        stream->flags |= __SERR;
                        break;
                    }
                    bytes -= len;
                    cp += len;
                    bf->pos += len;
                }
            } else {
                stream->flags |= __SERR;
            }
        }
        __bufio_unlock(stream);
        size_t written = (cp - (const uint8_t *)ptr) / size;
        funlockfile(stream);
        return written;
    }
    for (i = 0; i < nmemb; i++)
        for (j = 0; j < size; j++)
            if (stream->put(*cp++, stream) < 0) {
                stream->flags |= __SERR;
                funlockfile(stream);
                return i;
            }

    funlockfile(stream);
    return i;
}

