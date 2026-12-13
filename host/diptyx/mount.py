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

"""Mount the Diptyx's card on a folder, over USB, while the device is in use.

  diptyx mount [DIR]      mount the card
  diptyx mount -u [DIR]   unmount it

The Diptyx serves its card as 9P2000.L on its second USB serial port, and Linux mounts that
with its own 9P client (the 9p and 9pnet_fd modules), reading and writing the port as a file
(trans=fd). With the diptyx package installed, the card is mounted whenever the Diptyx is
plugged in, by diptyx-mount.service, for the user logged in at its seat, at /media/USER/diptyx
(or DIPTYX_MOUNT in /etc/default/diptyx); without DIR, or with that folder, these start and
stop the service, which the user at the seat may do without a password. Mounting anywhere
else needs root: mount runs through sudo unless already root.
The files are the mounting user's, and other users cannot reach them. The firmware stays the card's only
writer, so the card cannot be damaged by two systems writing it at once; its own data
(book_data) is not shown, and the book open on the device cannot be replaced or deleted.
Books added or removed join the library at once, and fonts a few seconds after they stop
arriving, while the device shows its menus.
"""

import argparse
import os
import shlex
import shutil
import subprocess
import sys
import time

from . import console


SERVICE = "diptyx-mount.service"


def service_folder():
    """Where diptyx-mount.service mounts the card for this user, when the service is installed,
    else None."""
    try:
        state = subprocess.run(["systemctl", "show", "-P", "LoadState", SERVICE],
                               capture_output=True, text=True).stdout.strip()
    except OSError:
        return None
    if state != "loaded":
        return None
    import pwd
    folder = os.path.join("/media", pwd.getpwuid(os.getuid()).pw_name, "diptyx")
    try:
        for line in open("/etc/default/diptyx"):
            name, _, value = line.strip().partition("=")
            if name.strip() == "DIPTYX_MOUNT" and value.strip():
                folder = value.strip().strip("\"'")
    except OSError:
        pass
    return folder


def octal(text):
    try:
        bits = int(text, 8)
    except ValueError:
        raise argparse.ArgumentTypeError(f"{text}: not an octal mask")
    if not 0 <= bits <= 0o777:
        raise argparse.ArgumentTypeError(f"{text}: not a permission mask")
    return bits


def mount_main(argv=None):
    ap = argparse.ArgumentParser(prog="diptyx mount", description=__doc__.split("\n\n", 1)[1],
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-u", "--unmount", action="store_true", help="unmount the card")
    ap.add_argument("--msize", type=int, default=16384, help="largest 9P message (default 16384)")
    for mask, what in (("umask", "files and folders"), ("dmask", "folders"), ("fmask", "files")):
        ap.add_argument(f"--{mask}", metavar="OCTAL", type=octal,
                        help=f"permission bits to clear on {what}, as vfat's {mask}= (shares the card "
                             "with the owner's group, the kernel checking each user's access)")
    ap.add_argument("dir", metavar="DIR", nargs="?",
                    help="where to mount it (default: where diptyx-mount.service does)")
    args = ap.parse_args(argv)
    # The package's service mounts the card at its folder, and its polkit rule lets the
    # user at the seat start and stop it without a password.
    folder = service_folder()
    same = lambda a, b: os.path.realpath(a) == os.path.realpath(b)
    if folder and (args.dir is None or same(args.dir, folder)):
        if not args.unmount and any(getattr(args, m) is not None for m in ("umask", "dmask", "fmask")):
            ap.error("the service mounts with DIPTYX_UMASK from /etc/default/diptyx: set it there")
        return subprocess.call(["systemctl", "stop" if args.unmount else "start", SERVICE])
    if args.dir is None:
        ap.error("give DIR: diptyx-mount.service is not installed")
    sudo = [] if os.geteuid() == 0 else ["sudo"]
    if args.unmount:
        return subprocess.call(sudo + ["umount", args.dir])
    port = console.find_files_port()
    if not port:
        sys.exit("no Diptyx file server found on USB: connect the Diptyx (firmware 1.2.0+keithp4 or later)")
    if not os.path.isdir(args.dir):
        sys.exit(f"{args.dir}: not a folder")
    # The package's mount(8) helper opens the port as the kernel needs it; without it (run
    # from the source), a shell does, as sudo gives it a terminal of its own. Either way the
    # card is this user's alone, with their group (root's own mount: each user as themselves).
    helper = shutil.which("mount.diptyx", path=os.pathsep.join(["/usr/sbin", "/sbin", os.environ.get("PATH", "")]))
    masks = {m: getattr(args, m) for m in ("umask", "dmask", "fmask") if getattr(args, m) is not None}
    if helper:
        owner = [] if os.getuid() == 0 and not masks else ["-o", f"uid={os.getuid()},gid={os.getgid()}"]
        owner += [o for m, bits in masks.items() for o in ("-o", f"{m}={bits:o}")]
        return subprocess.call(sudo + ["mount", "-t", "diptyx"] + owner +
                               [os.path.realpath(port), os.path.abspath(args.dir)])
    p, d = shlex.quote(os.path.realpath(port)), shlex.quote(os.path.abspath(args.dir))
    # As mount.diptyx's uid= does: uname names the user and group to the firmware.
    uid, gid = os.getuid(), os.getgid()
    access = "user" if uid == 0 and not masks else f"{uid},uname={uid}:{gid}"
    if masks:
        # As mount.diptyx's masks do: every user attaches as themselves and the kernel checks
        # their access by the modes the firmware shows, which the aname names.
        umask = masks.get("umask", 0o022)
        dmode = 0o777 & ~masks.get("dmask", umask)
        fmode = 0o666 & ~masks.get("fmask", umask)
        access = f"client,uname={uid}:{gid},aname=time={int(time.time())};uid={uid};dmode={dmode:o};fmode={fmode:o};gid={gid}"
    options = f"trans=fd,rfdno=3,wfdno=3,version=9p2000.L,msize={args.msize},access={access},nosuid,nodev,noexec"
    # The port stays open in the kernel's 9P client after this shell exits. TIOCEXCL makes
    # any later open of it fail (EBUSY), so no other program can take the kernel's replies.
    excl = shlex.quote(sys.executable) + " -c 'import fcntl, termios; fcntl.ioctl(3, termios.TIOCEXCL)'"
    script = f"exec 3<>{p} && stty -F {p} raw -echo -ixon && {excl} && mount -t 9p -o {shlex.quote(options)} diptyx {d}"
    return subprocess.call(sudo + ["sh", "-c", script])
