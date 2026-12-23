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

"""Copy files to and from the Diptyx's card over Wi-Fi, list it, and delete from it.

  duodecimo cp [-r] SOURCE... TARGET   copy files; -r, folders too
  duodecimo ls [PATH]                  list a folder of the card
  duodecimo rm PATH...                 delete files, or empty folders, from the card

Paths on the card are written as scp writes remote ones, [HOST]:PATH, with PATH from the
card's root: ":books/a.epub", or "diptyx-2.local:books/a.epub" for another device. An empty
HOST is the Diptyx at $DUODECIMO_HOST, else diptyx.local. ls and rm take card paths with or
without the colon. As with scp, cp copies into TARGET when it is a folder (or ends in /),
and otherwise gives a single SOURCE that name; without -r, a folder is reported and skipped.

Fonts (.ttf, .otf, .otb, .pfb, .pfa) copied to the card always go to its fonts folder, and
hyphenation patterns (.hyph) to its hyphenation folder, whatever TARGET says, as the Diptyx
reads them only there; it adds new fonts a few seconds after they arrive, while it shows its
menus, and uses new hyphenation from the next book it opens. (duodecimo install installs whole
collections of either.)

With the Diptyx connected by USB and no HOST named, these go over the cable, to its file
server, while the device is in use; when the card is mounted (duodecimo mount), the kernel holds
the file server's port, and they go through the mount instead. Otherwise, or with --wifi, they use its web transfer:
choose "Transfer files over Wi-Fi" in its main menu first. Either way the firmware's own
data (book_data) is out of reach, and the open book cannot be replaced or deleted.
"""

import argparse
import errno
import os
import re
import shutil
import sys

from . import console, ninep, web

FONTS = (".ttf", ".otf", ".otb", ".pfb", ".pfa")
# The folders the Diptyx reads files of a kind from, by their extensions.
ROUTES = {FONTS: "/fonts", (".hyph",): "/hyphenation"}
REMOTE = re.compile(r"^([^/:]*):(.*)$")


def remote(spec):
    """(host, card path) for [HOST]:PATH, else None for a local path. A local file whose name
    holds a colon is written ./NAME, as with scp."""
    m = REMOTE.match(spec)
    return (m.group(1) or None, web.card_path(m.group(2))) if m else None


def parser(name, summary):
    ap = argparse.ArgumentParser(prog=f"duodecimo {name}", description=summary + "\n\n" + __doc__.split("\n\n", 1)[1],
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    web.add_arguments(ap)
    ap.add_argument("--wifi", action="store_true", help="use the web transfer even when the Diptyx is connected by USB")
    return ap


# The errors that mean a path is not a folder; any other means the card could not be read.
NOT_A_FOLDER = (errno.ENOENT, errno.ENOTDIR)


def device_for(args, host):
    """The USB file server when the Diptyx is connected and no host was named, else Wi-Fi."""
    if host:
        args.host = host
    elif not args.wifi and not getattr(args, "host_given", False):
        mounted = console.card_mount()
        if mounted:
            return MountedCard(mounted)
        port = console.find_files_port()
        if port:
            return ninep.UsbDevice(port)
        port = console.find_x3_port()
        if port:
            return ninep.UsbDevice(port, console=True)
    return web.Device(args)


class MountedCard:
    """The file commands' device (as web.Device offers it) through the card's 9P mount."""

    def __init__(self, root):
        self.root = root

    def local(self, path):
        return os.path.join(self.root, path.lstrip("/"))

    def list(self, path):
        """The folder's entries ({name, dir, size}), or None when it is not a folder.

        Any other failure is raised: the kernel refuses every user but the one the card was
        mounted for (EPERM), which is not a missing folder."""
        try:
            with os.scandir(self.local(path)) as entries:
                return [{"name": e.name, "dir": e.is_dir(), "size": 0 if e.is_dir() else e.stat().st_size}
                        for e in entries]
        except OSError as e:
            if e.errno in NOT_A_FOLDER:
                return None
            if e.errno in (errno.EPERM, errno.EACCES):
                raise OSError(e.errno, f"{e.strerror} (the card at {self.root} is mounted for another user)") from e
            raise

    def mkdir(self, folder):
        os.makedirs(self.local(folder), exist_ok=True)

    def put(self, path, f):
        try:
            with open(self.local(path), "wb") as out:
                shutil.copyfileobj(f, out, 1 << 20)
        except OSError as e:
            return e.strerror or str(e)
        return None

    def get(self, path, out):
        try:
            with open(self.local(path), "rb") as f:
                shutil.copyfileobj(f, out, 1 << 20)
        except OSError as e:
            return e.strerror or str(e)
        return None

    def delete(self, path):
        try:
            if os.path.isdir(self.local(path)):
                if os.listdir(self.local(path)):
                    return "not empty"
                os.rmdir(self.local(path))
            else:
                os.remove(self.local(path))
        except OSError as e:
            return "not empty" if e.errno == errno.ENOTEMPTY else (e.strerror or str(e))
        return None


def size(n):
    return f"{n} B" if n < 1024 else f"{n / 1024:.0f} KB" if n < 1 << 20 else f"{n / (1 << 20):.1f} MB"


def push(device, sources, target, recursive, folder_named):
    """Copy local files and folders to the card; folder_named says TARGET ended in /."""
    into = folder_named or target == "/" or len(sources) > 1 or device.list(target) is not None
    copies = []  # (local file, card path)
    failed = 0
    for source in sources:
        name = os.path.basename(os.path.normpath(source))
        if os.path.isdir(source):
            if not recursive:
                print(f"{source}: a folder (use -r to copy it)", file=sys.stderr)
                failed += 1
                continue
            base = target.rstrip("/") + "/" + name if into else target
            for root, dirs, files in os.walk(source):
                dirs.sort()
                rel = os.path.relpath(root, source).replace(os.sep, "/")
                folder = base if rel == "." else base.rstrip("/") + "/" + rel
                copies += [(os.path.join(root, f), folder.rstrip("/") + "/" + f)
                           for f in sorted(files) if not f.startswith(".")]
        elif os.path.isfile(source):
            copies.append((source, target.rstrip("/") + "/" + name if into else target))
        else:
            print(f"{source}: no such file", file=sys.stderr)
            failed += 1
    made, fonts = set(), 0
    for local, path in copies:
        for extensions, folder in ROUTES.items():
            if local.lower().endswith(extensions):
                path = folder + "/" + os.path.basename(path)
        folder = os.path.dirname(path)
        if folder != "/" and folder not in made:
            device.mkdir(folder)
            made.add(folder)
        print(f"{local} -> :{path} ({size(os.path.getsize(local))})", flush=True)
        with open(local, "rb") as f:
            error = device.put(path, f)
        if error:
            print(f"  {error}", file=sys.stderr)
            failed += 1
        elif path.startswith("/fonts/"):
            fonts += 1
    if fonts:
        print("The Diptyx adds the new fonts a few seconds after they arrive, while it shows its menus.")
    return failed


def pull_one(device, path, local, recursive):
    """Copy a card file to the local path, or with recursive a card folder to that folder."""
    entries = device.list(path)
    if entries is not None:
        if not recursive:
            print(f":{path}: a folder (use -r to copy it)", file=sys.stderr)
            return 1
        os.makedirs(local, exist_ok=True)
        return sum(pull_one(device, path.rstrip("/") + "/" + e["name"], os.path.join(local, e["name"]), True)
                   for e in entries)
    print(f":{path} -> {local}", flush=True)
    partial = local + ".part"
    with open(partial, "wb") as out:
        error = device.get(path, out)
    if error:
        os.remove(partial)
        print(f"  {error}", file=sys.stderr)
        return 1
    os.replace(partial, local)
    return 0


def pull(device, paths, target, recursive):
    """Copy card files and folders to the local target."""
    into = os.path.isdir(target) or target.endswith(os.sep) or len(paths) > 1
    if into:
        os.makedirs(target, exist_ok=True)
    return sum(pull_one(device, p, os.path.join(target, os.path.basename(p.rstrip("/")) or "card") if into else target,
                        recursive) for p in paths)


def cp_main(argv=None):
    ap = parser("cp", "Copy files, or with -r folders, to or from the Diptyx's card.")
    ap.add_argument("-r", "--recursive", action="store_true", help="copy folders and everything in them")
    ap.add_argument("sources", nargs="+", metavar="SOURCE")
    ap.add_argument("target", metavar="TARGET")
    args = ap.parse_args(argv)
    sources = [remote(s) for s in args.sources]
    target = remote(args.target)
    try:
        return copy(ap, args, sources, target)
    except OSError as e:
        sys.exit(f"{e.strerror or e}")


def copy(ap, args, sources, target):
    if target and not any(sources):
        device = device_for(args, target[0])
        failed = push(device, args.sources, target[1], args.recursive, args.target.endswith("/"))
    elif not target and all(sources):
        hosts = {host for host, _ in sources}
        if len(hosts) > 1:
            ap.error("copy from one device at a time")
        device = device_for(args, hosts.pop())
        failed = pull(device, [path for _, path in sources], args.target, args.recursive)
    else:
        ap.error("copy either local files to the card (TARGET is :PATH) or card files here (each SOURCE is :PATH)")
    return 1 if failed else 0


def card_arg(args, spec):
    """A card path given to ls or rm, with or without [HOST]:."""
    r = remote(spec)
    if r and r[0]:
        args.host = r[0]
        args.host_given = True
    return r[1] if r else web.card_path(spec)


def ls_main(argv=None):
    ap = parser("ls", "List a folder of the Diptyx's card.")
    ap.add_argument("path", nargs="?", default="/", metavar="PATH")
    args = ap.parse_args(argv)
    path = card_arg(args, args.path)
    try:
        entries = device_for(args, None).list(path)
    except OSError as e:
        sys.exit(f"{args.path}: {e.strerror or e}")
    if entries is None:
        sys.exit(f"{args.path}: no such folder on the card")
    for entry in sorted(entries, key=lambda e: (not e["dir"], e["name"].lower())):
        print(f"{'':>9}  {entry['name']}/" if entry["dir"] else f"{size(entry['size']):>9}  {entry['name']}")
    return 0


def rm_main(argv=None):
    ap = parser("rm", "Delete files, or empty folders, from the Diptyx's card.")
    ap.add_argument("paths", nargs="+", metavar="PATH")
    args = ap.parse_args(argv)
    paths = [card_arg(args, p) for p in args.paths]
    device = device_for(args, None)
    failed = 0
    for spec, path in zip(args.paths, paths):
        error = device.delete(path)
        if error:
            print(f"{spec}: {error}", file=sys.stderr)
            failed += 1
    return 1 if failed else 0
