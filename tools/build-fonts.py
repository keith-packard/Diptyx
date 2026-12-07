#!/usr/bin/env python3
"""Build the font collections the flasher page installs on a Diptyx's SD card.

    tools/build-fonts.py --firmware PATH/TO/Diptyx [--cache DIR]

Writes fonts/COLLECTION.zip for each collection below, each holding fonts/ (the fonts, for
the card's fonts folder) and fonts/licenses/, and fonts/hyphenation.zip, holding hyphenation/
(the patterns of TeX's hyph-utf8 for 81 languages, for the card's hyphenation folder; see
hyphenation.py), and fonts/index.json describing them. A zip's folders are the card's. Every
source is downloaded from a pinned address and checked against its SHA-256, so the zips are
the same each time (their files carry a fixed date).

The Microsoft core fonts for the web are not repackaged: their EULA allows copies of the
original installers only, true and complete, with the EULA. Their installers go to
fonts/microsoft/ as they are, after checking them against Debian's checksums
(msttcorefonts 3.8.1, cabfiles.sha256sums), with the EULA, and the page extracts the fonts
in the reader's browser once the reader has accepted it.

--firmware is a checkout of the keithp branch: the full Unifont is built by its
firmware_source/make_ui_fonts.py, which needs fontTools.
"""

import argparse
import datetime
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
import zipfile

DEBIAN = "https://deb.debian.org/debian/pool/main/f"
RAW = "https://raw.githubusercontent.com"
COREFONTS = "https://downloads.sourceforge.net/corefonts"
UNIFONT = "https://unifoundry.com/pub/unifont/unifont-18.0.02/font-builds"
FIXED_DATE = (2026, 12, 6, 0, 0, 0)

# Each source: its address and SHA-256, and for Debian packages the paths taken from it.
DEBS = {
    "liberation": (f"{DEBIAN}/fonts-liberation/fonts-liberation_2.1.5-3_all.deb",
                   "3d5c47480067b9615f6bf9b0eda6eefcab9d837af609827015445e8e759b5b8c"),
    "urw": (f"{DEBIAN}/fonts-urw-base35/fonts-urw-base35_20200910-9_all.deb",
            "2437749f51c187c2f9382db03aa9c62a0681651e8d0f39f97574815d13f2b3d2"),
    "dejavu-core": (f"{DEBIAN}/fonts-dejavu/fonts-dejavu-core_2.37-9_all.deb",
                    "b86ec13576ccf766f7066e783cf06ebd7af955d22276ccceac41b7ffefdcf8eb"),
    "dejavu-extra": (f"{DEBIAN}/fonts-dejavu/fonts-dejavu-extra_2.37-9_all.deb",
                     "879ec04d78f32c313be77a0de1b5bb32decef853804e417aed088c962bf14460"),
    "ebgaramond": (f"{DEBIAN}/fonts-ebgaramond/fonts-ebgaramond_0.016%2bgit20230418-2_all.deb",
                   "6d2f5abe9b397ddd0009dd007389fd335bd5254d6361d5eeb435f5b8e653d34f"),
    "charis": (f"{DEBIAN}/fonts-sil-charis/fonts-sil-charis_6.200-1_all.deb",
               "32dfad16433ca969f37b8ed0cda053b8493c50bab3310d973d2d89724902f45e"),
    "vera": ("https://deb.debian.org/debian/pool/main/t/ttf-bitstream-vera/ttf-bitstream-vera_1.10-11_all.deb",
             "83b93d840399322bb190bb2207f529648aaba4e90dc5c6629217584805c48473"),
    "atkinson": (f"{DEBIAN}/fonts-atkinson-hyperlegible/fonts-atkinson-hyperlegible_0.0%7egit20210430.1cb3116-5_all.deb",
                 "0e989ef6afa6ffb8e2c6ad4f13e2746ac401b10c216ede2bfc321534f011c61c"),
}

GITHUB = {
    "gelasio": "SorkinType/Gelasio/7ab20e7e5c42791e603b9ee3201a0b49849cfdb2",
    "librebaskerville": "impallari/Libre-Baskerville/9852edf75ece3af500a5ec61245f94788c3d4633",
    "jost": "indestructible-type/Jost/35f141c970538f1ed0f235789c19156b3ce2a762",
    "literata": "googlefonts/literata/0c2761b727a1b3a7cffd313c37f0f5163dfc7a63",
}


def deb(name, folder, files, license_name):
    return {"deb": name, "folder": folder, "files": files, "license": license_name}


def github(name, folder, files):
    return {"github": name, "folder": folder, "files": files, "license": "OFL.txt"}


URW = "/usr/share/fonts/opentype/urw-base35"
COLLECTIONS = [
    {
        "id": "standins",
        "title": "Book fonts",
        "description": "Free fonts for the ones books ask for most: Times, Arial, Helvetica, "
                       "Courier, Georgia, Palatino, Century Schoolbook, Bookman, Garamond, "
                       "Baskerville, Futura, and Verdana, with the same widths where they exist.",
        "families": [
            ("Liberation Serif, Sans, and Mono (for Times New Roman, Arial, and Courier New)",
             deb("liberation", "/usr/share/fonts/truetype/liberation",
                 [f"Liberation{k}-{s}.ttf" for k in ("Serif", "Sans", "Mono")
                  for s in ("Regular", "Bold", "Italic", "BoldItalic")], "liberation")),
            ("URW base 35 (for Times, Helvetica, Courier, Palatino, Century Schoolbook, "
             "Bookman, Avant Garde, and Zapf Chancery)",
             deb("urw", URW,
                 [f"NimbusRoman-{s}.otf" for s in ("Regular", "Bold", "Italic", "BoldItalic")]
                 + [f"NimbusSans-{s}.otf" for s in ("Regular", "Bold", "Italic", "BoldItalic")]
                 + [f"NimbusMonoPS-{s}.otf" for s in ("Regular", "Bold", "Italic", "BoldItalic")]
                 + [f"P052-{s}.otf" for s in ("Roman", "Bold", "Italic", "BoldItalic")]
                 + [f"C059-{s}.otf" for s in ("Roman", "Bold", "Italic", "BdIta")]
                 + [f"URWBookman-{s}.otf" for s in ("Light", "Demi", "LightItalic", "DemiItalic")]
                 + [f"URWGothic-{s}.otf" for s in ("Book", "Demi", "BookOblique", "DemiOblique")]
                 + ["Z003-MediumItalic.otf"], "urw-base35")),
            ("DejaVu Sans (for Verdana and Tahoma)",
             deb("dejavu-core", "/usr/share/fonts/truetype/dejavu",
                 ["DejaVuSans.ttf", "DejaVuSans-Bold.ttf"], "dejavu")),
            ("DejaVu Sans, oblique",
             deb("dejavu-extra", "/usr/share/fonts/truetype/dejavu",
                 ["DejaVuSans-Oblique.ttf", "DejaVuSans-BoldOblique.ttf"], "dejavu")),
            ("Gelasio (for Georgia)",
             github("gelasio", "fonts/ttf",
                    [f"Gelasio-{s}.ttf" for s in ("Regular", "Bold", "Italic", "BoldItalic")])),
            ("EB Garamond (for Garamond)",
             deb("ebgaramond", "/usr/share/fonts/opentype/ebgaramond",
                 ["EBGaramond12-Regular.otf", "EBGaramond12-Bold.otf", "EBGaramond12-Italic.otf"],
                 "ebgaramond")),
            ("Libre Baskerville (for Baskerville)",
             github("librebaskerville", "fonts/ttf",
                    [f"LibreBaskerville-{s}.ttf" for s in ("Regular", "Bold", "Italic", "BoldItalic")])),
            ("Jost (for Futura)",
             github("jost", "fonts/ttf",
                    [f"Jost-{s}.ttf" for s in ("400-Book", "700-Bold", "400-BookItalic", "700-BoldItalic")])),
            ("Charis SIL",
             deb("charis", "/usr/share/fonts/truetype/charis",
                 [f"CharisSIL-{s}.ttf" for s in ("Regular", "Bold", "Italic", "BoldItalic")], "charis-sil")),
        ],
    },
    {
        "id": "reading",
        "title": "Reading fonts",
        "description": "Literata, designed for reading on screens, Atkinson Hyperlegible, "
                       "designed for readers with low vision, and Bitstream Vera Serif, which "
                       "the firmware also builds in, for older firmware.",
        "families": [
            ("Literata",
             github("literata", "fonts/ttf",
                    [f"Literata-{s}.ttf" for s in ("Regular", "Bold", "Italic", "BoldItalic")])),
            ("Atkinson Hyperlegible",
             deb("atkinson", "/usr/share/fonts/opentype/atkinson-hyperlegible",
                 [f"AtkinsonHyperlegible-{s}.otf" for s in ("Regular", "Bold", "Italic", "BoldItalic")],
                 "atkinson-hyperlegible")),
            ("Bitstream Vera Serif",
             deb("vera", "/usr/share/fonts/truetype/ttf-bitstream-vera",
                 ["VeraSe.ttf", "VeraSeBd.ttf"], "bitstream-vera")),
        ],
    },
    {
        "id": "unifont",
        "title": "Every alphabet (Unifont)",
        "description": "GNU Unifont 18.0.02 in full, a bitmap font covering nearly all of Unicode, "
                       "used for characters a book's font lacks.",
        "families": [("Unifont", {"unifont": True})],
    },
]

MICROSOFT = {
    "andale32.exe": "0524fe42951adc3a7eb870e32f0920313c71f170c859b5f770d82b4ee111e970",
    "arial32.exe": "85297a4d146e9c87ac6f74822734bdee5f4b2a722d7eaa584b7f2cbf76f478f6",
    "arialb32.exe": "a425f0ffb6a1a5ede5b979ed6177f4f4f4fdef6ae7c302a7b7720ef332fec0a8",
    "comic32.exe": "9c6df3feefde26d4e41d4a4fe5db2a89f9123a772594d7f59afd062625cd204e",
    "courie32.exe": "bb511d861655dde879ae552eb86b134d6fae67cb58502e6ff73ec5d9151f3384",
    "georgi32.exe": "2c2c7dcda6606ea5cf08918fb7cd3f3359e9e84338dc690013f20cd42e930301",
    "impact32.exe": "6061ef3b7401d9642f5dfdb5f2b376aa14663f6275e60a51207ad4facf2fccfb",
    "times32.exe": "db56595ec6ef5d3de5c24994f001f03b2a13e37cee27bc25c58f6f43e8f807ab",
    "trebuc32.exe": "5a690d9bb8510be1b8b4fe49f1f2319651fe51bbe54775ddddd8ef0bd07fdac9",
    "verdan32.exe": "c1cb61255e363166794e47664e2f21af8e3a26cb6346eb8d2ae2fa85dd5aad96",
    "webdin32.exe": "64595b5abc1080fba8610c5c34fab5863408e806aafe84653ca8575bed17d75a",
}
MICROSOFT_TITLE = "Microsoft core fonts for the web"
MICROSOFT_DESCRIPTION = ("Georgia, Verdana, Times New Roman, Arial, Courier New, Trebuchet MS, "
                         "Andale Mono, Comic Sans MS, Impact, and Webdings, extracted in your "
                         "browser from Microsoft's original installers once you accept their license.")

UNIFONT_SOURCES = {
    "unifont-18.0.02.hex.gz": "d3ce17bd594725ae99c2b15b964852d3c697f041c24cb977ea263dbef8363b7c",
    "unifont_upper-18.0.02.hex.gz": "04b829ca80ab5cd95aa978117874baa4c74c317ead7baddf29264e8108832190",
}
UNIFONT_LICENSE = ("https://unifoundry.com/LICENSE.txt",
                   "1e74cb82bf476843e97c2596297b04219b1a7e51f7238944a8c031cb9401fa87")


class Fetcher:
    def __init__(self, cache):
        self.cache = cache
        os.makedirs(cache, exist_ok=True)

    def get(self, url, sha256=None):
        path = os.path.join(self.cache, hashlib.sha256(url.encode()).hexdigest()[:16] + "-" + url.rsplit("/", 1)[-1])
        if not os.path.exists(path):
            print(f"fetching {url}", file=sys.stderr)
            request = urllib.request.Request(url, headers={"User-Agent": "diptyx-build-fonts"})
            with urllib.request.urlopen(request, timeout=300) as response, open(path + ".part", "wb") as out:
                shutil.copyfileobj(response, out)
            os.rename(path + ".part", path)
        data = open(path, "rb").read()
        digest = hashlib.sha256(data).hexdigest()
        if sha256 and digest != sha256:
            raise SystemExit(f"{url}: SHA-256 {digest}, expected {sha256}")
        return data, digest


def deb_files(data):
    """The files in a Debian package's data.tar.xz, by path without the leading "./"."""
    assert data[:8] == b"!<arch>\n"
    at = 8
    while at < len(data):
        name = data[at:at + 16].decode().strip().rstrip("/")
        size = int(data[at + 48:at + 58].decode().strip())
        body = data[at + 60:at + 60 + size]
        at += 60 + size + (size & 1)
        if name.startswith("data.tar"):
            files = {}
            with tarfile.open(fileobj=io.BytesIO(body)) as tar:
                for member in tar.getmembers():
                    if member.isfile():
                        files["/" + member.name.lstrip("./")] = tar.extractfile(member).read()
            return files
    raise SystemExit("no data.tar in the package")


class Pack:
    """A zip whose files carry a fixed date, so its bytes depend only on its contents."""

    def __init__(self, path):
        self.zip = zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=9)
        self.fonts = []

    def add(self, name, data, font=True):
        info = zipfile.ZipInfo(("fonts/" if font else "fonts/licenses/") + name, FIXED_DATE)
        info.compress_type = zipfile.ZIP_DEFLATED
        info.external_attr = 0o644 << 16
        self.zip.writestr(info, data)
        if font:
            self.fonts.append(name)

    def add_path(self, path, data):
        """A file at its own path on the card."""
        info = zipfile.ZipInfo(path, FIXED_DATE)
        info.compress_type = zipfile.ZIP_DEFLATED
        info.external_attr = 0o644 << 16
        self.zip.writestr(info, data)

    def close(self):
        self.zip.close()


def build_unifont(fetcher, firmware):
    with tempfile.TemporaryDirectory() as work:
        sources = os.path.join(work, "sources")
        os.makedirs(sources)
        for name, sha in UNIFONT_SOURCES.items():
            data, _ = fetcher.get(f"{UNIFONT}/{name}", sha)
            open(os.path.join(sources, name), "wb").write(data)
        # make_ui_fonts.py also rebuilds the firmware's embedded subset beside it, so it runs
        # from a copy.
        tool = os.path.join(work, "tool")
        os.makedirs(tool)
        shutil.copy(os.path.join(firmware, "firmware_source", "make_ui_fonts.py"), tool)
        shutil.copytree(os.path.join(firmware, "firmware_source", "src"), os.path.join(tool, "src"))
        out = os.path.join(work, "out")
        os.makedirs(out)
        # fontTools stamps a font with the time it was built, unless SOURCE_DATE_EPOCH gives one.
        epoch = str(int(datetime.datetime(*FIXED_DATE, tzinfo=datetime.timezone.utc).timestamp()))
        subprocess.run([sys.executable, os.path.join(tool, "make_ui_fonts.py"), "--unifont", sources, "--card", out],
                       check=True, stdout=subprocess.DEVNULL, env={**os.environ, "SOURCE_DATE_EPOCH": epoch})
        return {name: open(os.path.join(out, name), "rb").read() for name in sorted(os.listdir(out))}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--firmware", required=True, help="a checkout of keith-packard/Diptyx's keithp branch")
    ap.add_argument("--cache", default=os.path.expanduser("~/.cache/diptyx-fonts"))
    ap.add_argument("--out", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "fonts"))
    args = ap.parse_args()
    fetcher = Fetcher(args.cache)
    os.makedirs(args.out, exist_ok=True)
    debs = {}
    index = {"collections": [], "microsoft": None}

    for collection in COLLECTIONS:
        path = os.path.join(args.out, collection["id"] + ".zip")
        pack = Pack(path)
        families = []
        licenses = set()
        for title, source in collection["families"]:
            start = len(pack.fonts)
            if "deb" in source:
                if source["deb"] not in debs:
                    debs[source["deb"]] = deb_files(fetcher.get(*DEBS[source["deb"]])[0])
                files = debs[source["deb"]]
                for name in source["files"]:
                    pack.add(name, files[f"{source['folder']}/{name}"])
                package = DEBS[source["deb"]][0].rsplit("/", 1)[-1].split("_")[0]
                if source["license"] not in licenses:
                    pack.add(source["license"] + ".txt", files[f"/usr/share/doc/{package}/copyright"], font=False)
                    licenses.add(source["license"])
            elif "github" in source:
                base = f"{RAW}/{GITHUB[source['github']]}"
                for name in source["files"]:
                    pack.add(name, fetcher.get(f"{base}/{source['folder']}/{name}")[0])
                pack.add(source["github"] + ".txt", fetcher.get(f"{base}/{source['license']}")[0], font=False)
            elif "unifont" in source:
                for name, data in build_unifont(fetcher, args.firmware).items():
                    pack.add(name, data)
                pack.add("unifont.txt", fetcher.get(*UNIFONT_LICENSE)[0], font=False)
            families.append({"title": title, "files": pack.fonts[start:]})
        pack.close()
        data = open(path, "rb").read()
        index["collections"].append({
            "id": collection["id"], "title": collection["title"], "description": collection["description"],
            "file": os.path.basename(path), "size": len(data), "sha256": hashlib.sha256(data).hexdigest(),
            "families": families,
        })
        print(f"{collection['id']}: {len(pack.fonts)} fonts, {len(data) / 1048576:.1f} MB", file=sys.stderr)

    # Hyphenation: every language of hyph-utf8, as hyphenation.py converts it.
    import importlib.util
    spec = importlib.util.spec_from_file_location("hyphenation", os.path.join(os.path.dirname(os.path.abspath(__file__)), "hyphenation.py"))
    hyphenation = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(hyphenation)
    path = os.path.join(args.out, "hyphenation.zip")
    pack = Pack(path)
    langs = hyphenation.languages()
    for lang in langs:
        hyph, lic = hyphenation.convert(fetcher, lang)
        pack.add_path(f"hyphenation/{lang}.hyph", hyph)
        pack.add_path(f"hyphenation/licenses/{lang}.txt", lic)
    pack.add_path("hyphenation/index.txt", hyphenation.index(langs))
    pack.close()
    data = open(path, "rb").read()
    index["collections"].append({
        "id": "hyphenation", "title": "Hyphenation",
        "description": ("Patterns for breaking words at the ends of lines in 81 languages, from TeX's hyph-utf8; "
                        "US and British English are built in. They go in the card's hyphenation folder."),
        "file": os.path.basename(path), "size": len(data), "sha256": hashlib.sha256(data).hexdigest(),
        "unit": "languages", "families": [{"title": lang, "files": [f"{lang}.hyph"]} for lang in langs],
    })
    print(f"hyphenation: {len(langs)} languages, {len(data) / 1048576:.1f} MB", file=sys.stderr)

    folder = os.path.join(args.out, "microsoft")
    os.makedirs(folder, exist_ok=True)
    installers = []
    for name, sha in MICROSOFT.items():
        data, _ = fetcher.get(f"{COREFONTS}/{name}", sha)
        open(os.path.join(folder, name), "wb").write(data)
        installers.append({"file": name, "size": len(data), "sha256": sha})
    # The EULA, as Microsoft supplied it in the Webdings installer (Licen.TXT, Windows-1252).
    eula = os.path.join(os.path.dirname(os.path.abspath(__file__)), "microsoft-eula.txt")
    shutil.copy(eula, os.path.join(folder, "EULA.txt"))
    index["microsoft"] = {"title": MICROSOFT_TITLE, "description": MICROSOFT_DESCRIPTION,
                          "installers": installers, "eula": "microsoft/EULA.txt"}

    with open(os.path.join(args.out, "index.json"), "w") as f:
        json.dump(index, f, indent=1)
        f.write("\n")


if __name__ == "__main__":
    main()
