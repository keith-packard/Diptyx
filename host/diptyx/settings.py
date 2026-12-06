# SPDX-License-Identifier: MIT
"""Save the Diptyx's settings to a file, or write saved settings back.

  diptyx backup FILE
  diptyx restore FILE

The settings are the NVS partition: the reader's and device's settings, the last Wi-Fi
network, the web page's password, and the SD card's mount record. A full install resets
them; diptyx flash saves and restores them itself. Restoring settings saved by other
firmware than the one installed may lose those it does not know.
"""

import argparse
import os
import sys

from . import rom
from .flash import SETTINGS


def backup_main(argv=None):
    ap = argparse.ArgumentParser(prog="diptyx backup", description=__doc__,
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
    ap = argparse.ArgumentParser(prog="diptyx restore", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("file", help="settings saved by diptyx backup")
    args = ap.parse_args(argv)
    if os.path.getsize(args.file) != SETTINGS[1]:
        sys.exit(f"{args.file} is not a settings file ({SETTINGS[1]} bytes, from diptyx backup)")
    rom.enter_bootloader("restore")
    rc = rom.run_esptool("write_flash", hex(SETTINGS[0]), args.file)
    rom.restart()
    if rc:
        sys.exit("could not write the settings")
    print("settings restored")
    return 0
