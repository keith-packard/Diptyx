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

"""Install the font and hyphenation collections on the Diptyx's card.

  diptyx install --list                 list the collections
  diptyx install ID...                  install them over Wi-Fi
  diptyx install ID... --drive DIR      install them into the card mounted at DIR (diptyx transfer)

The collections are those the fonts page and the Diptyx's own web page offer, from the
repository's font-collections branch: book fonts, reading fonts, the full Unifont, hyphenation
for 81 languages, and Microsoft's core fonts for the web. Each zip holds the card's own folders
(fonts/, hyphenation/, and their licenses/), and its files go there.

Fonts this computer has installed, under /usr/share/fonts (Debian's fonts-urw-base35,
fonts-dejavu-core, fonts-dejavu-extra, fonts-sil-charis, and ttf-bitstream-vera), are copied
from there, with their packages' copyright files; only the rest are downloaded. With --offline nothing is downloaded, and fonts not
installed here are left out.

Microsoft's fonts may be copied only as their original installers, with their license
agreement, so they are fetched as those installers and unpacked here, with bsdtar or
cabextract, once the agreement is accepted: read it (--list names it), then give
--accept-microsoft-eula.

Over Wi-Fi, choose "Transfer files over Wi-Fi" in the Diptyx's main menu first; it adds new
fonts a few seconds after they arrive and uses new hyphenation from the next book it opens.
Written into a mounted card, they are found when the card is ejected and the Diptyx restarts.
"""

import argparse
import io
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import urllib.request
import zipfile

from . import web

SOURCE = "https://raw.githubusercontent.com/keith-packard/Diptyx/font-collections/fonts/"


def fetch(base, name):
    if not base.startswith(("http://", "https://")):
        return open(os.path.join(base, name), "rb").read()
    request = urllib.request.Request(base + name, headers={"User-Agent": "diptyx-tool"})
    with urllib.request.urlopen(request, timeout=300) as response:
        return response.read()


def size(n):
    return f"{n / 1048576:.1f} MB"


def microsoft_files(index, base):
    """Microsoft's fonts, from their original installers: (folder, name, data) for each."""
    tool = shutil.which("bsdtar") or shutil.which("cabextract")
    if not tool:
        sys.exit("unpacking Microsoft's installers needs bsdtar (libarchive-tools) or cabextract")
    ms = index["microsoft"]
    files = []
    with tempfile.TemporaryDirectory() as work:
        for installer in ms["installers"]:
            print(f"unpacking {installer['file']}", flush=True)
            path = os.path.join(work, installer["file"])
            open(path, "wb").write(fetch(base, "microsoft/" + installer["file"]))
            out = os.path.join(work, installer["file"] + ".d")
            os.makedirs(out)
            command = [tool, "-xf", path, "-C", out] if tool.endswith("bsdtar") else [tool, "-q", "-d", out, path]
            subprocess.run(command, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            for name in sorted(os.listdir(out)):
                if name.lower().endswith(".ttf"):
                    files.append(("fonts", name, open(os.path.join(out, name), "rb").read()))
        files.append(("fonts/licenses", "microsoft-eula.txt", fetch(base, ms["eula"])))
    return files


SYSTEM_FONTS = os.environ.get("DIPTYX_SYSTEM_FONTS", "/usr/share/fonts")


def system_fonts():
    """The fonts installed on this computer, by file name."""
    return {path.name: path for path in pathlib.Path(SYSTEM_FONTS).rglob("*") if path.is_file()}


def package_copyright(path):
    """(package, copyright file contents) for the Debian package holding path, or None."""
    try:
        owner = subprocess.run(["dpkg-query", "-S", str(path)], capture_output=True, text=True)
    except OSError:
        return None
    package = owner.stdout.split(":", 1)[0].strip() if owner.returncode == 0 else ""
    try:
        return package, open(f"/usr/share/doc/{package}/copyright", "rb").read()
    except OSError:
        return None


def collection_files(collection, base, local, offline):
    """A collection's files: (folder, name, data) for each. Fonts installed on this computer
    come from there; the rest, and their licenses, from the collection's zip."""
    names = [f for family in collection["families"] for f in family["files"]]
    here = [n for n in names if n in local]
    missing = [n for n in names if n not in local]
    files = []
    # What its families are, where their fonts do not say, for the font picker: carried in
    # the index, so it is written whether the fonts come from here or from the zip.
    classes = collection.get("classes")
    if classes:
        files.append(("fonts", classes["file"], classes["text"].encode()))
    licenses = {}
    for name in here:
        files.append(("fonts", name, local[name].read_bytes()))
        found = package_copyright(local[name])
        if found:
            licenses[found[0]] = found[1]
    files += [("fonts/licenses", f"{package}.txt", text) for package, text in sorted(licenses.items())]
    if here:
        print(f"{collection['title']}: {len(here)} of {len(names)} {collection.get('unit', 'fonts')} "
              "from this computer", flush=True)
    if not missing:
        return files
    if offline:
        print(f"{collection['title']}: left out, as they are not installed here: {', '.join(missing)}",
              file=sys.stderr)
        return files
    print(f"downloading {collection['title']} ({size(collection['size'])})", flush=True)
    with zipfile.ZipFile(io.BytesIO(fetch(base, collection["file"]))) as z:
        for name in z.namelist():
            folder, _, base_name = name.rpartition("/")
            if not base_name or not folder or folder.startswith("/") or ".." in folder.split("/"):
                continue
            if classes and base_name == classes["file"]:
                continue
            if folder.endswith("licenses") or base_name not in local:
                files.append((folder, base_name, z.read(name)))
    return files


def load_index(base, offline):
    """The collections' index: from base, or the copy this tool carries when offline or
    when base cannot be reached."""
    if not offline:
        try:
            return json.loads(fetch(base, "index.json"))
        except (OSError, ValueError) as e:
            print(f"could not fetch the collections' list ({e}); using the copy carried here", file=sys.stderr)
    return json.loads((pathlib.Path(__file__).parent / "collections.json").read_text())


def main(argv=None):
    ap = argparse.ArgumentParser(prog="diptyx install", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("ids", nargs="*", metavar="ID", help="the collections to install (diptyx install --list)")
    ap.add_argument("--list", action="store_true", help="list the collections")
    ap.add_argument("--drive", metavar="DIR", help="write into the card mounted at DIR instead of over Wi-Fi")
    ap.add_argument("--accept-microsoft-eula", action="store_true",
                    help="accept the license agreement of Microsoft's fonts, to install them")
    ap.add_argument("--offline", action="store_true",
                    help="download nothing: install only fonts this computer has")
    ap.add_argument("--source", default=SOURCE, help="where the collections are (default: the font-collections branch)")
    web.add_arguments(ap)
    args = ap.parse_args(argv)
    base = args.source if args.source.endswith("/") else args.source + "/"
    index = load_index(base, args.offline)
    collections = {c["id"]: c for c in index["collections"]}

    if args.list or not args.ids:
        local = system_fonts()
        for c in index["collections"]:
            names = [f for family in c["families"] for f in family["files"]]
            count = len(c["families"]) if c.get("unit") else len(names)
            here = sum(n in local for n in names)
            print(f"{c['id']:12} {c['title']} ({count} {c.get('unit', 'fonts')}, {size(c['size'])})"
                  + (f"; {here} installed on this computer" if here else ""))
        ms = index["microsoft"]
        print(f"{'microsoft':12} {ms['title']} ({size(sum(i['size'] for i in ms['installers']))}); "
              f"its license agreement: {base}{ms['eula']}")
        return 0

    unknown = [i for i in args.ids if i not in collections and i != "microsoft"]
    if unknown:
        ap.error(f"no collection {', '.join(unknown)} (diptyx install --list)")
    if "microsoft" in args.ids and not args.accept_microsoft_eula:
        sys.exit(f"Microsoft's fonts need their license agreement accepted: read {base}{index['microsoft']['eula']}, "
                 "then give --accept-microsoft-eula")

    if args.drive:
        def write(folder, name, data):
            os.makedirs(os.path.join(args.drive, folder), exist_ok=True)
            with open(os.path.join(args.drive, folder, name), "wb") as f:
                f.write(data)
            return None
    else:
        device = web.Device(args)
        made = set()

        def write(folder, name, data):
            parts = folder.split("/")
            for i in range(1, len(parts) + 1):
                path = "/" + "/".join(parts[:i])
                if path not in made:
                    device.mkdir(path)
                    made.add(path)
            return device.put(f"/{folder}/{name}", data)

    written = failed = 0
    local = system_fonts()
    for id in args.ids:
        if id == "microsoft":
            if args.offline:
                print("Microsoft's fonts: left out, as they must be downloaded", file=sys.stderr)
                continue
            files = microsoft_files(index, base)
        else:
            files = collection_files(collections[id], base, local, args.offline)
        for folder, name, data in files:
            error = write(folder, name, data)
            if error:
                print(f"{folder}/{name}: {error}", file=sys.stderr)
                failed += 1
            elif not folder.endswith("licenses") and name != "index.txt":
                written += 1
    where = f"the card at {args.drive}" if args.drive else "the Diptyx"
    print(f"wrote {written} files to {where}" + (f", {failed} failed" if failed else ""))
    if not args.drive:
        print("The Diptyx adds new fonts a few seconds after they arrive, while it shows its menus, "
              "and uses new hyphenation from the next book it opens.")
    else:
        print("Eject the card (diptyx transfer --eject); the Diptyx restarts and finds them.")
    return 1 if failed else 0
