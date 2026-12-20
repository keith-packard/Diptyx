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

"""Check the Diptyx's card with this computer's own checker.

  duodecimo check            open the card as a drive, check it, report, and give it back
  duodecimo check --repair   repair what the check finds

The Diptyx checks its card itself after a crash, and from Device settings' "Check card and
library", freeing space a crash left in use; anything else it finds wrong (files sharing
space, a broken folder) it leaves for a computer, as it cannot tell which file is whole.
This opens the card as a USB drive, unmounts it if the desktop mounted it, runs fsck.fat on
it (through UDisks when the disk cannot be opened directly), and ejects it, so the Diptyx
restarts. On macOS and Windows it opens the drive and names the system's checker.
"""

import argparse
import os
import shutil
import subprocess
import sys

from . import console, transfer

OTHER_SYSTEMS = {
    "darwin": "check it with First Aid in Disk Utility (or diskutil verifyVolume / repairVolume)",
    "win32": "check it with chkdsk and the drive's letter (chkdsk E: /f to repair)",
}


def fsck(partition, repair):
    """Run fsck.fat on a partition (or an image), printing what it says; true if the card is
    sound (or was repaired)."""
    tool = shutil.which("fsck.fat") or shutil.which("fsck.vfat") or "/usr/sbin/fsck.fat"
    if not os.path.exists(tool):
        sys.exit("fsck.fat is not installed (Debian's dosfstools package)")
    # -a repairs without asking; -n changes nothing. -w writes as it goes, so an interrupted
    # repair leaves less undone.
    args = [tool, "-a", "-w"] if repair else [tool, "-n"]
    result = subprocess.run(args + [partition], capture_output=True, text=True)
    output = [line for line in result.stdout.splitlines() if not line.startswith("fsck.fat ")]
    for line in output:
        print("  " + line)
    if result.returncode not in (0, 1):
        sys.exit(f"fsck.fat could not check {partition}: {result.stderr.strip()}")
    # fsck.fat answers 1 for errors found (or fixed, with -a), 0 for none.
    return repair or result.returncode == 0


def udisks(partition, repair):
    """Check through UDisks, for a user who may not open the disk; true if sound."""
    if not shutil.which("gdbus"):
        sys.exit(f"cannot open {partition}; run this as root, or install gdbus to use UDisks")
    name = os.path.basename(os.path.realpath(partition))
    method = "Repair" if repair else "Check"
    result = subprocess.run(["gdbus", "call", "--system", "--dest", "org.freedesktop.UDisks2",
                             "--object-path", f"/org/freedesktop/UDisks2/block_devices/{name}",
                             "--method", f"org.freedesktop.UDisks2.Filesystem.{method}", "{}"],
                            capture_output=True, text=True)
    if result.returncode != 0:
        sys.exit(f"UDisks could not check {partition}: {result.stderr.strip()}")
    return "true" in result.stdout


def unmount(partition):
    """Unmount a partition the desktop mounted; false if it stays mounted."""
    if not console.mount_point(partition):
        return True
    if shutil.which("udisksctl"):
        subprocess.run(["udisksctl", "unmount", "-b", partition], capture_output=True)
    if console.mount_point(partition):
        subprocess.run(["umount", partition], capture_output=True)
    return not console.mount_point(partition)


def main(argv=None):
    ap = argparse.ArgumentParser(prog="duodecimo check", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--repair", action="store_true", help="repair what the check finds")
    ap.add_argument("--keep", action="store_true", help="leave the card open as a drive afterward")
    args = ap.parse_args(argv)

    if sys.platform in OTHER_SYSTEMS:
        transfer.main([])
        print(f"The card is open as a drive: {OTHER_SYSTEMS[sys.platform]}, then eject it.")
        return 0

    disk = console.find_disk() or transfer.open_drive()
    partition = disk + "1"
    if not unmount(partition):
        sys.exit(f"{partition} is mounted on {console.mount_point(partition)}; unmount it and try again")

    print(("Repairing" if args.repair else "Checking") + f" the card ({partition}):")
    if os.access(partition, os.R_OK | (os.W_OK if args.repair else 0)):
        sound = fsck(partition, args.repair)
    else:
        sound = udisks(partition, args.repair)
    if args.repair:
        print("The card is repaired." if sound else "The card could not be repaired.")
    elif sound:
        print("The card has no problems.")
    else:
        print("The card has problems: repair it with duodecimo check --repair.")

    if args.keep:
        print("The card is still open as a drive; end with: duodecimo transfer --eject")
    else:
        transfer.eject(disk)
        print("The card is returned; the Diptyx restarts.")
    return 0 if sound else 1
