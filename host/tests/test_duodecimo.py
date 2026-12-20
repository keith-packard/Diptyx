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

"""Tests of the parts of duodecimo that need no Diptyx."""

import importlib
import os
import pathlib
import re
import shutil
import socket
import struct
import subprocess

import pytest

import duodecimo
from duodecimo import check, cli, console, env, files, flash, panel, web

HERE = pathlib.Path(__file__).resolve().parent.parent


def test_every_command_runs_a_function():
    for name, (module, function, _) in cli.COMMANDS.items():
        assert callable(getattr(importlib.import_module(f"duodecimo.{module}"), function)), name


def test_help_and_version(capsys):
    assert cli.main(["-h"]) == 0
    assert "flash" in capsys.readouterr().out
    assert cli.main(["--version"]) == 0
    assert capsys.readouterr().out.strip() == f"duodecimo {duodecimo.__version__}"
    assert cli.main(["no-such-command"]) == 2


def test_man_page_names_this_version():
    header = next(l for l in (HERE / "duodecimo.1").read_text().splitlines() if l.startswith(".TH"))
    assert f'"duodecimo {duodecimo.__version__}"' in header


def test_settings_read_under_the_old_names_too(monkeypatch):
    monkeypatch.delenv("DUODECIMO_PORT", raising=False)
    monkeypatch.delenv("DIPTYX_PORT", raising=False)
    assert env.get("PORT", "default") == "default"
    monkeypatch.setenv("DIPTYX_PORT", "/dev/old")
    assert env.get("PORT") == "/dev/old"
    monkeypatch.setenv("DUODECIMO_PORT", "/dev/new")
    assert env.get("PORT") == "/dev/new"


def test_old_cache_used_while_only_it_exists(tmp_path, monkeypatch):
    monkeypatch.setenv("HOME", str(tmp_path))
    assert env.cache_dir() == str(tmp_path / ".cache" / "duodecimo")
    (tmp_path / ".cache" / "diptyx").mkdir(parents=True)
    assert env.cache_dir() == str(tmp_path / ".cache" / "diptyx")
    (tmp_path / ".cache" / "duodecimo").mkdir()
    assert env.cache_dir() == str(tmp_path / ".cache" / "duodecimo")


def test_new_defaults_file_wins(tmp_path, monkeypatch):
    files_read = {"/etc/default/diptyx": "DIPTYX_MOUNT=/old\nDIPTYX_UMASK=002\n",
                  "/etc/default/duodecimo": "# a comment\nDUODECIMO_MOUNT='/new'\n"}
    real = open
    def fake(path, *a, **k):
        if path in files_read:
            (tmp_path / "f").write_text(files_read[path])
            return real(tmp_path / "f", *a, **k)
        return real(path, *a, **k)
    monkeypatch.setattr("builtins.open", fake)
    assert env.defaults() == {"DUODECIMO_MOUNT": "/new", "DUODECIMO_UMASK": "002"}


def test_panel_reads_the_firmware_line():
    assert panel.parse("fullHz=100/100 turnDark=14/13") == [("fullHz", 100, 100), ("turnDark", 14, 13)]


def test_every_panel_setting_is_documented():
    page = (HERE / "duodecimo.1").read_text()
    for name in panel.SETTINGS:
        assert f".B {name}" in page or f".BR {name}" in page, name


class FakePanel:
    """Grays that move a fixed percentage a frame from where the default frames leave them,
    answering the console's panel and graytest lines."""

    def __init__(self, offsets, per_frame=3.0):
        self.values = {"fullLight": 9, "fullDark": 10, "turnLight": 6, "turnDark": 13,
                       "ditherLight": 670, "ditherDark": 330}
        self.defaults = dict(self.values)
        self.offsets, self.per_frame = offsets, per_frame
        self.drawn = None

    def ask(self, port, line, prefix, timeout=4.0, tries=2):
        if line.startswith("graytest"):
            self.drawn = "turn" if " turn " in line else "full"
            return ""
        if line.startswith("panel "):
            for pair in line.split()[1:]:
                name, value = pair.split("=")
                self.values[name] = int(value)
        return " ".join(f"{k}={v}/{self.defaults[k]}" for k, v in self.values.items())

    def gray(self, gray):
        kind = self.drawn
        name, direction = panel.KNOBS[kind][gray]
        moved = (self.values[name] - self.defaults[name]) * self.per_frame * direction
        return panel.TARGETS[gray] + self.offsets[kind, gray] + moved

    def answer(self, prompt):
        gray = "light" if "light" in prompt else "dark"
        cells = panel.CELLS[:10] if gray == "light" else panel.CELLS[10:]
        level = self.gray(gray)
        if level < min(cells):
            return "<"
        if level > max(cells):
            return ">"
        return str(min(cells, key=lambda c: abs(c - level)))


def test_panel_calibration_reaches_the_targets(monkeypatch, capsys):
    fake = FakePanel({("full", "light"): 6, ("full", "dark"): -5, ("turn", "light"): -4, ("turn", "dark"): 9})
    monkeypatch.setattr(console, "ask", fake.ask)
    monkeypatch.setattr(console, "send_line", lambda port, line: None)
    monkeypatch.setattr("builtins.input", fake.answer)
    assert panel.calibrate("port", ("full", "turn"), panel.parse(fake.ask(None, "panel", ""))) == 0
    for kind in ("full", "turn"):
        fake.drawn = kind
        for gray in ("light", "dark"):
            assert abs(fake.gray(gray) - panel.TARGETS[gray]) <= panel.CLOSE + 1, (kind, gray)
    assert 640 <= fake.values["ditherLight"] <= 700 and 300 <= fake.values["ditherDark"] <= 360


def test_panel_calibration_stopped_puts_settings_back(monkeypatch):
    fake = FakePanel({("full", "light"): 6, ("full", "dark"): -5, ("turn", "light"): 0, ("turn", "dark"): 0})
    answers = iter(["76", "26", "q"])
    monkeypatch.setattr(console, "ask", fake.ask)
    monkeypatch.setattr(console, "send_line", lambda port, line: None)
    monkeypatch.setattr("builtins.input", lambda prompt: next(answers))
    assert panel.calibrate("port", ("full",), panel.parse(fake.ask(None, "panel", ""))) == 1
    assert fake.values == fake.defaults


def app_image(version, project="ereader"):
    """The start of an app image: header, segment header, and esp_app_desc_t."""
    image = bytearray(256)
    image[0] = 0xE9
    struct.pack_into("<I", image, 32, flash.APP_DESC_MAGIC)
    image[48:48 + len(version)] = version.encode()
    image[80:80 + len(project)] = project.encode()
    return bytes(image)


def test_place_tells_patch_from_full_image():
    patch = app_image("1.2.0+keithp2")
    assert flash.place(patch) == (0x10000, {"version": "1.2.0+keithp2", "project": "ereader"}, False)
    full = bytearray(0x10000) + patch
    full[0] = 0xE9
    address, app, is_full = flash.place(bytes(full))
    assert (address, app["version"], is_full) == (0, "1.2.0+keithp2", True)
    assert flash.place(b"\0" * 1024) == (None, None, False)


def test_versions_order_as_debian_orders_them():
    versions = ["1.2.0+keithp10", "1.2.0", "1.3.0", "1.2.0+keithp2", "1.2.0+keithp1"]
    assert sorted(versions, key=flash.version_key) == \
        ["1.2.0", "1.2.0+keithp1", "1.2.0+keithp2", "1.2.0+keithp10", "1.3.0"]


def test_installed_firmware_pairs_images(tmp_path):
    for name in ("diptyx_firmware_1.2.0+keithp1.bin", "diptyx_firmware_1.2.0+keithp1_patch.bin",
                 "diptyx_firmware_1.2.0+keithp2_patch.bin"):
        (tmp_path / name).write_bytes(b"")
    releases = flash.installed_firmware(str(tmp_path))
    assert [r[0] for r in releases] == ["1.2.0+keithp2", "1.2.0+keithp1"]
    assert releases[0][1] is None and releases[1][1].endswith("keithp1.bin")


def test_installed_firmware_prefers_new_names_and_folders(tmp_path):
    new, old = tmp_path / "duodecimo", tmp_path / "diptyx"
    new.mkdir()
    old.mkdir()
    for path in (old / "diptyx_firmware_1.0.bin", new / "duodecimo_firmware_1.0.bin",
                 old / "diptyx_firmware_0.9_patch.bin", new / "diptyx_firmware_1.1_patch.bin",
                 new / "duodecimo_firmware_1.1_patch.bin"):
        path.write_bytes(b"")
    releases = flash.installed_firmware(str(new), str(old))
    assert releases == [("1.1", None, str(new / "duodecimo_firmware_1.1_patch.bin")),
                        ("1.0", str(new / "duodecimo_firmware_1.0.bin"), None),
                        ("0.9", None, str(old / "diptyx_firmware_0.9_patch.bin"))]


@pytest.mark.parametrize("spec, expected", [
    (":books/a.epub", (None, "/books/a.epub")),
    (":", (None, "/")),
    ("diptyx-2.local:books/", ("diptyx-2.local", "/books")),
    ("./odd:name", None),
    ("book.epub", None),
])
def test_remote_paths(spec, expected):
    assert files.remote(spec) == expected


def test_mdns_answer_address():
    name = b"\x06diptyx\x05local\x00"
    reply = struct.pack(">HHHHHH", 0, 0x8400, 0, 1, 0, 0) + name
    reply += struct.pack(">HHIH", 1, 0x8001, 120, 4) + socket.inet_aton("192.168.11.141")
    assert web.answer_address(reply) == "192.168.11.141"
    assert web.answer_address(reply[:20]) is None


def test_describe_menu():
    shown = {"mode": "menu", "title": "Settings", "selected": 1, "shown": [0, 2],
             "items": [{"name": "Wi-Fi"}, {"name": "Font", "value": "Vera Sans"}, {"name": "Off screen"}]}
    lines = console.describe_screen(shown)
    assert lines[0] == "menu: Settings"
    assert lines[2].startswith(">  1 Font: Vera Sans")
    assert "--all lists them" in lines[-1]
    assert any("Off screen" in l and "(not shown)" in l for l in console.describe_screen(shown, True))


def test_no_development_paths():
    for path in (HERE / "duodecimo").glob("*.py"):
        assert not re.search(r"/agentic|/home/claude|\.venvs", path.read_text()), path.name


@pytest.mark.parametrize("source", ["duodecimo", "diptyx"])
def test_card_mount_found_in_mountinfo(tmp_path, monkeypatch, source):
    info = tmp_path / "mountinfo"
    info.write_text("22 1 0:21 / / rw - ext4 /dev/sda1 rw\n"
                    "30 22 0:44 / /mnt/other rw - 9p other rw,trans=fd\n"
                    f"40 22 0:45 / /media/my\\040card rw,relatime - 9p {source} rw,access=user,trans=fd\n")
    real = open
    monkeypatch.setattr("builtins.open", lambda p, *a, **k: real(info if p == "/proc/self/mountinfo" else p, *a, **k))
    assert console.card_mount() == "/media/my card"


def test_mounted_card_refused_is_not_missing(tmp_path, monkeypatch, capsys):
    # The 9P client refuses every user but the mount's own with EPERM; ls must say so
    # rather than call the folder missing.
    import errno
    def refuse(path):
        raise PermissionError(errno.EPERM, "Operation not permitted")
    monkeypatch.setattr(files.os, "scandir", refuse)
    monkeypatch.setattr(files, "device_for", lambda args, host: files.MountedCard(str(tmp_path)))
    with pytest.raises(SystemExit) as exit:
        files.ls_main(["/books"])
    assert "Operation not permitted" in str(exit.value) and "another user" in str(exit.value)
    assert "no such folder" not in str(exit.value)


def test_mounted_card_copies_lists_and_deletes(tmp_path):
    import io
    card = files.MountedCard(str(tmp_path))
    card.mkdir("/books/new")
    assert card.put("/books/new/a.epub", io.BytesIO(b"book")) is None
    assert card.list("/books/new") == [{"name": "a.epub", "dir": False, "size": 4}]
    assert card.list("/books/new/a.epub") is None
    out = io.BytesIO()
    assert card.get("/books/new/a.epub", out) is None and out.getvalue() == b"book"
    assert card.delete("/books/new") == "not empty"
    assert card.delete("/books/new/a.epub") is None and card.delete("/books/new") is None
    assert card.get("/books/missing", io.BytesIO())


@pytest.mark.parametrize("ports, console_port, files_port", [
    # Linux: the interface's name, and the location's ":CONFIG.INTERFACE"
    ([("/dev/ttyACM0", "3-3:1.0", "Diptyx serial debug"), ("/dev/ttyACM1", "3-3:1.2", "Diptyx files")],
     "/dev/ttyACM0", "/dev/ttyACM1"),
    # Windows: no interface name, the location's ":x.INTERFACE"
    ([("COM5", "1-3:x.0", None), ("COM6", "1-3:x.2", None)], "COM5", "COM6"),
    # macOS: the interface's name; the location names only the device (its last ".2" a hub port)
    ([("/dev/cu.usbmodem1234561", "20-1.2", "Diptyx serial debug"),
      ("/dev/cu.usbmodem1234563", "20-1.2", "Diptyx files")],
     "/dev/cu.usbmodem1234561", "/dev/cu.usbmodem1234563"),
    # macOS without names: the device's name ends in the interface's number plus one
    ([("/dev/cu.usbmodem1234563", "20-1.2", None), ("/dev/cu.usbmodem1234561", "20-1.2", None)],
     "/dev/cu.usbmodem1234561", "/dev/cu.usbmodem1234563"),
    # The ROM bootloader: one port, unnamed, and no file server
    ([("/dev/cu.usbmodem1101", "20-1", None)], "/dev/cu.usbmodem1101", None),
])
def test_ports_found_on_each_system(monkeypatch, ports, console_port, files_port):
    from types import SimpleNamespace
    from serial.tools import list_ports
    infos = [SimpleNamespace(device=d, location=loc, interface=name, vid=0x303a) for d, loc, name in ports]
    infos.append(SimpleNamespace(device="/dev/ttyUSB9", location="1-1:1.0", interface=None, vid=0x0403))
    monkeypatch.delenv("DUODECIMO_PORT", raising=False)
    monkeypatch.delenv("DIPTYX_PORT", raising=False)
    monkeypatch.setattr(list_ports, "comports", lambda: infos)
    monkeypatch.setattr(console, "_interface", lambda tty: None)  # no sysfs
    assert console.find_port() == console_port
    assert console.find_files_port() == files_port


def test_screen_dump_in_gray():
    """A screen dump's high planes (l, r) give each pixel its level of ink: the pixel at the
    page's top left corner (x 0, y 0) in each of the four levels, by its two planes' bits."""
    from duodecimo import console
    width, height = console.WIDTH, console.HEIGHT
    at, bit = 0 // 8 + (width - 1 - 0) * (height // 8), 1 << 7   # x 0, y 0
    lines = []
    for low, high, expected in ((0, 0, 255), (0, 1, 170), (1, 0, 85), (1, 1, 0)):
        planes = {"L": bytearray(width * height // 8), "l": bytearray(width * height // 8)}
        if low: planes["L"][at] |= bit
        if high: planes["l"][at] |= bit
        log = "FBDUMP GRAY\n" + "\n".join(f"FBDUMP {name} {at - at % 64:05d} {plane[at - at % 64:at - at % 64 + 64].hex()}"
                                          for name, plane in planes.items() if any(plane)) + "\nFBDUMP END\n"
        if not low:
            log = f"FBDUMP L 00000 {'00' * 64}\n" + log
        rows = console.pages(log.encode())["L"]
        assert rows[0][0] == expected, (low, high, rows[0][0])


MKFS = shutil.which("mkfs.fat") or "/usr/sbin/mkfs.fat"


@pytest.mark.skipif(not os.path.exists(MKFS), reason="needs dosfstools")
def test_check_finds_and_repairs_lost_space(tmp_path, capsys):
    image = str(tmp_path / "card.img")
    subprocess.run([MKFS, "-F", "32", "-s", "1", "-C", image, str(40 * 1024)], check=True, capture_output=True)
    assert check.fsck(image, repair=False)
    # A chain nothing names, as a write cut short by a crash leaves.
    with open(image, "r+b") as f:
        boot = f.read(512)
        reserved = struct.unpack_from("<H", boot, 14)[0]
        fat_sectors = struct.unpack_from("<I", boot, 36)[0]
        for copy in range(2):
            f.seek((reserved + copy * fat_sectors) * 512 + 1000 * 4)
            f.write(struct.pack("<II", 1001, 0x0FFFFFFF))
    assert not check.fsck(image, repair=False)
    assert check.fsck(image, repair=True)
    assert check.fsck(image, repair=False)
