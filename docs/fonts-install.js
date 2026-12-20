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

// Font and hyphenation collections for the Diptyx: a list to choose them from, and installing
// the chosen ones through a function that writes each file. A collection's zip holds the card's
// own folders: fonts/ and fonts/licenses/, or hyphenation/ and hyphenation/licenses/. fonts.html writes to the card opened as a drive;
// the Diptyx's own web page imports this module from the site and writes over Wi-Fi.
//
// The collections are zips built by tools/build-fonts.py and listed in fonts/index.json,
// kept on the repository's font-collections branch, out of the firmware's history, and
// fetched through raw.githubusercontent.com, which allows cross-origin requests; each holds
// fonts/ and fonts/licenses/. Microsoft's core fonts for the web come as their original
// installers, which their EULA lets us copy unchanged; the fonts are taken out of the
// installers' cabinets here, in the reader's browser, once the reader accepts the EULA, and
// written under their own names, which the EULA forbids changing.

import { findCabinet, readCabinet } from "./cab.js";

export const FONTS = "https://raw.githubusercontent.com/keith-packard/duodecimo/font-collections/fonts/";

const megabytes = (n) => `${(n / 1048576).toFixed(1)} MB`;

export async function fetchBytes(url) {
  const response = await fetch(url);
  if (!response.ok) throw new Error(`${url}: HTTP ${response.status}`);
  return new Uint8Array(await response.arrayBuffer());
}

// The files in a zip, each { name, data }, read from its central directory.
export async function readZip(zip) {
  const view = new DataView(zip.buffer, zip.byteOffset, zip.byteLength);
  let end = zip.length - 22;
  while (end >= 0 && view.getUint32(end, true) !== 0x06054b50) end--;
  if (end < 0) throw new Error("not a zip file");
  const count = view.getUint16(end + 10, true);
  let at = view.getUint32(end + 16, true);
  const files = [];
  for (let i = 0; i < count; i++) {
    const method = view.getUint16(at + 10, true);
    const compressed = view.getUint32(at + 20, true);
    const nameLength = view.getUint16(at + 28, true);
    const extraLength = view.getUint16(at + 30, true);
    const commentLength = view.getUint16(at + 32, true);
    const local = view.getUint32(at + 42, true);
    const name = new TextDecoder().decode(zip.subarray(at + 46, at + 46 + nameLength));
    at += 46 + nameLength + extraLength + commentLength;
    if (name.endsWith("/")) continue;
    const start = local + 30 + view.getUint16(local + 26, true) + view.getUint16(local + 28, true);
    const raw = zip.subarray(start, start + compressed);
    let data;
    if (method === 0) data = raw;
    else if (method === 8) {
      const stream = new Blob([raw]).stream().pipeThrough(new DecompressionStream("deflate-raw"));
      data = new Uint8Array(await new Response(stream).arrayBuffer());
    } else throw new Error(`${name}: compression method ${method} is not supported`);
    files.push({ name, data });
  }
  return files;
}

function checkbox(label, detail, disabled, onChange) {
  const row = document.createElement("label");
  row.className = "release pick";
  row.innerHTML = `<input type="checkbox"><span><strong></strong><span class="muted"></span></span>`;
  const box = row.querySelector("input");
  box.disabled = disabled;
  row.querySelector("strong").textContent = label;
  row.querySelector(".muted").textContent = detail;
  box.addEventListener("change", onChange);
  return { row, box };
}

// List the collections in container, each with a checkbox, and Microsoft's fonts behind their
// license agreement. onChange is called as the choice changes. Returns { index, chosen },
// where chosen() gives the picks for install(); throws if the list cannot be fetched.
export async function chooser(container, { base = FONTS, onChange = () => {} } = {}) {
  const index = await (await fetch(`${base}index.json`)).json();
  container.replaceChildren();
  const boxes = [];
  for (const c of index.collections) {
    const count = c.unit ? c.families.length : c.families.reduce((n, f) => n + f.files.length, 0);
    const { row, box } = checkbox(`${c.title} (${count} ${c.unit || "fonts"}, ${megabytes(c.size)})`, c.description, false, onChange);
    const link = document.createElement("a");
    link.href = `${base}${c.file}`;
    link.textContent = "Download the zip";
    row.querySelector("span").append(document.createElement("br"), link);
    container.append(row);
    boxes.push([c, box]);
  }
  const ms = index.microsoft;
  const size = ms.installers.reduce((n, i) => n + i.size, 0);
  const microsoft = checkbox(`${ms.title} (${megabytes(size)})`, ms.description, true, onChange);
  const eula = document.createElement("details");
  eula.innerHTML = `<summary>Microsoft's license agreement, which these fonts need you to accept</summary>
    <pre>Loading…</pre>
    <label><input type="checkbox" disabled> I accept Microsoft's license agreement</label>`;
  const text = eula.querySelector("pre"), accept = eula.querySelector("input");
  eula.addEventListener("toggle", async () => {
    if (!eula.open || text.dataset.loaded) return;
    text.textContent = new TextDecoder("windows-1252").decode(await fetchBytes(`${base}${ms.eula}`));
    text.dataset.loaded = "1";
    accept.disabled = false;
  });
  accept.addEventListener("change", () => {
    microsoft.box.disabled = !accept.checked;
    if (!accept.checked) microsoft.box.checked = false;
    onChange();
  });
  microsoft.row.querySelector("span").append(eula);
  container.append(microsoft.row);
  const chosen = () => {
    const picks = boxes.filter(([, box]) => box.checked).map(([c]) => c);
    if (accept.checked && microsoft.box.checked) picks.push({ id: "microsoft" });
    return picks;
  };
  return { index, chosen };
}

// Install the picks: write(folder, name, data) stores each file, folder being its folder on the
// card ("fonts", "fonts/licenses", "hyphenation", ...). status(text), progress(fraction), and
// log(text) report how it goes. Returns the number of files written outside licenses folders:
// fonts, and hyphenation languages.
export async function install(picks, index, write, { base = FONTS, status = () => {}, progress = () => {}, log = () => {} } = {}) {
  let written = 0;
  for (const [n, pick] of picks.entries()) {
    progress(n / picks.length);
    if (pick.id === "microsoft") {
      const ms = index.microsoft;
      for (const installer of ms.installers) {
        status(`Unpacking ${installer.file}…`);
        const files = readCabinet(findCabinet(await fetchBytes(`${base}microsoft/${installer.file}`)));
        for (const file of files.filter((f) => /\.ttf$/i.test(f.name))) {
          await write("fonts", file.name, file.data);
          log(`fonts/${file.name}`);
          written++;
        }
      }
      await write("fonts/licenses", "microsoft-eula.txt", await fetchBytes(`${base}${ms.eula}`));
      continue;
    }
    status(`Downloading ${pick.title}…`);
    for (const file of await readZip(await fetchBytes(`${base}${pick.file}`))) {
      const slash = file.name.lastIndexOf("/");
      const folder = file.name.slice(0, slash), name = file.name.slice(slash + 1);
      if (slash < 0 || folder.startsWith("/") || folder.split("/").includes("..")) continue;
      if (!folder.endsWith("licenses")) status(`Writing ${name}…`);
      await write(folder, name, file.data);
      if (!folder.endsWith("licenses") && name !== "index.txt") written++;
      log(file.name);
    }
  }
  progress(1);
  return written;
}
