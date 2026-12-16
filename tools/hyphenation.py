"""Hyphenation patterns for the Diptyx, from TeX's hyph-utf8 (github.com/hyphenation/tex-hyphen).

Each language becomes one LANG.hyph file, which the firmware reads from the card's
hyphenation folder (and has US and British English built in):

    # Hyphenation for LANG (its title), from hyph-utf8 at COMMIT; its license is licenses/LANG.txt
    left 2
    right 3
    table 41234
    patterns
    .ach4
    ...
    exceptions
    as-so-ciate
    ...

left and right are the fewest letters a break may leave before and after it ("hyphenmins"
for typesetting, from the language's .tex). Patterns are Liang's: letters with digits between
them, a word's ends marked with "."; they are sorted by their letters' UTF-8 bytes, so the
firmware reads them into its table in order, without sorting. table is the size of that table
in bytes, a length byte, the letters, and two digits a byte for each pattern, so it can be
made at once. Exceptions are words with their breaks marked by "-".
index.txt maps language tags, as books give them, to files: each file's own tag, and a bare
language for the variant used when a book names no other ("en en-us", "de de-1996").
licenses/LANG.txt holds the header of the language's .tex, its authors and license.

The files come from the pinned commit in hyph-utf8.json, each checked against the git blob
hash recorded there, so the output depends only on that commit. They are downloaded, or read
from a copy of hyph-utf8 such as TeX Live's (--from DIR, searched for each file by name);
--unchecked takes the copy's files as they are, for a distribution whose version is not the
pinned one, and names the folder rather than the commit in each file.

    tools/hyphenation.py [--from DIR [--unchecked]] OUTDIR [LANG...]
                                              (all languages when none is named)

The firmware's built-in US and British English (firmware_source/src/hyphenation) are
    tools/hyphenation.py firmware_source/src/hyphenation en-us en-gb
"""

import argparse
import hashlib
import json
import os
import re
import sys
import urllib.request

MANIFEST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "hyph-utf8.json")
RAW = "https://raw.githubusercontent.com"

# The variant a bare language means, where it has several; otherwise a language with one
# file is its own alias.
PREFERRED = {"de": "de-1996", "el": "el-monoton", "en": "en-us", "fi": "fi", "la": "la",
             "mn": "mn-cyrl", "sr": "sr-cyrl", "sh": "sh-latn", "no": "nb"}
# Bare languages that get no alias: Chinese books are mostly in characters, which no pattern
# breaks, and their Latin words should not be broken by pinyin's patterns.
NO_ALIAS = {"zh"}


def manifest():
    return json.load(open(MANIFEST))


def languages():
    return sorted(n[5:-8] for n in manifest()["files"] if n.endswith(".pat.txt"))


def blob_hash(data):
    return hashlib.sha1(b"blob %d\0" % len(data) + data).hexdigest()


class Source:
    """Where hyph-utf8's files are read: downloaded from the pinned commit, or a local copy."""
    def __init__(self, folder=None, checked=True):
        self.folder, self.checked, self.found = folder, checked, {}
        if folder:
            for root, _, names in os.walk(folder):
                for name in names:
                    self.found.setdefault(name, os.path.join(root, name))

    def get(self, name):
        """A file of hyph-utf8, checked against the pinned commit's git blob hash."""
        m = manifest()
        if self.folder:
            if name not in self.found:
                raise SystemExit(f"{name}: not in {self.folder}")
            data = open(self.found[name], "rb").read()
        else:
            folder = m["tex"] if name.endswith(".tex") else m["txt"]
            with urllib.request.urlopen(f"{RAW}/{m['repository']}/{m['commit']}/{folder}/{name}") as response:
                data = response.read()
        if self.checked and blob_hash(data) != m["files"][name]:
            raise SystemExit(f"{name}: git blob {blob_hash(data)}, expected {m['files'][name]}")
        return data

    def has(self, name):
        return name in self.found if self.folder and not self.checked else name in manifest()["files"]

    def origin(self):
        return f"hyph-utf8 at {manifest()['commit'][:12]}" if self.checked else f"hyph-utf8 in {self.folder}"


def fetch(source, name):
    return source.get(name)


def header(tex):
    """The .tex file's leading comment block: its title, authors, and license."""
    lines = []
    for line in tex.decode("utf-8").splitlines():
        if not line.startswith("%"):
            break
        lines.append(line[2:] if line.startswith("% ") else line[1:])
    return "\n".join(lines).strip() + "\n"


def hyphenmins(text):
    """(left, right) for typesetting, from the header's hyphenmins block; TeX's 2 and 3 else."""
    m = re.search(r"hyphenmins:\s*\n\s*typesetting:\s*\n\s*left:\s*(\d+)\s*\n\s*right:\s*(\d+)", text)
    return (int(m.group(1)), int(m.group(2))) if m else (2, 3)


def title(text):
    m = re.search(r"^title:\s*(.+)$", text, re.M)
    return m.group(1).strip() if m else ""


def convert(fetcher, lang):
    """(LANG.hyph's bytes, its license's bytes) for a language."""
    info = header(fetch(fetcher, f"hyph-{lang}.tex"))
    left, right = hyphenmins(info)
    patterns = fetch(fetcher, f"hyph-{lang}.pat.txt").decode("utf-8").split()
    letters = lambda p: re.sub(r"[0-9]", "", p).encode("utf-8")
    patterns.sort(key=letters)
    table = sum(1 + len(letters(p)) + (len(re.sub(r"[0-9]", "", p)) + 2) // 2 for p in patterns)
    exceptions = fetch(fetcher, f"hyph-{lang}.hyp.txt").decode("utf-8").split() if fetcher.has(f"hyph-{lang}.hyp.txt") else []
    out = [f"# Hyphenation for {lang} ({title(info)}), from {fetcher.origin()}; its license is licenses/{lang}.txt",
           f"left {left}", f"right {right}", f"table {table}", "patterns", *patterns]
    if exceptions:
        out += ["exceptions", *exceptions]
    return ("\n".join(out) + "\n").encode("utf-8"), info.encode("utf-8")


def index(langs):
    """index.txt: each language's own tag, then bare languages for their preferred variant."""
    lines = [f"{lang} {lang}" for lang in langs]
    bare = {}
    for lang in langs:
        bare.setdefault(lang.split("-")[0], []).append(lang)
    for primary, variants in sorted(bare.items()):
        choice = None if primary in NO_ALIAS else PREFERRED.get(primary, variants[0] if len(variants) == 1 else None)
        if choice in langs and primary != choice:
            lines.append(f"{primary} {choice}")
    for alias, choice in sorted(PREFERRED.items()):
        if alias not in bare and choice in langs:
            lines.append(f"{alias} {choice}")
    return ("\n".join(lines) + "\n").encode("utf-8")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--from", dest="folder", help="a copy of hyph-utf8 to read the files from")
    ap.add_argument("--unchecked", action="store_true", help="take that copy's files without checking them")
    ap.add_argument("out")
    ap.add_argument("langs", nargs="*")
    args = ap.parse_args()
    source = Source(args.folder, not args.unchecked)
    langs = args.langs or languages()
    os.makedirs(os.path.join(args.out, "licenses"), exist_ok=True)
    for lang in langs:
        hyph, lic = convert(source, lang)
        open(os.path.join(args.out, f"{lang}.hyph"), "wb").write(hyph)
        open(os.path.join(args.out, "licenses", f"{lang}.txt"), "wb").write(lic)
    open(os.path.join(args.out, "index.txt"), "wb").write(index(langs))


if __name__ == "__main__":
    main()
