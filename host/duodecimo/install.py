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

  duodecimo install --list              list the collections
  duodecimo install ID...               install them over Wi-Fi
  duodecimo install ID... --drive DIR   install them into the card mounted at DIR (duodecimo transfer)

The collections are those the fonts page and the Diptyx's own web page offer, from the
repository's font-collections branch: book fonts, reading fonts, the world's writing systems,
Chinese, Japanese, and Korean, historic scripts, the full Unifont, hyphenation for 81
languages, the interface's reviewed translations, sample books, and Microsoft's core fonts for
the web. Each
zip holds the card's own folders (fonts/, hyphenation/, locale/, Samples/, and the licenses/), and its
files go there, checked against the
SHA-256 the collections' list gives. They are the collections' own builds, hinted for the
panels, never a font of the same name this computer has, which may be another build. --source
names another place to take them from, a URL or a folder (a copy of the branch's fonts/).

Microsoft's fonts may be copied only as their original installers, with their license
agreement, so they are fetched as those installers and unpacked here, with bsdtar or
cabextract, once the agreement is accepted: read it (--list names it), then give
--accept-microsoft-eula.

Over Wi-Fi, choose "Transfer files over Wi-Fi" in the Diptyx's main menu first; it adds new
fonts a few seconds after they arrive and uses new hyphenation from the next book it opens.
Written into a mounted card, they are found when the card is ejected and the Diptyx restarts.
"""

import argparse
import hashlib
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

SOURCE = "https://raw.githubusercontent.com/keith-packard/duodecimo/font-collections/fonts/"


def fetch(base, name):
    if not base.startswith(("http://", "https://")):
        return open(os.path.join(base, name), "rb").read()
    request = urllib.request.Request(base + name, headers={"User-Agent": "duodecimo-tool"})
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


def collection_files(collection, base):
    """A collection's files, (folder, name, data) for each, from its zip, checked against the
    SHA-256 the collections' list gives."""
    print(f"downloading {collection['title']} ({size(collection['size'])})", flush=True)
    data = fetch(base, collection["file"])
    digest = hashlib.sha256(data).hexdigest()
    if collection.get("sha256") and digest != collection["sha256"]:
        sys.exit(f"{collection['file']}: SHA-256 {digest}, not the list's {collection['sha256']}")
    files = []
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        for name in z.namelist():
            folder, _, base_name = name.rpartition("/")
            if not base_name or not folder or folder.startswith("/") or ".." in folder.split("/"):
                continue
            files.append((folder, base_name, z.read(name)))
    return files


def load_index(base):
    """The collections' list, from base; for --list, the copy this tool carries when base
    cannot be reached."""
    try:
        return json.loads(fetch(base, "index.json"))
    except (OSError, ValueError) as e:
        print(f"could not fetch the collections' list ({e}); using the copy carried here", file=sys.stderr)
    return json.loads((pathlib.Path(__file__).parent / "collections.json").read_text())


def main(argv=None):
    ap = argparse.ArgumentParser(prog="duodecimo install", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("ids", nargs="*", metavar="ID", help="the collections to install (duodecimo install --list)")
    ap.add_argument("--list", action="store_true", help="list the collections")
    ap.add_argument("--drive", metavar="DIR", help="write into the card mounted at DIR instead of over Wi-Fi")
    ap.add_argument("--accept-microsoft-eula", action="store_true",
                    help="accept the license agreement of Microsoft's fonts, to install them")
    ap.add_argument("--source", default=SOURCE, help="where the collections are (default: the font-collections branch)")
    web.add_arguments(ap)
    args = ap.parse_args(argv)
    base = args.source if args.source.endswith("/") else args.source + "/"
    index = load_index(base)
    collections = {c["id"]: c for c in index["collections"]}

    if args.list or not args.ids:
        for c in index["collections"]:
            names = [f for family in c["families"] for f in family["files"]]
            count = len(c["families"]) if c.get("unit") else len(names)
            print(f"{c['id']:12} {c['title']} ({count} {c.get('unit', 'fonts')}, {size(c['size'])})")
        ms = index["microsoft"]
        print(f"{'microsoft':12} {ms['title']} ({size(sum(i['size'] for i in ms['installers']))}); "
              f"its license agreement: {base}{ms['eula']}")
        return 0

    unknown = [i for i in args.ids if i not in collections and i != "microsoft"]
    if unknown:
        ap.error(f"no collection {', '.join(unknown)} (duodecimo install --list)")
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
    for id in args.ids:
        if id == "microsoft":
            files = microsoft_files(index, base)
        else:
            files = collection_files(collections[id], base)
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
        print("Eject the card (duodecimo transfer --eject); the Diptyx restarts and finds them.")
    return 1 if failed else 0
