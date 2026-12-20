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

"""Install firmware on the Diptyx, keeping its settings.

  duodecimo flash FILE         install a release image
  duodecimo flash              install the newest image in /usr/share/duodecimo/firmware
  duodecimo flash --list       list the images there

Release images come in two kinds, as the web flasher offers them: duodecimo_firmware_X.bin,
the full image, and duodecimo_firmware_X_patch.bin, the app alone (diptyx_firmware_X.bin and
diptyx_firmware_X_patch.bin before the rename). Which one FILE is comes from the image itself.
A patch is written over the app and keeps everything else. A full image rewrites the whole
flash, including the built-in manual, and would reset the settings, so they are read first
and written back after, unless --reset-settings is given; a copy of them is kept in
~/.cache/duodecimo in any case.

Without FILE, the patch image of the newest firmware in /usr/share/duodecimo/firmware, or
the older /usr/share/diptyx/firmware (or $DUODECIMO_FIRMWARE in place of both), is
installed, or with --full its full image.
"""

import argparse
import glob
import os
import re
import struct
import sys
import time

from . import console, env, rom

APP_OFFSET = 0x10000          # where the app starts in a full image
APP_DESC_MAGIC = 0xABCD5432   # esp_app_desc_t, 32 bytes into an app image
PROJECT = "ereader"           # the firmware's project name in its app description
SETTINGS = (0x9000, 0x6000)   # the NVS partition
FIRMWARE = "/usr/share/duodecimo/firmware"
OLD_FIRMWARE = "/usr/share/diptyx/firmware"
IMAGE_PREFIXES = ("duodecimo_firmware_", "diptyx_firmware_")  # new names, then old


def app_description(data, offset):
    """The version and project of the app image at offset, or None: an ESP image starts with
    0xE9, and its first segment, after the 24-byte image header and an 8-byte segment header,
    starts with esp_app_desc_t."""
    if len(data) < offset + 112 or data[offset] != 0xE9:
        return None
    if struct.unpack_from("<I", data, offset + 32)[0] != APP_DESC_MAGIC:
        return None
    text = lambda start: data[offset + 32 + start:offset + 64 + start].split(b"\0")[0].decode("utf-8", "replace")
    return {"version": text(16), "project": text(48)}


def place(data):
    """Where an image goes: (address, app description, whether it is a full image)."""
    app = app_description(data, 0)
    if app:
        return APP_OFFSET, app, False
    app = app_description(data, APP_OFFSET)
    if data[:1] == b"\xe9" and app:
        return 0, app, True
    return None, None, False


def version_key(version):
    """A sort key ordering firmware versions as Debian does for these: 1.2.0+keithp2 after
    1.2.0+keithp1, and after 1.2.0."""
    return [(0, int(p)) if p.isdigit() else (1, p) for p in re.split(r"(\d+)", version) if p]


def installed_firmware(*folders):
    """The release images in the folders, newest first: (version, full image, patch image).
    A version found under more than one name or folder is taken from the first."""
    releases = {}
    for folder in reversed(folders):
        for prefix in reversed(IMAGE_PREFIXES):
            for path in glob.glob(os.path.join(folder, prefix + "*.bin")):
                name = os.path.basename(path)[len(prefix):-len(".bin")]
                patch = name.endswith("_patch")
                version = name[:-len("_patch")] if patch else name
                releases.setdefault(version, [None, None])[1 if patch else 0] = path
    return [(v, *releases[v]) for v in sorted(releases, key=version_key, reverse=True)]


def main(argv=None):
    ap = argparse.ArgumentParser(prog="duodecimo flash", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("file", nargs="?", metavar="FILE", help="a release image, full or patch")
    ap.add_argument("--full", action="store_true",
                    help="without FILE, install the full image rather than the patch")
    ap.add_argument("--list", action="store_true", help="list the release images in the firmware folder")
    ap.add_argument("--reset-settings", action="store_true",
                    help="with a full image, leave the settings reset rather than restoring them")
    args = ap.parse_args(argv)

    named = env.get("FIRMWARE")
    folders = (named,) if named else (FIRMWARE, OLD_FIRMWARE)
    folder = folders[0]
    if args.list:
        releases = installed_firmware(*folders)
        if not releases:
            print(f"no firmware in {folder}")
        for version, full, patch in releases:
            print(f"{version}: " + ", ".join(p for p in (full, patch) if p))
        return 0
    if args.file:
        path = args.file
    else:
        releases = [r for r in installed_firmware(*folders) if r[1 if args.full else 2]]
        if not releases:
            sys.exit(f"no firmware in {folder}; give a release image, from "
                     "https://github.com/keith-packard/duodecimo/releases")
        path = releases[0][1 if args.full else 2]

    try:
        data = open(path, "rb").read()
    except OSError as e:
        sys.exit(f"{path}: {e.strerror}")
    address, app, full = place(data)
    if address is None:
        sys.exit(f"{path} is not a firmware image for the ESP32-S3")
    if app["project"] != PROJECT:
        sys.exit(f'{path} is not Diptyx firmware (it calls itself "{app["project"]}")')
    print(f"{path}: version {app['version']}, " +
          ("the full image" if full else "a patch, which keeps the settings"))
    if rom.firmware_running():
        state = console.status(console.require_port())
        if state and state.get("version"):
            print(f"the Diptyx is running {state['version']}")

    rom.enter_bootloader("install")
    if full:
        cache = env.cache_dir()
        os.makedirs(cache, exist_ok=True)
        saved = os.path.join(cache, time.strftime("settings-%Y%m%d-%H%M%S.bin"))
        if rom.run_esptool("read_flash", hex(SETTINGS[0]), hex(SETTINGS[1]), saved):
            sys.exit("could not read the settings; nothing was written")
        print(f"settings saved in {saved}")
    if rom.run_esptool("write_flash", hex(address), path):
        sys.exit("writing the image failed; the Diptyx is still in its ROM bootloader, "
                 "so run duodecimo flash again")
    if full and not args.reset_settings:
        if rom.run_esptool("write_flash", hex(SETTINGS[0]), saved):
            sys.exit(f"restoring the settings failed; they are in {saved} (duodecimo restore)")
        print("settings restored")
    rom.restart()
    print(f"the Diptyx is running {app['version']}")
    return 0
