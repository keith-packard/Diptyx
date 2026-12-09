/*
 * SPDX-License-Identifier: MIT AND Zlib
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
 *
 * The Huffman class is altered from puff.c's construct() and decode(), translated to
 * JavaScript, and is under puff's license:
 *
 * Copyright (C) 2002-2013 Mark Adler, all rights reserved
 * version 2.3, 21 Jan 2013
 *
 * This software is provided 'as-is', without any express or implied
 * warranty.  In no event will the author be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *    claim that you wrote the original software. If you use this software
 *    in a product, an acknowledgment in the product documentation would be
 *    appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be
 *    misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 *
 * Mark Adler    madler@alumni.caltech.edu
 */

// Read Microsoft cabinet files, as in the self-extracting installers of Microsoft's core
// fonts for the web, whose folders are compressed with LZX. Only what those cabinets use
// is supported: one cabinet (no spanning), and folders stored or compressed with LZX.
//
// The LZX decoder follows the format as Microsoft documents it in [MS-PATCH] (LZX DELTA,
// whose LZX part is the cabinet's); its output matches libarchive's for the installers.

const MIN_MATCH = 2;
const NUM_CHARS = 256;
const PRETREE_SIZE = 20;
const ALIGNED_SIZE = 8;
const LENGTH_SIZE = 249;
const FRAME_SIZE = 32768;

// The extra bits of each position slot, two slots to each count (0, 0, 0, 0, 1, 1, 2, 2,
// and so on, to 17), and each slot's base, the sum of the slots' sizes before it.
const EXTRA_BITS = [];
const POSITION_BASE = [];
for (let i = 0, j = 0; i < 51; i += 2) {
  EXTRA_BITS[i] = EXTRA_BITS[i + 1] = j;
  if (i !== 0 && j < 17) j++;
}
for (let i = 0, base = 0; i < 51; i++) {
  POSITION_BASE[i] = base;
  base += 2 ** EXTRA_BITS[i];
}
// The position slots of each window size, 2^15 to 2^21 bytes.
const POSITION_SLOTS = { 15: 30, 16: 32, 17: 34, 18: 36, 19: 38, 20: 42, 21: 50 };

// A canonical Huffman code, decoded a bit at a time, as its codes are at most 16 bits.
// Canonical Huffman decoding, altered from Mark Adler's puff.c (zlib's contrib/puff),
// whose notice is at the top of this file.
class Huffman {
  constructor(lengths) {
    this.counts = new Uint16Array(17);
    for (const length of lengths) this.counts[length]++;
    this.counts[0] = 0;
    const offsets = new Uint16Array(17);
    for (let i = 1; i < 16; i++) offsets[i + 1] = offsets[i] + this.counts[i];
    this.symbols = new Uint16Array(lengths.length);
    lengths.forEach((length, symbol) => {
      if (length) this.symbols[offsets[length]++] = symbol;
    });
  }

  decode(bits) {
    let code = 0, first = 0, index = 0;
    for (let length = 1; length <= 16; length++) {
      code |= bits.read(1);
      const count = this.counts[length];
      if (code - first < count) return this.symbols[index + code - first];
      index += count;
      first = (first + count) << 1;
      code <<= 1;
    }
    throw new Error("LZX: an invalid Huffman code");
  }
}

// LZX reads 16-bit little-endian words, taking bits from each word's high end first.
class BitReader {
  constructor(data) {
    this.data = data;
    this.at = 0;
    this.buffer = 0;     // the bits not yet taken, at the top of 32
    this.count = 0;
  }

  fill(n) {
    while (this.count < n) {
      const word = this.at + 1 < this.data.length ? this.data[this.at] | (this.data[this.at + 1] << 8) : 0;
      this.at += 2;
      this.buffer = (this.buffer | (word << (16 - this.count))) >>> 0;
      this.count += 16;
    }
  }

  read(n) {
    if (n === 0) return 0;
    this.fill(n);
    const value = this.buffer >>> (32 - n);
    this.buffer = (this.buffer << n) >>> 0;
    this.count -= n;
    return value;
  }

  // Drop the bits left of the current 16-bit word.
  align() {
    if (this.count > 0) this.read(this.count & 15);
  }

  // Take bytes directly, after the bits buffered: whole words already read are given back.
  bytes(n) {
    this.at -= 2 * Math.floor(this.count / 16);
    this.count = 0;
    this.buffer = 0;
    const out = this.data.subarray(this.at, this.at + n);
    this.at += n;
    return out;
  }
}

function lzxDecompress(input, windowBits, outputSize) {
  const slots = POSITION_SLOTS[windowBits];
  if (!slots) throw new Error(`LZX: a window of 2^${windowBits} bytes is not supported`);
  const mainSize = NUM_CHARS + slots * 8;
  const mainLengths = new Uint8Array(mainSize);
  const lengthLengths = new Uint8Array(LENGTH_SIZE);
  const out = new Uint8Array(outputSize);
  const bits = new BitReader(input);
  let r0 = 1, r1 = 1, r2 = 1;
  let pos = 0;
  let blockType = 0, blockRemaining = 0;
  let mainTree, lengthTree, alignedTree;
  let intelSize = 0;
  if (bits.read(1)) intelSize = (bits.read(16) << 16) | bits.read(16);

  // The path lengths of elements first..last, as [MS-PATCH] 2.5 ("Encoding the Trees and
  // Pretrees") gives them: the pretree's 20 path lengths of 4 bits each, then pretree codes,
  // each a change from the element's previous path length (prev_len, zero before the first
  // tree) or a run. lengths holds prev_len, and is replaced by the new path lengths.
  function readLengths(lengths, first, last) {
    const pretree = new Huffman(Uint8Array.from({ length: PRETREE_SIZE }, () => bits.read(4)));
    // Codes 0 to 16: (prev_len[x] - code + 17) mod 17.
    const delta = (x, code) => (lengths[x] - code + 17) % 17;
    let x = first;
    // A run of count elements of one path length, ending at last.
    const run = (count, length) => {
      const end = Math.min(x + count, last);
      lengths.fill(length, x, end);
      x = end;
    };
    while (x < last) {
      const code = pretree.decode(bits);
      switch (code) {
      case 17:                                   // Zeros = getbits(4): 4 + Zeros zeros
        run(4 + bits.read(4), 0);
        break;
      case 18:                                   // Zeros = getbits(5): 20 + Zeros zeros
        run(20 + bits.read(5), 0);
        break;
      case 19: {                                 // Same = getbits(1), then a new code:
        const same = bits.read(1);               // 4 + Same elements of one Value
        run(4 + same, delta(x, pretree.decode(bits)));
        break;
      }
      default:
        lengths[x] = delta(x, code);
        x++;
      }
    }
  }

  while (pos < outputSize) {
    const frameEnd = Math.min(pos + FRAME_SIZE, outputSize);
    while (pos < frameEnd) {
      if (blockRemaining === 0) {
        if (blockType === 3 && (bits.at & 1)) bits.at++;   // an uncompressed block's padding
        blockType = bits.read(3);
        blockRemaining = (bits.read(16) << 8) | bits.read(8);
        if (blockType === 2) {
          const aligned = new Uint8Array(ALIGNED_SIZE);
          for (let i = 0; i < ALIGNED_SIZE; i++) aligned[i] = bits.read(3);
          alignedTree = new Huffman(aligned);
        }
        if (blockType === 1 || blockType === 2) {
          readLengths(mainLengths, 0, NUM_CHARS);
          readLengths(mainLengths, NUM_CHARS, mainSize);
          mainTree = new Huffman(mainLengths);
          readLengths(lengthLengths, 0, LENGTH_SIZE);
          lengthTree = new Huffman(lengthLengths);
        } else if (blockType === 3) {
          // Align to the next word: the bits left of this one, or, with none left, a whole
          // word of padding. Fewer than 16 bits are ever buffered after a read.
          if (bits.count === 0) bits.at += 2;
          bits.count = 0;
          bits.buffer = 0;
          const r = bits.bytes(12);
          const word = (i) => (r[i] | (r[i + 1] << 8) | (r[i + 2] << 16) | (r[i + 3] << 24)) >>> 0;
          r0 = word(0); r1 = word(4); r2 = word(8);
        } else {
          throw new Error(`LZX: an invalid block type ${blockType}`);
        }
      }
      const run = Math.min(blockRemaining, frameEnd - pos);
      const end = pos + run;
      if (blockType === 3) {
        out.set(bits.bytes(run), pos);
        pos = end;
        blockRemaining -= run;
        continue;
      }
      while (pos < end) {
        let element = mainTree.decode(bits);
        if (element < NUM_CHARS) {
          out[pos++] = element;
          continue;
        }
        element -= NUM_CHARS;
        let length = element & 7;
        if (length === 7) length += lengthTree.decode(bits);
        length += MIN_MATCH;
        const slot = element >>> 3;
        let offset;
        if (slot > 2) {
          const extra = EXTRA_BITS[slot];
          offset = POSITION_BASE[slot] - 2;
          if (blockType === 2 && extra >= 3) {
            if (extra > 3) offset += bits.read(extra - 3) << 3;
            offset += alignedTree.decode(bits);
          } else {
            offset += bits.read(extra);
          }
          r2 = r1; r1 = r0; r0 = offset;
        } else if (slot === 0) {
          offset = r0;
        } else if (slot === 1) {
          offset = r1; r1 = r0; r0 = offset;
        } else {
          offset = r2; r2 = r0; r0 = offset;
        }
        if (offset > pos) throw new Error("LZX: a match before the start of the output");
        // A match may overlap the bytes it copies, and may run past this block's end.
        for (let i = 0; i < length; i++, pos++) out[pos] = out[pos - offset];
      }
      blockRemaining -= run + (pos - end);
    }
    bits.align();
  }
  if (intelSize) undoIntelCalls(out, intelSize);
  return out;
}

// The compressor turned the operands of x86 CALL instructions (0xE8) into absolute
// addresses, frame by frame; turn them back into relative ones.
function undoIntelCalls(data, fileSize) {
  for (let frame = 0; frame < data.length && frame < FRAME_SIZE * 32768; frame += FRAME_SIZE) {
    const end = Math.min(frame + FRAME_SIZE, data.length) - 10;
    for (let i = frame; i < end; i++) {
      if (data[i] !== 0xe8) continue;
      const absolute = data[i + 1] | (data[i + 2] << 8) | (data[i + 3] << 16) | (data[i + 4] << 24);
      if (absolute >= -i && absolute < fileSize) {
        const relative = absolute >= 0 ? absolute - i : absolute + fileSize;
        data[i + 1] = relative & 255;
        data[i + 2] = (relative >>> 8) & 255;
        data[i + 3] = (relative >>> 16) & 255;
        data[i + 4] = (relative >>> 24) & 255;
      }
      i += 4;
    }
  }
}

// Find the cabinet in a self-extracting installer: "MSCF", a reserved zero, its size, a
// reserved zero, the files' offset, a reserved zero, and version 1.3.
export function findCabinet(data) {
  const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
  for (let at = 0; at + 36 <= data.length; at++) {
    if (data[at] !== 0x4d || data[at + 1] !== 0x53 || data[at + 2] !== 0x43 || data[at + 3] !== 0x46) continue;
    if (view.getUint32(at + 4, true) || view.getUint32(at + 12, true) || view.getUint32(at + 20, true)) continue;
    if (data[at + 24] !== 3 || data[at + 25] !== 1) continue;
    const size = view.getUint32(at + 8, true);
    if (at + size <= data.length) return data.subarray(at, at + size);
  }
  throw new Error("no cabinet found");
}

// The files in a cabinet, each { name, data }.
export function readCabinet(cab) {
  const view = new DataView(cab.buffer, cab.byteOffset, cab.byteLength);
  const filesAt = view.getUint32(16, true);
  const folderCount = view.getUint16(26, true);
  const fileCount = view.getUint16(28, true);
  const flags = view.getUint16(30, true);
  if (flags & 3) throw new Error("cabinets spanning several files are not supported");
  let at = 36;
  let folderReserve = 0, dataReserve = 0;
  if (flags & 4) {
    const headerReserve = view.getUint16(36, true);
    folderReserve = cab[38];
    dataReserve = cab[39];
    at = 40 + headerReserve;
  }
  const folders = [];
  for (let i = 0; i < folderCount; i++, at += 8 + folderReserve) {
    folders.push({ dataAt: view.getUint32(at, true), blocks: view.getUint16(at + 4, true), type: view.getUint16(at + 6, true) });
  }
  const files = [];
  at = filesAt;
  for (let i = 0; i < fileCount; i++) {
    const size = view.getUint32(at, true);
    const offset = view.getUint32(at + 4, true);
    const folder = view.getUint16(at + 8, true);
    const nameEnd = cab.indexOf(0, at + 16);
    const name = new TextDecoder("latin1").decode(cab.subarray(at + 16, nameEnd));
    files.push({ name, size, offset, folder });
    at = nameEnd + 1;
  }
  const contents = folders.map((folder, index) => {
    const parts = [];
    let compressed = 0, total = 0;
    for (let i = 0, b = folder.dataAt; i < folder.blocks; i++) {
      const length = view.getUint16(b + 4, true);
      total += view.getUint16(b + 6, true);
      const start = b + 8 + dataReserve;
      parts.push(cab.subarray(start, start + length));
      compressed += length;
      b = start + length;
    }
    const input = new Uint8Array(compressed);
    let p = 0;
    for (const part of parts) {
      input.set(part, p);
      p += part.length;
    }
    const kind = folder.type & 15;
    if (kind === 0) return input;
    if (kind === 3) return lzxDecompress(input, (folder.type >> 8) & 31, total);
    throw new Error(`folder ${index} uses compression ${kind}, which is not supported`);
  });
  return files.map((f) => ({ name: f.name, data: contents[f.folder].subarray(f.offset, f.offset + f.size) }));
}
