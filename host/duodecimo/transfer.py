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

"""Open the Diptyx's card as a USB drive, or give it back.

  duodecimo transfer           switch the device to USB drive mode and say where the card is
  duodecimo transfer --eject   end drive mode; the device then restarts and reads the card

In drive mode the card is an ordinary USB disk, vendor "Diptyx", model "E-reader", with one
FAT32 partition; mount it as any other. Eject it rather than unplugging, so writes reach the
card; the device restarts itself, finding new books and fonts.
"""

import argparse
import os
import subprocess
import sys
import time

from . import console

MODE_TIMEOUT = 30  # seconds for the disk to appear or go


def eject(disk):
    """End drive mode, returning the card; the Diptyx then restarts."""
    # eject matches the node to a drive; a node mirrored outside /dev needs -F
    if subprocess.call(["eject", "-s", disk], stderr=subprocess.DEVNULL) != 0 and \
       subprocess.call(["eject", "-F", "-s", disk]) != 0:
        sys.exit(f"could not eject {disk}")


def open_drive():
    """Switch the Diptyx to drive mode and return its disk once its partition appears."""
    port = console.require_port()
    state = console.status(port)
    if state and state.get("usb") == "question":
        sys.exit(console.QUESTION + "\n(or page right, which opens the card as a drive)")
    console.send(port, console.RATES["transfer"])
    deadline = time.monotonic() + MODE_TIMEOUT
    # The disk appears first, then its partition, which is what is mounted.
    while not ((disk := console.find_disk()) and os.path.exists(disk + "1")):
        if time.monotonic() > deadline:
            sys.exit("the card did not appear; the device may be busy, or waiting at its USB question")
        time.sleep(0.5)
    time.sleep(2)  # a desktop mounts it as it appears
    return disk


def main(argv=None):
    ap = argparse.ArgumentParser(prog="duodecimo transfer", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--eject", action="store_true", help="end drive mode and return the card to the device")
    args = ap.parse_args(argv)

    disk = console.find_disk()
    if args.eject:
        if not disk:
            sys.exit("the Diptyx's card is not open as a drive")
        eject(disk)
        print("card returned; the Diptyx restarts")
        return 0

    if disk:
        where = console.mount_point(disk + "1")
        print(f"the card is already open as {disk}1" + (f", mounted on {where}" if where else ""))
        return 0
    disk = open_drive()
    where = console.mount_point(disk + "1")
    print(f"the card is open as {disk}1" + (f", mounted on {where}" if where else "") +
          "; end with: duodecimo transfer --eject")
    return 0
