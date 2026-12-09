# SPDX-License-Identifier: MIT
"""Tests of the parts of diptyx that need no Diptyx."""

import importlib
import pathlib
import re
import socket
import struct

import pytest

import diptyx
from diptyx import cli, console, files, flash, web

HERE = pathlib.Path(__file__).resolve().parent.parent


def test_every_command_runs_a_function():
    for name, (module, function, _) in cli.COMMANDS.items():
        assert callable(getattr(importlib.import_module(f"diptyx.{module}"), function)), name


def test_help_and_version(capsys):
    assert cli.main(["-h"]) == 0
    assert "flash" in capsys.readouterr().out
    assert cli.main(["--version"]) == 0
    assert capsys.readouterr().out.strip() == f"diptyx {diptyx.__version__}"
    assert cli.main(["no-such-command"]) == 2


def test_man_page_names_this_version():
    header = next(l for l in (HERE / "diptyx.1").read_text().splitlines() if l.startswith(".TH"))
    assert f'"diptyx {diptyx.__version__}"' in header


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
    for path in (HERE / "diptyx").glob("*.py"):
        assert not re.search(r"/agentic|/home/claude|\.venvs", path.read_text()), path.name


def test_card_mount_found_in_mountinfo(tmp_path, monkeypatch):
    info = tmp_path / "mountinfo"
    info.write_text("22 1 0:21 / / rw - ext4 /dev/sda1 rw\n"
                    "40 22 0:45 / /media/my\\040card rw,relatime - 9p diptyx rw,access=user,trans=fd\n")
    real = open
    monkeypatch.setattr("builtins.open", lambda p, *a, **k: real(info if p == "/proc/self/mountinfo" else p, *a, **k))
    assert console.card_mount() == "/media/my card"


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
