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

"""Print the firmware's log from the Diptyx's USB serial console.

Reconnects when the device resets; stops after --seconds if given.
"""

import argparse
import sys
import time

import serial

from . import console


def main(argv=None):
    ap = argparse.ArgumentParser(prog="duodecimo log", description=__doc__)
    ap.add_argument("--seconds", type=float, help="stop after this many seconds")
    ap.add_argument("--port", default=None, help="the device's serial port (default: found by its USB ID)")
    args = ap.parse_args(argv)
    deadline = time.monotonic() + args.seconds if args.seconds else None

    while deadline is None or time.monotonic() < deadline:
        try:
            # 115200 is nominal for USB CDC; never use 1200, which reboots
            # the device into the ROM bootloader
            port = args.port or console.find_port()
            if not port:
                raise OSError
            with serial.Serial(port, 115200, timeout=0.5) as s:
                print(f"--- connected to {port}", file=sys.stderr)
                while deadline is None or time.monotonic() < deadline:
                    data = s.read(4096)
                    if data:
                        sys.stdout.write(data.decode("utf-8", "replace"))
                        sys.stdout.flush()
        except (OSError, serial.SerialException):
            time.sleep(0.5)

