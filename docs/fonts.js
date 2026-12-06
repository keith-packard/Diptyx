// Install font collections on a Diptyx's SD card, through the File System Access API.
//
// The collections are zips built by tools/build-fonts.py and listed in fonts/index.json,
// kept on the repository's font-collections branch, out of the firmware's history, and
// fetched through raw.githubusercontent.com, which allows cross-origin requests; each holds
// fonts/ and fonts/licenses/. Microsoft's core fonts for the web come as their
// original installers, which their EULA lets us copy unchanged; the fonts are taken out of
// the installers' cabinets here, in the reader's browser, once the reader accepts the EULA,
// and written under their own names, which the EULA forbids changing.

import { findCabinet, readCabinet } from "./cab.js";

// Where the collections are: the font-collections branch, or a copy given as ?fonts=URL,
// for testing.
const FONTS = new URLSearchParams(location.search).get("fonts") ||
  "https://raw.githubusercontent.com/keith-packard/Diptyx/font-collections/fonts/";
const ESPRESSIF = 0x303a;
const BOOTLOADER = 0x1001;
const $ = (id) => document.getElementById(id);
let index = null;
let card = null;      // the drive's root folder, once opened
let eulaAccepted = false;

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

const megabytes = (n) => `${(n / 1048576).toFixed(1)} MB`;

async function fetchBytes(url) {
  const response = await fetch(url);
  if (!response.ok) throw new Error(`${url}: HTTP ${response.status}`);
  return new Uint8Array(await response.arrayBuffer());
}

// The files in a zip, each { name, data }, read from its central directory.
async function readZip(zip) {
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

async function writeFile(folder, name, data) {
  const handle = await folder.getFileHandle(name, { create: true });
  const out = await handle.createWritable();
  await out.write(data);
  await out.close();
}

function checkbox(id, label, detail, disabled = false) {
  const row = document.createElement("label");
  row.className = "release pick";
  row.innerHTML = `<input type="checkbox"><span><strong></strong><span class="muted"></span></span>`;
  const box = row.querySelector("input");
  box.id = id;
  box.disabled = disabled;
  row.querySelector("strong").textContent = label;
  row.querySelector(".muted").textContent = detail;
  box.addEventListener("change", updateInstall);
  return row;
}

async function listCollections() {
  const box = $("collections");
  try {
    index = await (await fetch(`${FONTS}index.json`)).json();
  } catch (error) {
    box.innerHTML = `<p class="warning">The collections could not be loaded (${error.message}).</p>`;
    return;
  }
  box.replaceChildren();
  for (const c of index.collections) {
    const count = c.families.reduce((n, f) => n + f.files.length, 0);
    const row = checkbox(`c-${c.id}`, `${c.title} (${count} fonts, ${megabytes(c.size)})`, c.description);
    const link = document.createElement("a");
    link.href = `${FONTS}${c.file}`;
    link.textContent = "Download the zip";
    row.querySelector("span").append(document.createElement("br"), link);
    box.append(row);
  }
  const ms = index.microsoft;
  const size = ms.installers.reduce((n, i) => n + i.size, 0);
  const row = checkbox("c-microsoft", `${ms.title} (${megabytes(size)})`, ms.description, true);
  const eula = document.createElement("details");
  eula.innerHTML = `<summary>Microsoft's license agreement, which these fonts need you to accept</summary>
    <pre id="eula-text">Loading…</pre>
    <label><input type="checkbox" id="eula-accept" disabled> I accept Microsoft's license agreement</label>`;
  eula.addEventListener("toggle", async () => {
    if (!eula.open || $("eula-text").dataset.loaded) return;
    const bytes = await fetchBytes(`${FONTS}${ms.eula}`);
    $("eula-text").textContent = new TextDecoder("windows-1252").decode(bytes);
    $("eula-text").dataset.loaded = "1";
    $("eula-accept").disabled = false;
  });
  row.querySelector("span").append(eula);
  box.append(row);
  $("eula-accept").addEventListener("change", (event) => {
    eulaAccepted = event.target.checked;
    $("c-microsoft").disabled = !eulaAccepted;
    if (!eulaAccepted) $("c-microsoft").checked = false;
    updateInstall();
  });
}

function chosen() {
  if (!index) return [];
  const picks = index.collections.filter((c) => $(`c-${c.id}`).checked);
  if (eulaAccepted && $("c-microsoft").checked) picks.push({ id: "microsoft" });
  return picks;
}

function updateInstall() {
  $("install").disabled = !card || chosen().length === 0;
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
    let isCard = folder.name.toLowerCase() === "fonts";
    for await (const name of folder.keys()) if (name === "book_data") isCard = true;
    if (!isCard && !confirm(`"${folder.name}" has no book_data folder, so it may not be the Diptyx's card. Put the fonts in its fonts folder anyway?`)) return;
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
    const fonts = card.name.toLowerCase() === "fonts" ? card : await card.getDirectoryHandle("fonts", { create: true });
    const licenses = await fonts.getDirectoryHandle("licenses", { create: true });
    const picks = chosen();
    let written = 0;
    for (const [n, pick] of picks.entries()) {
      progress(n / picks.length);
      if (pick.id === "microsoft") {
        const ms = index.microsoft;
        for (const installer of ms.installers) {
          status(`Unpacking ${installer.file}…`);
          const files = readCabinet(findCabinet(await fetchBytes(`${FONTS}microsoft/${installer.file}`)));
          for (const file of files.filter((f) => /\.ttf$/i.test(f.name))) {
            await writeFile(fonts, file.name, file.data);
            log(`fonts/${file.name}`);
            written++;
          }
        }
        await writeFile(licenses, "microsoft-eula.txt", await fetchBytes(`${FONTS}${ms.eula}`));
        continue;
      }
      status(`Downloading ${pick.title}…`);
      for (const file of await readZip(await fetchBytes(`${FONTS}${pick.file}`))) {
        const [top, sub, name] = file.name.split("/");
        if (top !== "fonts") continue;
        if (name) await writeFile(licenses, name, file.data);
        else {
          await writeFile(fonts, sub, file.data);
          written++;
        }
        log(file.name);
      }
    }
    progress(1);
    status(`Wrote ${written} fonts to the fonts folder. Eject the DIPTYX drive, and the Diptyx restarts with them.`, "done");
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
