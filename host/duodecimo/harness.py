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

"""Drive a connected Diptyx from the host, for tests and for pictures of the interface.

One Device holds the firmware's USB console open: a thread keeps every line it prints,
so a test waits for what the firmware says rather than sleeping. The firmware reads
"press NAME" lines on the port as button presses, answers each with its number
("press NAME: queued #N"), and prints "ready N" once the action for press N and its display
update are done; it prints "USB question: ..." when it asks charge or connect at boot.
"show NAME" draws a notice without entering its mode, "chapter N" opens a chapter of the
book being read, and "set NAME=VALUE" changes a setting by its menu item's name.

    with Device() as d:
        d.flash()                  # write the build ($DUODECIMO_BUILD) and wait for the firmware
        d.answer_usb("charge")     # if it asks
        d.press("pageright")       # and wait for its "ready"
        d.capture("out/spread")    # out/spread.png, both pages

The console is found as the other commands find it (console.find_port; $DUODECIMO_PORT
overrides). Screens are dumped by the 38400 bps line coding change (console.RATES).
"""

import glob
import os
import re
import subprocess
import sys
import threading
import time

import serial

from . import capture as shot
from . import console as cmd

VENDOR = "303a"

# "ready", with the number of the last press acted on since keithp4's console protocol
READY = r"\bready( \d+)?$"


def usb_enumerations():
    """What identifies the Diptyx's current USB connection, to tell when it has enumerated
    anew: on Linux each Espressif device's bus path and device number (which a new
    enumeration changes); elsewhere its serial ports, which vanish across a reset."""
    found = set()
    for path in glob.glob("/sys/bus/usb/devices/*/idVendor"):
        try:
            with open(path) as f:
                if f.read().strip() != VENDOR:
                    continue
            with open(os.path.join(os.path.dirname(path), "devnum")) as f:
                found.add((os.path.dirname(path), f.read().strip()))
        except OSError:
            continue
    if found or os.path.isdir("/sys/bus/usb"):
        return found
    from serial.tools import list_ports
    return {(p.device, p.location) for p in list_ports.comports() if p.vid == int(VENDOR, 16)}


class DeviceLost(ConnectionError):
    """The console's port failed while waiting: the device reset (a crash) or left the bus."""


class Device:
    def __init__(self, port=None, log=None):
        # The console's port; None finds it each time it is opened, as it may change name
        self.port = port
        self.log = log  # a file the console's lines are copied to, if any
        self.lines = []
        self.cond = threading.Condition()
        self.serial = None
        self.thread = None
        self.stopping = False
        self.lost = False  # the port failed: the device reset or left the bus

    def __enter__(self):
        self.open()
        return self

    def __exit__(self, *exc):
        self.close()

    # ---- the connection ----

    def open(self, timeout=30):
        deadline = time.monotonic() + timeout
        while True:
            try:
                s = serial.Serial()
                s.port = self.port or cmd.find_port()
                if not s.port:
                    raise serial.SerialException("no Diptyx console found")
                s.baudrate = 115200
                s.timeout = 0.1
                # A firmware that stops taking console input blocks writes; fail rather than hang.
                s.write_timeout = 10
                s.open()
                break
            except (OSError, serial.SerialException):
                if time.monotonic() > deadline:
                    raise
                time.sleep(0.2)
        self.serial = s
        self.stopping = False
        self.lost = False
        self.thread = threading.Thread(target=self._read, daemon=True)
        self.thread.start()
        self.ping()

    def ping(self, tries=3):
        """Make sure the console is listening ("ping", answered "pong" at once), as the first
        line sent after connecting is sometimes lost; True if it answered. Firmware before
        the command does not answer, which costs a second a try."""
        for _ in range(tries):
            since = self.mark()
            try:
                self._send("ping")
                self.wait_for(r"^pong", since=since, timeout=1)
                return True
            except (TimeoutError, OSError, serial.SerialException):
                pass
        return False

    def close(self):
        self.stopping = True
        if self.thread:
            self.thread.join(2)
        if self.serial:
            try:
                self.serial.close()
            except (OSError, serial.SerialException):
                pass
        self.serial = self.thread = None

    def _read(self):
        partial = b""
        while not self.stopping:
            try:
                data = self.serial.read(65536)
            except (OSError, serial.SerialException):
                # the device reset or left the bus; waits end at once rather than time out
                with self.cond:
                    self.lost = not self.stopping
                    self.cond.notify_all()
                break
            if not data:
                continue
            partial += data
            *complete, partial = partial.split(b"\n")
            if complete:
                with self.cond:
                    for line in complete:
                        text = line.decode("utf-8", "replace").rstrip("\r")
                        self.lines.append(text)
                        if self.log and not text.startswith("FBDUMP"):
                            self.log.write(text + "\n")
                    self.cond.notify_all()
        if self.log:
            self.log.flush()

    def mark(self):
        """The position in the log that a later wait looks after."""
        with self.cond:
            return len(self.lines)

    def wait_for(self, pattern, since=None, timeout=60):
        """The first line after since matching the regular expression; TimeoutError if none."""
        regex = re.compile(pattern)
        start = self.mark() if since is None else since
        deadline = time.monotonic() + timeout
        with self.cond:
            while True:
                for i in range(start, len(self.lines)):
                    if regex.search(self.lines[i]):
                        return self.lines[i]
                start = len(self.lines)
                if self.lost:
                    raise DeviceLost(f"the device reset or left the bus waiting for {pattern!r}")
                left = deadline - time.monotonic()
                if left <= 0:
                    raise TimeoutError(f"no line matching {pattern!r} in {timeout} s")
                self.cond.wait(left)

    # ---- the device ----

    def flash(self, image=None, full=False):
        """Write the build (or an image at 0x10000) and wait for the firmware's console."""
        before = usb_enumerations()
        self.close()
        args = [sys.executable, "-m", "duodecimo", "dev", "flash"]
        if image:
            args += ["--image", image]
        if full:
            args.append("--full")
        subprocess.run(args, check=True, stdout=subprocess.DEVNULL)
        self.reconnect(before)

    def reconnect(self, before=None, timeout=60):
        """Wait for the device to enumerate anew (a node not in before), then open it."""
        before = usb_enumerations() if before is None else before
        deadline = time.monotonic() + timeout
        while not (usb_enumerations() - before and (self.port or cmd.find_port()) and
                   os.path.exists(self.port or cmd.find_port())):
            if time.monotonic() > deadline:
                raise TimeoutError("the device did not come back")
            time.sleep(0.1)
        self.open()

    def transfer(self, timeout=60):
        """Enter file transfer mode and return the card's partition, ready for mtools."""
        before = usb_enumerations()
        self.serial.baudrate = cmd.RATES["transfer"]
        time.sleep(0.1)
        try:
            self.serial.baudrate = 115200
        except (OSError, serial.SerialException):
            pass
        self.close()
        deadline = time.monotonic() + timeout
        while not (cmd.find_disk() and os.path.exists(cmd.find_disk() + "1")):
            if time.monotonic() > deadline:
                raise TimeoutError("the card did not appear")
            time.sleep(0.2)
        partition = cmd.find_disk() + "1"
        self._before_eject = before
        return partition

    def eject(self, timeout=60):
        """Hand the card back to the firmware, which restarts, and reconnect."""
        before = usb_enumerations()
        subprocess.run(["sync"])
        disk = cmd.find_disk()
        if disk:
            subprocess.run(["eject", "-F", "-s", disk], check=False)
        self.reconnect(before, timeout)

    def answer_usb(self, choice="charge", timeout=30):
        """Answer the charge-or-connect question at boot, if it is asked (not when a computer
        mounting the card has answered it)."""
        try:
            self.wait_for(r"USB question", since=0, timeout=timeout)
        except TimeoutError:
            return False
        with self.cond:
            latest = [l for l in self.lines if "USB question" in l][-1]
        if "pageleft charges" not in latest:
            return False
        since = self.mark()
        self._press("pageleft" if choice == "charge" else "pageright")
        if choice == "charge":
            self.wait_for(READY, since=since, timeout=180)
        return True

    def restart(self, timeout=90, standby=False):
        """Restart the firmware (the console's "restart", or with standby, or on firmware
        without it, the standby cycle: 600 bps, standby with a three-second timer wakeup),
        reconnect, and answer the boot question if it is asked. Returns the milliseconds from
        boot to the main loop's first "ready", by the firmware's own log time."""
        before = usb_enumerations()
        try:
            if standby:
                raise OSError
            self._send("restart")
            deadline = time.monotonic() + 3
            while not self.lost and time.monotonic() < deadline:
                time.sleep(0.05)
            if not self.lost:
                raise OSError
        except (OSError, serial.SerialException, TimeoutError):
            try:
                self.serial.baudrate = cmd.RATES["standby"]
                time.sleep(0.1)
                self.serial.baudrate = 115200
            except (OSError, serial.SerialException):
                pass
        self.close()
        since = self.mark()          # lines from before the restart stay; read only newer ones
        self.reconnect(before, timeout)
        line = self.wait_for(r"USB question: pageleft charges|\bready( \d+)?$", since=since, timeout=timeout)
        if "USB question" in line:
            self._press("pageleft")
            line = self.wait_for(READY, since=since, timeout=timeout)
        m = re.search(r"\((\d+)\)", line)
        return int(m.group(1)) if m else None

    def wait_running(self, stall=60):
        """Wait until startup is over and the main loop runs (status' phase=running), for as
        long as startup makes progress (status' startup=STEP:COUNT changes): the first boot
        after a new firmware rebuilds the library index and may repaginate the open book,
        which can take minutes. Startup making no progress for stall seconds is an error."""
        last, moved = None, time.monotonic()
        while True:
            fields = self.status()["status"]
            if fields.get("phase") == "running":
                return
            progress = fields.get("startup")
            if progress != last:
                last, moved = progress, time.monotonic()
            elif time.monotonic() - moved > stall:
                raise TimeoutError(f"startup made no progress for {stall} s, at {progress}")
            time.sleep(2)

    def status(self, timeout=10):
        """The console's "status", parsed: "status" (its key=value fields), "memory"
        (internal and PSRAM, in bytes), "stacks" (each named task's least free stack),
        "startup" (internal RAM free and its largest block at each step of startup), and
        "sleep" (the line as printed)."""
        since = self.mark()
        self._send("status")
        self.wait_for(r"^startup memory:", since=since, timeout=timeout)
        with self.cond:
            lines = self.lines[since:]
        result = {"status": {}, "memory": {}, "stacks": {}, "startup": [], "sleep": ""}
        for line in lines:
            if line.startswith("status: "):
                result["status"] = dict(f.split("=", 1) for f in line[8:].split() if "=" in f)
            elif line.startswith("memory: "):
                m = re.search(r"internal (\d+) free, largest (\d+), DMA largest (\d+), lowest (\d+); "
                              r"PSRAM (\d+) free, largest (\d+)", line)
                if m:
                    keys = ("internal", "largest", "dma_largest", "lowest", "psram", "psram_largest")
                    result["memory"] = dict(zip(keys, map(int, m.groups())))
            elif line.startswith("stacks: least free"):
                # Another task's log line may run into it (the console is shared): the pairs
                # are taken until one breaks.
                words = line.split()[3:]
                for i in range(0, len(words) - 1, 2):
                    m = re.match(r"\d+", words[i + 1])
                    if not m:
                        break
                    result["stacks"][words[i]] = int(m.group())
                    if m.end() < len(words[i + 1]):
                        break
            elif line.startswith("startup memory:"):
                for step in line[len("startup memory:"):].split(","):
                    m = re.match(r"\s*(.+?) (\d+)/(\d+)(?:@\d+ms)?$", step)
                    if m:
                        result["startup"].append((m.group(1), int(m.group(2)), int(m.group(3))))
            elif line.startswith("sleep: "):
                result["sleep"] = line
        return result

    def wifi_status(self, timeout=5):
        """The console's "wifi status": online, connected, clock, and failure (the last
        failure's reason, or "none")."""
        since = self.mark()
        self._send("wifi status")
        line = self.wait_for(r"^wifi: online=", since=since, timeout=timeout)
        fields = {}
        for key in ("online", "connected", "clock"):
            m = re.search(rf"{key}=(\S+)", line)
            fields[key] = m.group(1) if m else ""
        fields["failure"] = line.split("failure=", 1)[1] if "failure=" in line else ""
        return fields

    def shortened(self, since=0):
        """Menu texts the firmware shortened with an ellipsis to fit ("menu: shortened to
        fit: TEXT"), each logged once a boot, since a mark."""
        with self.cond:
            return [l.split("shortened to fit: ", 1)[1] for l in self.lines[since:] if "shortened to fit: " in l]

    def main_menu(self, tries=30):
        """Return to the main menu from wherever the device is: a book, the in-book bar, an
        open picker, or a menu below the main one."""
        for _ in range(tries):
            shown = self.screen()
            mode = shown.get("mode")
            if mode == "menu" and len(shown.get("path", [])) == 1:
                return shown
            if mode == "reading":
                self.press("middle")         # Center leaves a book for its folder
            elif mode == "book menu":
                self.press("down")           # closes the bar (from an item that is not a list)
            elif any(item.get("open") for item in shown.get("items", [])):
                self.press("middle")         # an open picker keeps its value
            else:
                self.press("pageleft")
        raise TimeoutError("could not reach the main menu")

    def select(self, name):
        """Move the shown menu's selection to the item of that name (the console's "select",
        or presses on firmware without it)."""
        since = self.mark()
        self._send(f"select {name}")
        try:
            line = self.wait_for(rf"select {re.escape(name)}: ", since=since, timeout=3)
            if "no such item" in line:
                raise ValueError(f"no {name!r} in {self.screen().get('title')!r}")
            self.wait_ready(since=since)
            return self.screen()
        except TimeoutError:
            pass
        shown = self.screen()
        names = [item.get("name") for item in shown.get("items", [])]
        if name not in names:
            raise ValueError(f"no {name!r} in {shown.get('title')!r}: {names}")
        target, at = names.index(name), shown.get("selected", 0)
        for _ in range(len(names) * 2):
            if at == target:
                return shown
            self.press("down" if target > at else "up")
            shown = self.screen()
            at = shown.get("selected", 0)
        raise TimeoutError(f"could not select {name!r}")

    def open_menu(self, *path):
        """From the main menu, open each named item in turn."""
        self.main_menu()
        for name in path:
            self.select(name)
            self.press("middle")
        return self.screen()

    def ready(self, timeout=180):
        """Wait for the firmware to finish what it is doing (the next "ready")."""
        self.wait_for(READY, since=0 if not self.lines else None, timeout=timeout)

    def busy(self, since=0):
        """The background work the firmware has reported starting ("busy: WHAT") and not yet
        finished ("done: WHAT") in the lines after since."""
        work = []
        with self.cond:
            lines = self.lines[since:]
        for line in lines:
            m = re.search(r"\b(busy|done): (.*)$", line)
            if not m:
                continue
            if m.group(1) == "busy":
                work.append(m.group(2))
            elif m.group(2) in work:
                work.remove(m.group(2))
        return work

    def wait_idle(self, since=0, timeout=300):
        """Wait until the background work reported since has all finished: opening a book,
        its pagination, listing the library, indexing fonts."""
        deadline = time.monotonic() + timeout
        while self.busy(since):
            if time.monotonic() > deadline:
                raise TimeoutError("still busy: " + ", ".join(self.busy(since)))
            time.sleep(0.2)

    def _send(self, line):
        try:
            self.serial.write((line + "\n").encode())
            self.serial.flush()
        except serial.SerialTimeoutException:
            raise TimeoutError(f"the firmware took no console input ({line!r})") from None

    def _press(self, button, tries=5):
        """Send a press until the firmware echoes it as queued (a line can be lost); returns
        its number, which "ready" reports once it is done, or None from older firmware."""
        for _ in range(tries):
            since = self.mark()
            self._send("press " + button)
            try:
                line = self.wait_for(rf"press {button}: queued", since=since, timeout=2)
                m = re.search(r"queued #(\d+)", line)
                return int(m.group(1)) if m else None
            except TimeoutError:
                pass
        raise TimeoutError(f"the firmware did not take press {button}")

    def wait_ready(self, number=None, since=None, timeout=180):
        """Wait for "ready" after since, and when number is given, for the ready that reports
        that press (or a later one) done, rather than one that finished something else."""
        deadline = time.monotonic() + timeout
        start = self.mark() if since is None else since
        while True:
            line = self.wait_for(READY, since=start, timeout=max(0.1, deadline - time.monotonic()))
            m = re.search(r"\bready (\d+)$", line)
            if number is None or not m or int(m.group(1)) >= number:
                return line
            with self.cond:
                start = self.lines.index(line, start) + 1

    def press(self, *buttons, timeout=180):
        """Press each button in turn, waiting for the firmware to be ready after each."""
        for button in buttons:
            if button not in cmd.BUTTONS:
                raise ValueError(f"no button {button}; buttons are {', '.join(cmd.BUTTONS)}")
            since = self.mark()
            number = self._press(button)
            self.wait_ready(number, since=since, timeout=timeout)

    def set(self, name, value, timeout=180):
        """Change a setting by its menu item's name ("set NAME=VALUE"); returns the value set."""
        for _ in range(5):
            since = self.mark()
            self._send(f"set {name}={value}")
            try:
                line = self.wait_for(rf"set {re.escape(name)}=", since=since, timeout=5)
                break
            except TimeoutError:
                pass
        else:
            raise TimeoutError(f"the firmware did not take set {name}")
        # the answer follows the setting's name, after any log prefix
        m = re.search(rf"set {re.escape(name)}=.*?: (.*)$", line)
        result = m.group(1) if m else ""
        if result.startswith("no such"):
            raise ValueError(f"set {name}={value}: {result}")
        self.wait_ready(since=since, timeout=timeout)
        return result

    def get(self, name, timeout=60):
        """A setting's value, as its menu item shows it ("set NAME")."""
        for _ in range(5):
            since = self.mark()
            self._send(f"set {name}")
            try:
                line = self.wait_for(rf"set {re.escape(name)}: ", since=since, timeout=5)
                break
            except TimeoutError:
                pass
        else:
            raise TimeoutError(f"the firmware did not take set {name}")
        m = re.search(rf"set {re.escape(name)}: (.*)$", line)
        value = m.group(1) if m else ""
        if value.startswith("no such"):
            raise ValueError(f"{name}: {value}")
        self.wait_ready(since=since, timeout=timeout)
        return value

    def show(self, name, timeout=180):
        """Have the firmware draw a notice ("show NAME"), and wait until it is done."""
        for _ in range(5):
            since = self.mark()
            self._send("show " + name)
            try:
                line = self.wait_for(rf"show {re.escape(name)}: ", since=since, timeout=2)
                break
            except TimeoutError:
                pass
        else:
            raise TimeoutError(f"the firmware did not take show {name}")
        if "no such notice" in line:
            raise ValueError(f"the firmware has no notice {name}")
        self.wait_for(READY, since=since, timeout=timeout)

    def chapter(self, number, timeout=300):
        """Open a chapter of the book being read, by its place in the book's spine."""
        for _ in range(5):
            since = self.mark()
            self._send(f"chapter {number}")
            try:
                line = self.wait_for(rf"chapter {number}: ", since=since, timeout=timeout)
                break
            except TimeoutError:
                pass
        else:
            raise TimeoutError(f"the firmware did not take chapter {number}")
        # A book still opening (paginating, say) is not open yet: ask again for a while.
        deadline = time.monotonic() + 180
        while "no book" in line and time.monotonic() < deadline:
            time.sleep(2)
            since = self.mark()
            self._send(f"chapter {number}")
            line = self.wait_for(rf"chapter {number}: ", since=since, timeout=timeout)
        if "no book" in line:
            raise RuntimeError("no book is open")
        if "no such chapter" in line:
            raise ValueError(line.split(": ", 1)[1])
        self.wait_for(READY, since=since, timeout=timeout)

    def pages(self, timeout=60):
        """The displayed pages, {"L": rows, "R": rows}."""
        since = self.mark()
        self.serial.baudrate = cmd.RATES["screens"]
        time.sleep(0.1)
        self.serial.baudrate = 115200
        self.wait_for(r"FBDUMP END", since=since, timeout=timeout)
        with self.cond:
            text = "\n".join(self.lines[since:]).encode()
        pages = cmd.pages(text)
        # the dump leaves out all-white lines, so a white page sends none
        for name in ("L", "R"):
            if name not in pages:
                pages[name] = [bytearray([255]) * cmd.WIDTH for _ in range(cmd.HEIGHT)]
        return pages

    def library(self, timeout=120):
        """The library's books, from the firmware's "library" command: a dict for each, with
        its path, title, and author."""
        import json
        since = self.mark()
        self._send("library")
        end = self.wait_for(r"^library: end \d+|library: answer the USB question first", since=since, timeout=timeout)
        if "USB question" in end:
            raise RuntimeError("the device is asking whether to charge or connect")
        with self.cond:
            lines = [l for l in self.lines[since:] if l.startswith("library: {")]
        books = [json.loads(l[len("library: "):]) for l in lines]
        expected = int(end.split()[-1])
        if len(books) != expected:
            raise RuntimeError(f"the library listed {len(books)} of its {expected} books")
        return books

    def open_book(self, path, timeout=900):
        """Open a book by its path on the card, as the library's Center does; returns the
        firmware's line about it (for a book it cannot read, "Cannot open book: TITLE")."""
        since = self.mark()
        self._send(f"open {path}")
        # The firmware answers once the book is open, after paginating it, which can take minutes
        line = self.wait_for(r"EPD_MAIN: open .*: ", since=since, timeout=timeout)
        if not line.endswith(": opened"):
            raise RuntimeError(line)
        return self.wait_for(r"reader: book title: |Cannot open book: ", since=since, timeout=timeout)

    def screen(self, timeout=60):
        """What the screen shows, as duodecimo.console.screen describes it, or None."""
        import json
        # The first line sent after connecting is sometimes lost, so ask again every few seconds
        deadline = time.monotonic() + timeout
        while True:
            since = self.mark()
            self._send("screen")
            try:
                line = self.wait_for(r"^screen: \{", since=since, timeout=min(5, max(0.1, deadline - time.monotonic())))
                break
            except TimeoutError:
                if time.monotonic() >= deadline:
                    raise
        return json.loads(line[len("screen: "):])

    def capture(self, base, scale=1):
        """Write the displayed spread as base.png; returns the pages."""
        os.makedirs(os.path.dirname(base) or ".", exist_ok=True)
        pages = self.pages()
        cmd.png(base + ".png", shot.spread(pages, scale))
        return pages
