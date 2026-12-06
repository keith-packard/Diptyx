# SPDX-License-Identifier: MIT
"""Show what the Diptyx is doing, and its firmware's version."""

import argparse
import sys

from . import console


def main(argv=None):
    ap = argparse.ArgumentParser(prog="diptyx status", description=__doc__)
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
