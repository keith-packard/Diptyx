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

// Install Duodecimo on a Diptyx over Web Serial with esptool-js.
//
// A Diptyx running this firmware restarts into the ESP32-S3's ROM bootloader when its
// console's line coding is set to 1200 bps, then enumerates as Espressif's USB JTAG/serial
// debug unit (303a:1001). The browser treats that as a new device, so the reader chooses it
// a second time. The image is written with esptool's stub, and the chip is then restarted
// into the app by clearing RTC_CNTL_FORCE_DOWNLOAD_BOOT and setting RTC_CNTL_SW_SYS_RST, as
// duodecimo flash does.

import { ESPLoader, Transport } from "./esptool-js-0.7.1/bundle.js";

const REPO = "keith-packard/duodecimo";
const BRANCH = "main";
const LISTING = `https://api.github.com/repos/${REPO}/contents/firmware_release?ref=${BRANCH}`;
const ESPRESSIF = 0x303a;
const BOOTLOADER = 0x1001;           // the ROM bootloader's USB JTAG/serial debug unit
const APP_OFFSET = 0x10000;          // where the app starts in a full image
const APP_DESC_MAGIC = 0xabcd5432;   // esp_app_desc_t, 32 bytes into the app
const RTC_CNTL_OPTIONS0 = 0x60008000;
const RTC_CNTL_OPTION1 = 0x6000812c;
const SW_SYS_RST = 0x80000000;

const $ = (id) => document.getElementById(id);
let chosen = null;     // { name, data, address, version }

function log(text) {
  $("log").textContent += text + "\n";
  $("log").scrollTop = $("log").scrollHeight;
}

function status(text, kind = "") {
  $("status").textContent = text;
  $("status").className = "status " + kind;
}

function progress(fraction) {
  $("progress").hidden = fraction === null;
  if (fraction !== null) $("bar").style.width = `${Math.round(fraction * 100)}%`;
}

// The version a file name gives, "1.0.0" for duodecimo_firmware_1.0.0_patch.bin, and whether
// it is one of Duodecimo's releases or the earlier ones named for the Diptyx
// (diptyx_firmware_1.2.0+keithp6.bin), whose versions sort above Duodecimo's from 1.0.
function parseName(name) {
  const m = /^(duodecimo|diptyx)_firmware_(.+?)(_patch)?\.bin$/i.exec(name);
  return m ? { version: m[2], patch: Boolean(m[3]), earlier: m[1].toLowerCase() === "diptyx" } : null;
}

// Versions compared piece by piece, numbers as numbers, newest first.
function newestFirst(a, b) {
  return b.localeCompare(a, undefined, { numeric: true, sensitivity: "base" });
}

// The app description of the app at offset, or null when there is none: an ESP image starts
// with 0xE9, and its first segment, after the 24-byte image header and an 8-byte segment
// header, starts with esp_app_desc_t.
function appDescription(data, offset) {
  if (data.length < offset + 112 || data[offset] !== 0xe9) return null;
  const view = new DataView(data.buffer, data.byteOffset + offset + 32);
  if (view.getUint32(0, true) !== APP_DESC_MAGIC) return null;
  const text = (start) => {
    const bytes = data.subarray(offset + 32 + start, offset + 32 + start + 32);
    const end = bytes.indexOf(0);
    return new TextDecoder().decode(end < 0 ? bytes : bytes.subarray(0, end));
  };
  return { version: text(16), project: text(48) };
}

// Decide where an image goes from its contents: a full image holds the second-stage bootloader
// at 0 and the app at 0x10000; a patch is the app alone.
function placeImage(name, data) {
  const app = appDescription(data, 0);
  if (app) return { address: APP_OFFSET, app, full: false };
  const inFull = appDescription(data, APP_OFFSET);
  if (data[0] === 0xe9 && inFull) return { address: 0, app: inFull, full: true };
  throw new Error(`${name} is not a firmware image for the ESP32-S3`);
}

function choose(name, data) {
  const { address, app, full } = placeImage(name, data);
  if (app.project !== "ereader") throw new Error(`${name} is not firmware for the Diptyx (it calls itself "${app.project}")`);
  chosen = { name, data, address, version: app.version };
  $("chosen").hidden = false;
  $("chosen").textContent = `Chosen: ${name}, version ${app.version}, ` +
    (full ? "the full image (resets settings)" : "a patch (keeps settings)") +
    `, ${(data.length / 1048576).toFixed(1)} MB at 0x${address.toString(16)}.`;
  $("connect").disabled = !("serial" in navigator);
  log(`Chose ${name}: version ${app.version}, ${data.length} bytes at 0x${address.toString(16)}`);
}

async function download(file) {
  status(`Downloading ${file.name}…`);
  progress(0);
  const response = await fetch(file.download_url);
  if (!response.ok) throw new Error(`downloading ${file.name}: HTTP ${response.status}`);
  const total = Number(response.headers.get("content-length")) || file.size;
  const reader = response.body.getReader();
  const parts = [];
  let received = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    parts.push(value);
    received += value.length;
    progress(received / total);
  }
  const data = new Uint8Array(received);
  let at = 0;
  for (const part of parts) {
    data.set(part, at);
    at += part.length;
  }
  progress(null);
  status("");
  return data;
}

async function listReleases() {
  const box = $("releases");
  try {
    const response = await fetch(LISTING);
    if (!response.ok) throw new Error(`GitHub answered ${response.status}`);
    const files = (await response.json()).filter((f) => f.type === "file" && parseName(f.name));
    const versions = new Map(), earlier = new Set();
    for (const file of files) {
      const { version, patch, earlier: old } = parseName(file.name);
      if (!versions.has(version)) versions.set(version, {});
      versions.get(version)[patch ? "patch" : "full"] = file;
      if (old) earlier.add(version);
    }
    if (!versions.size) throw new Error("no releases are listed");
    box.replaceChildren();
    // Duodecimo's releases first, then the earlier ones, each newest first.
    const order = (a, b) => (earlier.has(a) - earlier.has(b)) || newestFirst(a, b);
    [...versions.keys()].sort(order).forEach((version, index) => {
      const group = document.createElement("div");
      group.className = "release";
      const title = document.createElement("h3");
      title.textContent = index === 0 ? `${version} (newest)` : version;
      group.append(title);
      const kinds = [
        ["patch", "Update", "Keeps your settings and books' records"],
        ["full", "Full install", "Resets the settings; use it for a first install or to start over"],
      ];
      for (const [key, label, detail] of kinds) {
        const file = versions.get(version)[key];
        if (!file) continue;
        const button = document.createElement("button");
        button.className = "choice";
        button.innerHTML = `<strong></strong><span></span>`;
        button.querySelector("strong").textContent = `${label} (${(file.size / 1048576).toFixed(1)} MB)`;
        button.querySelector("span").textContent = detail;
        button.addEventListener("click", async () => {
          try {
            choose(file.name, await download(file));
          } catch (error) {
            progress(null);
            status(error.message, "error");
          }
        });
        group.append(button);
      }
      box.append(group);
    });
  } catch (error) {
    box.innerHTML = "";
    const p = document.createElement("p");
    p.className = "warning";
    p.textContent = `The releases could not be listed (${error.message}). ` +
      "Download an image from the repository's firmware_release folder and use it as a file from your computer.";
    box.append(p);
  }
}

// Write the chosen image through the bootloader's port, then start the app.
async function install(port) {
  const transport = new Transport(port, false);
  const terminal = { clean() {}, writeLine: (text) => log(text), write: (text) => log(text) };
  try {
    const loader = new ESPLoader({ transport, baudrate: 115200, romBaudrate: 115200, terminal });
    status("Connecting to the bootloader…");
    // The bootloader is already running: resetting through DTR and RTS would only restart it.
    const chip = await loader.main("no_reset");
    log(`Connected: ${chip}`);
    if (!/ESP32-S3/i.test(chip)) throw new Error(`this is an ${chip}, not the Diptyx's ESP32-S3`);
    status(`Writing ${chosen.name}…`);
    progress(0);
    await loader.writeFlash({
      fileArray: [{ data: chosen.data, address: chosen.address }],
      flashMode: "keep", flashFreq: "keep", flashSize: "keep",
      eraseAll: false, compress: true,
      reportProgress: (index, written, total) => progress(written / total),
    });
    progress(1);
    log("Written; restarting the Diptyx");
    await loader.writeReg(RTC_CNTL_OPTION1, 0);
    const options0 = await loader.readReg(RTC_CNTL_OPTIONS0);
    try {
      await loader.writeReg(RTC_CNTL_OPTIONS0, (options0 | SW_SYS_RST) >>> 0);
    } catch {
      // The chip resets before it answers.
    }
    status(`Installed ${chosen.version}. The Diptyx restarts in a few seconds; if it stays ` +
      "blank, unplug it, wait 20 seconds, and start it with its power button.", "done");
  } finally {
    try {
      await transport.disconnect();
    } catch {
      // The port went away with the reset.
    }
  }
}

async function connect() {
  $("connect").disabled = true;
  try {
    const port = await navigator.serial.requestPort({ filters: [{ usbVendorId: ESPRESSIF }] });
    if (port.getInfo().usbProductId === BOOTLOADER) {
      await install(port);
      return;
    }
    // The firmware is running: a 1200 bps line coding sends it to the bootloader.
    log("Asking the Diptyx to restart into its bootloader");
    await port.open({ baudRate: 1200 });
    await new Promise((resolve) => setTimeout(resolve, 200));
    await port.close();
    status("The Diptyx is restarting into its bootloader. Choose it again, as " +
      "\"USB JTAG/serial debug unit\", once the button below appears.");
    await new Promise((resolve) => setTimeout(resolve, 3000));
    $("bootloader").hidden = false;
  } catch (error) {
    if (error.name !== "NotFoundError") status(error.message, "error");
    else status("No device was chosen.");
  } finally {
    $("connect").disabled = !chosen;
  }
}

async function chooseBootloader() {
  $("bootloader").hidden = true;
  $("connect").disabled = true;
  try {
    const port = await navigator.serial.requestPort({
      filters: [{ usbVendorId: ESPRESSIF, usbProductId: BOOTLOADER }],
    });
    await install(port);
  } catch (error) {
    if (error.name === "NotFoundError") {
      status("The bootloader was not chosen. If it was not listed, the Diptyx's firmware cannot " +
        "restart into it: put the Diptyx into flash mode by hand, as described below.", "error");
    } else {
      status(error.message, "error");
    }
  } finally {
    $("connect").disabled = !chosen;
  }
}

$("unsupported").hidden = "serial" in navigator;
$("connect").addEventListener("click", connect);
$("bootloader").addEventListener("click", chooseBootloader);
$("file").addEventListener("change", async (event) => {
  const file = event.target.files[0];
  if (!file) return;
  try {
    choose(file.name, new Uint8Array(await file.arrayBuffer()));
  } catch (error) {
    status(error.message, "error");
  }
});
listReleases();
