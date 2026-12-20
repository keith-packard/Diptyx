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

"""duodecimo COMMAND [ARGUMENTS]"""

import importlib
import sys

from . import __version__

# Each command runs a function of a module in this package, given the command's arguments.
COMMANDS = {
    "status": ("status", "main", "show what the Diptyx is doing, and its firmware's version"),
    "flash": ("flash", "main", "install firmware, keeping the settings"),
    "backup": ("settings", "backup_main", "save the Diptyx's settings to a file"),
    "restore": ("settings", "restore_main", "write saved settings back"),
    "transfer": ("transfer", "main", "open the card as a USB drive, or with --eject give it back"),
    "check": ("check", "main", "check the card with this computer's checker, and repair it"),
    "cp": ("files", "cp_main", "copy files to or from the card, as scp does, by USB or Wi-Fi"),
    "ls": ("files", "ls_main", "list a folder of the card, by USB or Wi-Fi"),
    "rm": ("files", "rm_main", "delete files from the card, by USB or Wi-Fi"),
    "mount": ("mount", "mount_main", "mount the card on a folder over USB, while the Diptyx is in use"),
    "install": ("install", "main", "install font and hyphenation collections on the card"),
    "capture": ("capture", "main", "save the screens as an image"),
    "panel": ("panel", "main", "show or tune how the panels draw grays"),
    "log": ("log", "main", "print the firmware's log"),
    "dev": ("dev", "main", "developer commands: flash a build, press buttons, and more"),
}


def usage():
    lines = [f"usage: {__doc__}", "", "Work with a Diptyx e-reader.", "", "commands:"]
    lines += [f"  {name:<9} {summary}" for name, (_, _, summary) in COMMANDS.items()]
    lines += ["", "Each command takes -h for its own options; see also duodecimo(1).",
              "USB commands find the Diptyx by its USB ID ($DUODECIMO_PORT overrides); Wi-Fi commands",
              "need \"Transfer files over Wi-Fi\" running on it."]
    return "\n".join(lines)


def run(name, argv):
    module, function, _ = COMMANDS[name]
    return getattr(importlib.import_module(f".{module}", __package__), function)(argv)


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if not argv or argv[0] in ("-h", "--help", "help"):
        if len(argv) > 1 and argv[1] in COMMANDS:
            return run(argv[1], ["-h"])
        print(usage())
        return 0 if argv else 2
    if argv[0] in ("-V", "--version"):
        print(f"duodecimo {__version__}")
        return 0
    if argv[0] not in COMMANDS:
        print(f"duodecimo: no command {argv[0]!r}\n\n{usage()}", file=sys.stderr)
        return 2
    try:
        return run(argv[0], argv[1:])
    except KeyboardInterrupt:
        return 130
