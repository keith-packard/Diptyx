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

"""Developer commands: diptyx dev COMMAND [ARGUMENTS]

  flash       write a firmware build or an image to flash, or read flash
  core        read the core dump the firmware saved at its last crash, and decode it
  press NAME...
              press buttons in turn, a second apart: pageleft, pageright, up, down,
              left, right, or middle (the joystick pressed in)
  screen      print what the screen shows: a menu's items, marking the selected one,
              or the book and page
  standby     enter standby, waking three seconds later
  bootloader  reboot into the ROM bootloader
  sd-record   print the SD card mount record the firmware keeps

The firmware takes most of these as line coding (baud rate) changes on its USB serial
port, and button presses and questions as lines sent to it. Commands that print are
answered from the main loop, so they wait while it is busy, as while a book is indexed.
"""

import argparse
import glob
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time

from . import console, rom

BUILD = ".pio/build/esp32-s3-devkitm-1"  # PlatformIO's build folder, within firmware_source


def port_argument(ap):
    ap.add_argument("--port", default=None, help="the device's serial port (default: found by its USB ID)")


def touch_main(name, summary):
    def main(argv=None):
        ap = argparse.ArgumentParser(prog=f"diptyx dev {name}", description=summary)
        port_argument(ap)
        if name == "press":
            ap.add_argument("buttons", nargs="+", metavar="NAME", choices=console.BUTTONS,
                            help=", ".join(console.BUTTONS))
            ap.add_argument("--interval", type=float, default=1.0, help="seconds between presses (default 1)")
        args = ap.parse_args(argv)
        port = console.require_port(args.port)
        if name == "press":
            console.press(port, args.buttons, args.interval)
            return 0
        if name == "sd-record":
            # The record has no end marker, and the log goes on around it: keep its lines.
            out = console.send(port, console.RATES[name], 3)
            lines = [l for l in out.decode("utf-8", "replace").splitlines() if f" {console.SD_TAG}: " in l]
            print("\n".join(lines))
            return 0 if lines else 1
        console.send(port, console.RATES[name])
        return 0
    return main


def screen_main(argv=None):
    ap = argparse.ArgumentParser(prog="diptyx dev screen", description="Print what the Diptyx's screen shows.")
    port_argument(ap)
    ap.add_argument("--json", action="store_true", help="print the firmware's JSON as it came")
    ap.add_argument("--all", action="store_true", help="list a menu's items off the screen too")
    args = ap.parse_args(argv)
    shown = console.screen(console.require_port(args.port))
    if shown is None:
        sys.exit("the Diptyx did not answer; it may be busy, or its firmware may predate the screen command")
    if args.json:
        print(json.dumps(shown, ensure_ascii=False))
    else:
        print("\n".join(console.describe_screen(shown, args.all)))
    return 0


def flash_main(argv=None):
    ap = argparse.ArgumentParser(
        prog="diptyx dev flash",
        description="Write a firmware build to the Diptyx: its app (firmware.bin at 0x10000), or with "
                    "--full the whole flash (merged.bin at 0x0, resetting the settings). The build is "
                    f"found in {BUILD}, under the current folder or its firmware_source, or in --build.")
    ap.add_argument("--build", metavar="DIR", default=os.environ.get("DIPTYX_BUILD"),
                    help="the PlatformIO build folder (default $DIPTYX_BUILD, else found as above)")
    ap.add_argument("--full", action="store_true", help="write merged.bin at 0x0 (resets settings)")
    ap.add_argument("--image", help="write this image instead of the build's")
    ap.add_argument("--address", default=None,
                    help="flash address for --image (default 0x10000, or 0x0 with --full)")
    ap.add_argument("--no-reset", action="store_true", help="stay in the ROM bootloader afterward")
    ap.add_argument("--restart-only", action="store_true",
                    help="write nothing; restart from the ROM bootloader into the firmware")
    ap.add_argument("--read", nargs=3, metavar=("ADDRESS", "SIZE", "FILE"),
                    help="read flash into FILE instead of writing")
    args = ap.parse_args(argv)

    if args.restart_only:
        rom.restart_into_flash()
        ok = rom.wait_for(rom.firmware_running, 30)
        print("the Diptyx is", "running its firmware" if ok else "still in its ROM bootloader")
        return 0 if ok else 1

    image = address = None
    if args.image:
        image, address = args.image, args.address or ("0x0" if args.full else "0x10000")
    elif not args.read:
        build = args.build or next((b for b in (BUILD, os.path.join("firmware_source", BUILD))
                                    if os.path.isdir(b)), None)
        if not build:
            ap.error("no build found: give --build DIR, or run this in firmware_source")
        image, address = (os.path.join(build, "merged.bin"), "0x0") if args.full else \
                         (os.path.join(build, "firmware.bin"), "0x10000")
        if not os.path.exists(image):
            sys.exit(f"{image} does not exist; build the firmware first")

    rom.enter_bootloader()
    rc = rom.run_esptool("read_flash", *args.read, verbose=True) if args.read else \
        rom.run_esptool("write_flash", address, image, verbose=True)
    if rc or args.no_reset:
        return rc
    rom.restart()
    print("the Diptyx is running its firmware")
    return 0

# The core dump partition (partitions.csv): after "assets", so the others keep their offsets.
CORE_ADDRESS = 0xa10000
CORE_SIZE = 0x80000
CORE_PIECE = 0x10000


def catch_bootloader(wait):
    """Bring the Diptyx to its ROM bootloader: at once if it is there, else as soon as its
    firmware appears on USB (within wait seconds), before a crash early in startup takes it
    away again."""
    deadline = time.monotonic() + wait
    while True:
        products = rom.usb_products()
        if rom.ROM_PRODUCT in products:
            break
        if products and console.find_port():
            try:
                rom.enter_bootloader()
                break
            except SystemExit:
                pass  # gone again before the touch: wait for the next start
        if time.monotonic() > deadline:
            sys.exit("no Diptyx on USB: plug it in, or turn it on")
        time.sleep(0.05)
    if not rom.wait_for(lambda: os.path.exists(console.find_port() or ""), 10):
        sys.exit("the ROM bootloader's serial port did not appear")


def read_piece(address, size, path, tries=3):
    """Read flash, waiting for the ROM bootloader again when the device drops off USB."""
    for attempt in range(tries):
        with open(os.devnull, "w") as quiet:
            command = [sys.executable, "-m", "esptool", "--chip", "esp32s3", "--port",
                       console.require_port(), "--before", "no_reset", "--after", "no_reset",
                       "read_flash", hex(address), hex(size), path]
            if subprocess.call(command, stdout=quiet, stderr=quiet) == 0:
                return
        print(f"reading {hex(address)} failed; trying again", file=sys.stderr, flush=True)
        catch_bootloader(60)
    sys.exit(f"could not read {hex(address)} after {tries} tries")


def core_main(argv=None):
    ap = argparse.ArgumentParser(
        prog="diptyx dev core",
        description="Read the core dump the firmware saved at its last crash, from the ROM "
                    "bootloader, and decode it against the build's firmware.elf. A device "
                    "that crashes as it starts is caught as soon as it appears on USB.")
    ap.add_argument("output", nargs="?", default="core.bin", help="where to save the dump (default core.bin)")
    ap.add_argument("--build", metavar="DIR", default=os.environ.get("DIPTYX_BUILD"),
                    help="the PlatformIO build folder holding firmware.elf (default $DIPTYX_BUILD, "
                         f"else {BUILD} here or under firmware_source)")
    ap.add_argument("--elf", help="decode against this ELF instead of the build's")
    ap.add_argument("--wait", type=float, default=600, help="seconds to wait for the Diptyx (default 600)")
    ap.add_argument("--no-reset", action="store_true", help="stay in the ROM bootloader afterward")
    args = ap.parse_args(argv)

    catch_bootloader(args.wait)
    with tempfile.TemporaryDirectory() as scratch:
        piece = os.path.join(scratch, "piece")
        read_piece(CORE_ADDRESS, 0x1000, piece)
        with open(piece, "rb") as f:
            data = f.read()
        length = struct.unpack("<I", data[:4])[0]
        if length in (0, 0xffffffff) or length > CORE_SIZE:
            print("no core dump saved")
            length = 0
        address = CORE_ADDRESS + len(data)
        while len(data) < length:
            size = min(CORE_PIECE, CORE_ADDRESS + length - address + 0xfff & ~0xfff)
            read_piece(address, size, piece)
            with open(piece, "rb") as f:
                data += f.read()
            address += size
    if length:
        with open(args.output, "wb") as f:
            f.write(data[:length])
        print(f"saved {length} bytes in {args.output}", flush=True)
    if not args.no_reset:
        try:
            rom.restart()
            print("the Diptyx is running its firmware", flush=True)
        except SystemExit as e:  # entered by hand: the decode is still worth having
            print(e, file=sys.stderr, flush=True)
    if not length:
        return 1

    elf = args.elf
    if not elf:
        build = args.build or next((b for b in (BUILD, os.path.join("firmware_source", BUILD))
                                    if os.path.isdir(b)), None)
        elf = build and os.path.join(build, "firmware.elf")
    if not elf or not os.path.exists(elf):
        print("no firmware.elf to decode it with: give --elf or --build", file=sys.stderr)
        return 0
    env = dict(os.environ)
    # esp-coredump runs the Xtensa gdb, which PlatformIO keeps among its packages.
    for gdb in glob.glob(os.path.expanduser("~/.platformio/packages/tool-xtensa-esp-elf-gdb/bin")):
        env["PATH"] = gdb + os.pathsep + env.get("PATH", "")
    tool = shutil.which("esp-coredump", path=env["PATH"] + os.pathsep + os.path.dirname(sys.executable))
    command = [tool] if tool else [sys.executable, "-m", "esp_coredump"]
    return subprocess.call(command + ["--chip", "esp32s3", "info_corefile", "--core", args.output,
                                      "--core-format", "raw", elf], env=env)


COMMANDS = {
    "flash": flash_main,
    "core": core_main,
    "press": touch_main("press", "Press the Diptyx's buttons in turn, as its console takes them."),
    "screen": screen_main,
    "standby": touch_main("standby", "Put the Diptyx in standby, waking three seconds later (600 bps)."),
    "bootloader": touch_main("bootloader", "Reboot the Diptyx into its ROM bootloader (1200 bps)."),
    "sd-record": touch_main("sd-record", "Print the SD card mount record the firmware keeps (2400 bps)."),
}


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if not argv or argv[0] in ("-h", "--help"):
        print(__doc__.rstrip())
        return 0 if argv else 2
    if argv[0] not in COMMANDS:
        print(f"diptyx dev: no command {argv[0]!r}\n\n{__doc__.rstrip()}", file=sys.stderr)
        return 2
    return COMMANDS[argv[0]](argv[1:])
