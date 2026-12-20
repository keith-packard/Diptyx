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

"""Save the Diptyx's settings to a file, or write saved settings back.

  duodecimo backup FILE
  duodecimo restore FILE

The settings are the NVS partition: the reader's and device's settings, the last Wi-Fi
network, the web page's password, and the SD card's mount record. A full install resets
them; duodecimo flash saves and restores them itself. Restoring settings saved by other
firmware than the one installed may lose those it does not know.
"""

import argparse
import os
import sys

from . import rom
from .flash import SETTINGS


def backup_main(argv=None):
    ap = argparse.ArgumentParser(prog="duodecimo backup", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("file", help="where to save the settings")
    args = ap.parse_args(argv)
    rom.enter_bootloader("backup")
    rc = rom.run_esptool("read_flash", hex(SETTINGS[0]), hex(SETTINGS[1]), args.file)
    rom.restart()
    if rc:
        sys.exit("could not read the settings")
    print(f"settings saved in {args.file}")
    return 0


def restore_main(argv=None):
    ap = argparse.ArgumentParser(prog="duodecimo restore", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("file", help="settings saved by duodecimo backup")
    args = ap.parse_args(argv)
    if os.path.getsize(args.file) != SETTINGS[1]:
        sys.exit(f"{args.file} is not a settings file ({SETTINGS[1]} bytes, from duodecimo backup)")
    rom.enter_bootloader("restore")
    rc = rom.run_esptool("write_flash", hex(SETTINGS[0]), args.file)
    rom.restart()
    if rc:
        sys.exit("could not write the settings")
    print("settings restored")
    return 0
