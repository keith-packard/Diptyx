# SPDX-License-Identifier: MIT
#
# Copyright © 2026 Keith Packard
#
# Permission is hereby granted, free of charge, to any person obtaining a copy of this
# software and associated documentation files (the "Software"), to deal in the Software
# without restriction, including without limitation the rights to use, copy, modify, merge,
# publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
# to whom the Software is furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all copies or
# substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
# PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
# FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
# OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
# DEALINGS IN THE SOFTWARE.

"""The firmware's console: finding the device, and the commands it takes.

The firmware takes commands as line coding (baud rate) changes on the CDC port (RATES);
the rate is set, then set back to 115200. It also reads lines sent on the port: "press
NAME" queues a button press. The 38400 bps screen dump arrives as FBDUMP lines, which
pages() turns into the two pages' rows.
"""

import os
import re
import struct
import sys
import time
import zlib

import serial

from . import env

VENDOR = 0x303a  # Espressif; the firmware is 303a:4003, the ROM bootloader 303a:1001


CONSOLE_INTERFACE = 0  # the firmware's USB interfaces: the console, then the 9P file server
FILES_INTERFACE = 2
# The names the firmware gives those interfaces (its USB string descriptors)
INTERFACE_NAMES = {"Diptyx serial debug": CONSOLE_INTERFACE, "Diptyx files": FILES_INTERFACE}


def _interface(tty):
    """The USB interface number of a tty (such as ttyACM1), from sysfs, or None."""
    try:
        with open(f"/sys/class/tty/{os.path.basename(tty)}/device/bInterfaceNumber") as f:
            return int(f.read(), 16)
    except (OSError, ValueError):
        return None


def _port_interface(info):
    """The USB interface number of a port pyserial lists, on any system, or None.

    By the name the firmware gives the interface, which pyserial reads on Linux and macOS;
    from sysfs on Linux; from the location, which ends in ":CONFIG.INTERFACE" on Linux and
    Windows (on macOS it names only the device); and, on macOS, from the device's name,
    /dev/cu.usbmodemSERIALN, where N is the interface's number plus one."""
    if info.interface in INTERFACE_NAMES:
        return INTERFACE_NAMES[info.interface]
    number = _interface(info.device)
    if number is not None:
        return number
    if info.location and ":" in info.location:
        tail = info.location.rsplit(":", 1)[1]
        if "." in tail and tail.rsplit(".", 1)[1].isdigit():
            return int(tail.rsplit(".", 1)[1])
    name = os.path.basename(info.device)
    if name.startswith("cu.usbmodem") and name[-1:].isdigit():
        return int(name[-1]) - 1
    return None


def _port_for(interface):
    """The Diptyx's serial port on the given USB interface.

    $DUODECIMO_PORT names a port, perhaps a link in a directory of mirrored device nodes;
    when the node it names is another of the Diptyx's interfaces, its sibling in the same
    directory on the interface wanted is used. Without it, the Espressif port on that
    interface; firmware before the 9P server has only the console, and the ROM bootloader
    one port, which serves as the console."""
    named = env.get("PORT")
    if named:
        real = os.path.realpath(named)
        found = _interface(real)
        if found is None or found == interface:
            return named if interface == CONSOLE_INTERFACE or found == interface else None
        folder = os.path.dirname(real)
        for name in sorted(os.listdir(folder)):
            if name.startswith("ttyACM") and _interface(name) == interface:
                return os.path.join(folder, name)
        return None
    from serial.tools import list_ports
    ports = [info for info in list_ports.comports() if info.vid == VENDOR]
    for info in sorted(ports, key=lambda info: info.device):
        number = _port_interface(info)
        if number == interface:
            return info.device
    if interface == CONSOLE_INTERFACE and len(ports) == 1:
        return ports[0].device  # the ROM bootloader's port, or firmware with only the console
    return None


def find_port():
    """The Diptyx's console port."""
    return _port_for(CONSOLE_INTERFACE)


def find_files_port():
    """The Diptyx's 9P file server port, or None (firmware before 9P has none)."""
    return _port_for(FILES_INTERFACE)


# The ESP32-C3's own USB-Serial/JTAG port, which the X3's firmware has as its only port.
SERIAL_JTAG = 0x1001


def find_x3_port():
    """The X3's console port, whose "9p" command lends it to a 9P session, or None: an
    Espressif USB-Serial/JTAG port ($DUODECIMO_X3_PORT names one outside /dev). A Diptyx in
    its ROM bootloader has such a port too, but then also no files port, and does not answer."""
    if env.get("X3_PORT"):
        return env.get("X3_PORT")
    ports = [info for info in list_ports.comports() if info.vid == VENDOR and info.pid == SERIAL_JTAG]
    return sorted(ports, key=lambda info: info.device)[0].device if ports else None


def require_port(port=None):
    """The port given, else the one found, else exit saying no Diptyx is attached."""
    port = port or find_port()
    if not port:
        sys.exit("no Diptyx found on USB: connect it and turn it on")
    return port


def find_disk():
    """The block device of the card in USB drive mode, found by the vendor and model the
    firmware reports ("Diptyx", "E-reader"), or None. It is looked for in /dev, and beside
    $DUODECIMO_PORT when that names a port outside /dev."""
    import glob
    roots = ["/dev"]
    if env.get("PORT"):
        roots.append(os.path.dirname(env.get("PORT")))
    for block in sorted(glob.glob("/sys/block/sd*")):
        try:
            vendor = open(f"{block}/device/vendor").read().strip()
            model = open(f"{block}/device/model").read().strip()
            size = int(open(f"{block}/size").read())
        except OSError:
            continue
        if vendor == "Diptyx" and model == "E-reader" and size > 0:
            name = os.path.basename(block)
            for root in roots:
                if os.path.exists(os.path.join(root, name)):
                    return os.path.join(root, name)
    return None


def mount_point(device):
    """Where a block device is mounted, or None."""
    try:
        for line in open("/proc/mounts"):
            fields = line.split()
            if fields[0] == device or os.path.realpath(fields[0]) == os.path.realpath(device):
                return fields[1].replace("\\040", " ")
    except OSError:
        pass
    return None


def card_mount():
    """Where the kernel has the Diptyx's card mounted over 9P (as duodecimo mount and
    mount.duodecimo mount it, from the source "duodecimo", or "diptyx" before the rename), or
    None. While it is, the kernel holds the file server's port."""
    try:
        for line in open("/proc/self/mountinfo"):
            fields = line.split()
            rest = fields[fields.index("-") + 1:]
            if rest[:1] == ["9p"] and rest[1:2] in ([env.NAME], [env.OLD_NAME]):
                return re.sub(r"\\([0-7]{3})", lambda m: chr(int(m.group(1), 8)), fields[4])
    except (OSError, ValueError, IndexError):
        pass
    return None


SD_TAG = "SD_DIAG"  # the SD mount record's log tag (src/sdDiagnostics.cpp)
RATES = {"bootloader": 1200, "standby": 600, "sd-record": 2400, "transfer": 4800, "screens": 38400}
BUTTONS = ["pageleft", "pageright", "up", "down", "left", "right", "middle"]

# a page as Renderer::drawPixel stores it: 480 by 648 portrait, one bit per pixel
WIDTH, HEIGHT = 480, 648


def send(port, rate, listen=0.0, until=None):
    """Change the line coding to rate and back, returning what the device prints."""
    s = serial.Serial()
    s.port = port
    s.baudrate = 115200
    s.timeout = 0.2
    s.open()
    s.read(1 << 20)  # discard the log so far
    s.baudrate = rate
    time.sleep(0.1)
    out = b""
    try:
        s.baudrate = 115200
        deadline = time.monotonic() + listen
        while time.monotonic() < deadline and not (until and until in out):
            out += s.read(65536)
    except (OSError, serial.SerialException):
        pass  # the device reset or left the bus, as bootloader and standby do
    finally:
        try:
            s.close()
        except (OSError, serial.SerialException):
            pass
    return out


def png(path, rows):
    raw = b"".join(b"\x00" + bytes(row) for row in rows)
    chunk = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n"
                + chunk(b"IHDR", struct.pack(">IIBBBBB", len(rows[0]), len(rows), 8, 0, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


# A pixel's level of ink, from its low and high planes' bits, drawn at the grays the panels
# showed: white, light gray, dark gray, black.
GRAYS = {(0, 0): 255, (0, 1): 170, (1, 0): 85, (1, 1): 0}


def pages(log):
    """Decode the FBDUMP lines' pages, returning {"L": rows, "R": rows} for those present:
    in black and white, or in four levels when the firmware also sent the high planes (l, r)."""
    size = WIDTH * HEIGHT // 8
    bufs = {name: bytearray(size) for name in "LRlr"}
    seen = set()
    gray = False   # FBDUMP GRAY: the high planes follow, blank where they send no lines
    for line in log.decode("ascii", "replace").splitlines():
        p = line.split()
        if p == ["FBDUMP", "GRAY"]:
            gray = True
        if len(p) == 4 and p[0] == "FBDUMP" and p[1] in bufs:
            offset, data = int(p[2]), bytes.fromhex(p[3])
            bufs[p[1]][offset:offset + len(data)] = data
            seen.add(p[1])
    out = {}
    for name in sorted(seen & {"L", "R"}):
        low, high = bufs[name], bufs[name.lower()] if gray else bufs[name]
        rows = []
        for y in range(HEIGHT):
            row = bytearray(WIDTH)
            for x in range(WIDTH):
                fx = WIDTH - 1 - x
                at, bit = y // 8 + fx * (HEIGHT // 8), 1 << (7 - y % 8)
                row[x] = GRAYS[(1 if low[at] & bit else 0, 1 if high[at] & bit else 0)]
            rows.append(row)
        out[name] = rows
    return out


def screens(log, prefix):
    """Write the FBDUMP lines' left and right pages as prefix-L.png and prefix-R.png."""
    found = pages(log)
    for name, rows in found.items():
        png(f"{prefix}-{name}.png", rows)
        print(f"{prefix}-{name}.png")
    return bool(found)


def send_line(port, line):
    """Send one console line to the firmware."""
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = port, 115200, 0.2
    s.open()
    time.sleep(0.3)  # a line sent as the port opens can be lost
    try:
        s.write(f"{line}\n".encode())
        s.flush()
    finally:
        s.close()


QUESTION = ("the Diptyx is asking whether to charge or connect: answer it on the device "
            "(page left charges), or with: duodecimo dev press pageleft")


def status(port, timeout=2.0):
    """The firmware's answer to "status" as a dictionary (phase, state, usb, web, calibre,
    version), or None from firmware without the command or a device that does not answer."""
    try:
        s = serial.Serial()
        s.port, s.baudrate, s.timeout = port, 115200, 0.2
        s.open()
    except (OSError, serial.SerialException):
        return None
    try:
        time.sleep(0.3)
        s.read(1 << 20)  # the log so far
        for attempt in range(2):  # the first line after opening is sometimes lost
            s.write(b"status\n")
            s.flush()
            out = b""
            deadline = time.monotonic() + timeout / 2
            while time.monotonic() < deadline:
                out += s.read(4096)
                for line in out.decode("utf-8", "replace").splitlines():
                    if line.startswith("status: "):
                        return dict(f.split("=", 1) for f in line[8:].split() if "=" in f)
    except (OSError, serial.SerialException):
        pass
    finally:
        s.close()
    return None


def ask(port, line, prefix, timeout=4.0, tries=2):
    """Send a console line and return the first line of the answer starting with prefix (its
    rest), or None if nothing answers. The line is sent again once (tries), as the first line
    after opening is sometimes lost: only for commands that may safely run twice."""
    try:
        s = serial.Serial()
        s.port, s.baudrate, s.timeout = port, 115200, 0.2
        s.open()
    except (OSError, serial.SerialException):
        return None
    try:
        time.sleep(0.3)
        s.read(1 << 20)  # the log so far
        for attempt in range(tries):
            s.write(f"{line}\n".encode())
            s.flush()
            out = b""
            deadline = time.monotonic() + timeout / tries
            while time.monotonic() < deadline:
                out += s.read(4096)
                for answer in out.decode("utf-8", "replace").splitlines():
                    if answer.startswith(prefix):
                        return answer[len(prefix):]
    except (OSError, serial.SerialException):
        pass
    finally:
        s.close()
    return None


def screen(port, timeout=15.0):
    """What the screen shows, from the firmware's "screen" line, as a dictionary: mode (menu,
    reading, book menu, transfer, manual, question, or starting), with a menu's title,
    selected index, and items, or a book's title and page. None if nothing answers."""
    import json
    try:
        s = serial.Serial()
        s.port, s.baudrate, s.timeout = port, 115200, 0.2
        s.open()
    except (OSError, serial.SerialException):
        return None
    try:
        time.sleep(0.3)
        s.read(1 << 20)  # the log so far
        deadline = time.monotonic() + timeout
        sent = 0
        out = b""
        while time.monotonic() < deadline:
            if sent < 2 and time.monotonic() > deadline - timeout + sent * 1.5:
                s.write(b"screen\n")  # again once: the first line after opening is sometimes lost
                s.flush()
                sent += 1
            out += s.read(65536)
            for line in out.decode("utf-8", "replace").splitlines():
                if line.startswith("screen: {") and line.endswith("}"):
                    return json.loads(line[8:])
    except (OSError, serial.SerialException, ValueError):
        pass
    finally:
        s.close()
    return None


def describe_screen(shown, everything=False):
    """The screen as lines of text, the selected item marked with >: a menu's items on the
    screen, or with everything all of them."""
    mode = shown.get("mode")
    if mode == "menu":
        lines = [f"menu: {shown.get('title')}"]
        first, end = (shown.get("shown") or [-1, -1])[:2]
        for i, item in enumerate(shown.get("items", [])):
            mark = ">" if i == shown.get("selected") else " "
            text = item.get("name", "")
            if item.get("choices") and item.get("kind") == "choice":
                text = " / ".join(item["choices"])
            if "value" in item:
                text += f": {item['value']}" + (" (open)" if item.get("open") else "")
            details = " | ".join(item[k] for k in ("description", "extra") if item.get(k))
            on = first < 0 or first <= i < end
            if on or everything:
                lines.append(f"{mark} {i:2} {text}" + (f"  -- {details}" if details else "") + ("" if on else "  (not shown)"))
                if item.get("open") and item.get("choices"):
                    for j, choice in enumerate(item["choices"]):
                        lines.append(f"      {'*' if j == item.get('choice') else ' '} {j:2} {choice}")
        count = len(shown.get("items", []))
        if not everything and first >= 0 and (first > 0 or end < count):
            lines.append(f"   ({first} before and {max(0, count - end)} after these; --all lists them)")
        return lines
    if mode in ("reading", "book menu"):
        lines = [f"{mode}: {shown.get('book')}, page {shown.get('page')} of {shown.get('pages')}"]
        for i, item in enumerate(shown.get("items", [])):
            lines.append(f"{'>' if i == shown.get('selected') else ' '} {i:2} {item}")
        if shown.get("listLength"):
            lines.append(f"  list: {shown.get('listSelected')} of {shown.get('listLength')}")
        return lines
    return [str(mode)]


def press(port, buttons, interval):
    """Press buttons in turn, interval seconds apart, as the firmware's console takes them,
    resending a press until the firmware says it queued it: the first line after the port
    opens, or while the firmware is starting, can be lost."""
    s = serial.Serial()
    s.port = port
    s.baudrate = 115200
    s.timeout = 0.2
    s.open()
    time.sleep(0.3)
    try:
        for i, button in enumerate(buttons):
            if i:
                time.sleep(interval)
            for attempt in range(5):
                s.read(1 << 20)
                s.write(f"press {button}\n".encode())
                s.flush()
                out = b""
                deadline = time.monotonic() + 1.0
                while time.monotonic() < deadline and f"press {button}: queued".encode() not in out:
                    out += s.read(4096)
                if f"press {button}: queued".encode() in out:
                    break
    finally:
        s.close()
