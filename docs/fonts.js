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

// Install font collections on a Diptyx's SD card, through the File System Access API: the
// card is opened as a drive, and the chosen collections are written into its fonts folder.
// Listing and unpacking the collections is fonts-install.js's, which the Diptyx's own web
// page also uses to install them over Wi-Fi.

import { FONTS as RAW, chooser, install as installFonts } from "./fonts-install.js";

// Where the collections are: the font-collections branch, or a copy given as ?fonts=URL,
// for testing.
const FONTS = new URLSearchParams(location.search).get("fonts") || RAW;
const ESPRESSIF = 0x303a;
const BOOTLOADER = 0x1001;
const $ = (id) => document.getElementById(id);
let collections = null; // { index, chosen } once listed
let card = null;        // the drive's root folder, once opened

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

async function listCollections() {
  try {
    collections = await chooser($("collections"), { base: FONTS, onChange: updateInstall });
  } catch (error) {
    $("collections").innerHTML = `<p class="warning">The collections could not be loaded (${error.message}).</p>`;
  }
}

function updateInstall() {
  $("install").disabled = !card || !collections || collections.chosen().length === 0;
}

// A 4800 bps line coding change on the console asks the firmware for USB drive mode.
async function connect() {
  try {
    const port = await navigator.serial.requestPort({ filters: [{ usbVendorId: ESPRESSIF }] });
    if (port.getInfo().usbProductId === BOOTLOADER) {
      status("The Diptyx is in its bootloader. Unplug it, start it with its power button, and connect again.", "error");
      return;
    }
    await port.open({ baudRate: 4800 });
    await new Promise((resolve) => setTimeout(resolve, 200));
    await port.close();
    log("Asked the Diptyx for USB drive mode");
    status("The Diptyx is switching to USB drive mode. When the DIPTYX drive appears on your computer, choose \"Open the drive\".");
  } catch (error) {
    status(error.name === "NotFoundError" ? "No device was chosen." : error.message, error.name === "NotFoundError" ? "" : "error");
  }
}

async function openDrive() {
  try {
    const folder = await window.showDirectoryPicker({ id: "diptyx", mode: "readwrite" });
    // The card itself, as fonts and hyphenation go in folders at its top.
    let isCard = false;
    for await (const name of folder.keys()) if (name === "book_data") isCard = true;
    if (!isCard && !confirm(`"${folder.name}" has no book_data folder, so it may not be the Diptyx's card (choose the DIPTYX drive itself, not a folder in it). Install into it anyway?`)) return;
    card = folder;
    status(`Opened ${folder.name}.`);
    log(`Opened ${folder.name}`);
    updateInstall();
  } catch (error) {
    if (error.name !== "AbortError") status(error.message, "error");
  }
}

async function install() {
  $("install").disabled = true;
  try {
    // Each collection's folders are the card's: fonts, hyphenation, and their licenses.
    const folders = new Map();
    const open = async (path) => {
      if (!folders.has(path)) {
        let handle = card;
        for (const part of path.split("/")) handle = await handle.getDirectoryHandle(part, { create: true });
        folders.set(path, handle);
      }
      return folders.get(path);
    };
    const write = async (folder, name, data) => {
      const out = await (await (await open(folder)).getFileHandle(name, { create: true })).createWritable();
      await out.write(data);
      await out.close();
    };
    const written = await installFonts(collections.chosen(), collections.index, write, { base: FONTS, status, progress, log });
    status(`Wrote ${written} files to the card. Eject the DIPTYX drive, and the Diptyx restarts with them.`, "done");
  } catch (error) {
    status(error.message, "error");
  } finally {
    updateInstall();
  }
}

const canWrite = "showDirectoryPicker" in window;
$("unsupported").hidden = canWrite;
$("open").disabled = !canWrite;
$("connect").disabled = !("serial" in navigator);
$("connect").addEventListener("click", connect);
$("open").addEventListener("click", openDrive);
$("install").addEventListener("click", install);
listCollections();
