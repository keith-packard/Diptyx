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

"""Show what the Diptyx is doing, and its firmware's version."""

import argparse
import sys

from . import console


def main(argv=None):
    ap = argparse.ArgumentParser(prog="duodecimo status", description=__doc__)
    ap.add_argument("--port", default=None, help="the device's serial port (default: found by its USB ID)")
    args = ap.parse_args(argv)
    state = console.status(console.require_port(args.port))
    if state is None:
        sys.exit("the Diptyx did not answer; it may be in its ROM bootloader, "
                 "or its firmware may predate the status command")
    phase = {"starting": "starting up", "running": "running"}.get(state.get("phase"), state.get("phase"))
    print(f"firmware  {state.get('version')}")
    print(f"state     {phase}, {state.get('state')}")
    print(f"USB       {state.get('usb')}")
    print(f"Wi-Fi     web transfer {state.get('web')}, Calibre {state.get('calibre')}")
    if state.get("usb") == "question":
        print(console.QUESTION)
    return 0
