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

P052, the stand-in for Palatino, is the one font changed here: URW's CFF outlines, whose
PostScript hints set letters unevenly on the panel, are converted to TrueType and hinted by
ttfautohint 1.8.4 with the control files in tools/hints/, which tools/layout-check/tune-hints.py
in the notes repository wrote, setting every stem to one width at each size. The AGPL-3 with
URW's font exception allows it; the fonts say so in their names, and fonts/licenses/ carries
the note. Needs ttfautohint.
"""

import argparse
import datetime
import glob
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
    "urw": (f"{DEBIAN}/fonts-urw-base35/fonts-urw-base35_20200910-9_all.deb",
            "2437749f51c187c2f9382db03aa9c62a0681651e8d0f39f97574815d13f2b3d2"),
    "dejavu-core": (f"{DEBIAN}/fonts-dejavu/fonts-dejavu-core_2.37-9_all.deb",
                    "b86ec13576ccf766f7066e783cf06ebd7af955d22276ccceac41b7ffefdcf8eb"),
    "dejavu-extra": (f"{DEBIAN}/fonts-dejavu/fonts-dejavu-extra_2.37-9_all.deb",
                     "879ec04d78f32c313be77a0de1b5bb32decef853804e417aed088c962bf14460"),
    "charis": (f"{DEBIAN}/fonts-sil-charis/fonts-sil-charis_6.200-1_all.deb",
               "32dfad16433ca969f37b8ed0cda053b8493c50bab3310d973d2d89724902f45e"),
    "vera": ("https://deb.debian.org/debian/pool/main/t/ttf-bitstream-vera/ttf-bitstream-vera_1.10-11_all.deb",
             "83b93d840399322bb190bb2207f529648aaba4e90dc5c6629217584805c48473"),
}

# GitHub sources at fixed commits: (repository/commit, folder, license file).
GOOGLE_FONTS = "google/fonts/1179807583d55291a13604e30b6affd988d08bb4"
GITHUB = {
    # Google's builds, hinted by ttfautohint; their names are reserved, so they are unchanged.
    "arimo": "googlefonts/Arimo/22e482e2ce0ebb2e6f88ba49d029d60f558d5d67",
    "tinos": "googlefonts/Tinos/4106aab86ddefe26d58a69745e04ae9479d22993",
    "cousine": "googlefonts/Cousine/c0fbdb438443968c884a5c13f5f9bee916a7f89b",
    "ebgaramond": "octaviopardo/EBGaramond12/106a4a6d377987459ae5e68673a4570f13b957fb",
    "carlito": GOOGLE_FONTS,
    "caladea": GOOGLE_FONTS,
    "atkinson": GOOGLE_FONTS,
    "oldstandard": GOOGLE_FONTS,
    "gelasio": "SorkinType/Gelasio/7ab20e7e5c42791e603b9ee3201a0b49849cfdb2",
    "librebaskerville": "impallari/Libre-Baskerville/9852edf75ece3af500a5ec61245f94788c3d4633",
    "jost": "indestructible-type/Jost/35f141c970538f1ed0f235789c19156b3ce2a762",
    "literata": "googlefonts/literata/0c2761b727a1b3a7cffd313c37f0f5163dfc7a63",
}


# Noto, as its project publishes the current release of each family's fonts, all in one
# repository (notofonts/notofonts.github.io), whose state.json names each family's release.
NOTO_SITE = "notofonts/notofonts.github.io/0e03236297f1d4827976821753e93efc2bce365a"
# Noto CJK's releases: their collections (.ttc, which the firmware reads face by face), and
# the license at the same tag.
NOTO_CJK = {
    "sans": ("https://github.com/notofonts/noto-cjk/releases/download/Sans2.004/03_NotoSansCJK-OTC.zip",
             "528f4e1b25ff3badb0321b38d015d954c4c0de926c7830ef50e4a1948f6a3eed", "notofonts/noto-cjk/Sans2.004/LICENSE"),
    "serif": ("https://github.com/notofonts/noto-cjk/releases/download/Serif2.003/04_NotoSerifCJKOTC.zip",
              "c76ed8fd491ce98182ec6430238b90a1eabea8857c7db64e9037efa38e198a31", "notofonts/noto-cjk/Serif2.003/Serif/LICENSE"),
}


def deb(name, folder, files, license_name):
    return {"deb": name, "folder": folder, "files": files, "license": license_name}


def github(name, folder, files, license_name="OFL.txt"):
    return {"github": name, "folder": folder, "files": files, "license": license_name}


def tuned(folder, files):
    """URW's P052 from Debian's fonts-urw-base35, converted to TrueType and hinted."""
    return {"tuned": "urw", "folder": folder, "files": files, "license": "urw-base35"}


STYLES = ("Regular", "Bold", "Italic", "BoldItalic")


def noto(*families, styles=("Regular", "Bold")):
    """Noto families from the Noto project's current releases (NOTO_SITE), hinted, in the
    styles each has of those named; most of these scripts have no italics."""
    return {"noto": families, "styles": styles}


def noto_cjk(collection, *files):
    """Noto CJK collections from a release archive, by their names in it."""
    return {"noto_cjk": collection, "files": files}


# The living scripts' Noto families, besides those the world collection lists by name.
LIVING = [
    "NotoSansAdlam", "NotoSansBalinese", "NotoSerifBalinese", "NotoSansBamum", "NotoSansBassaVah",
    "NotoSansBatak", "NotoSansBuginese", "NotoSansBuhid", "NotoSansCanadianAboriginal", "NotoSansChakma",
    "NotoSansCham", "NotoSansCherokee", "NotoSansGunjalaGondi", "NotoSansHanifiRohingya", "NotoSansHanunoo",
    "NotoSansJavanese", "NotoSansKayahLi", "NotoSansLepcha", "NotoSansLimbu", "NotoSansLisu",
    "NotoSansMasaramGondi", "NotoSansMedefaidrin", "NotoSansMeeteiMayek", "NotoSansMendeKikakui", "NotoSansMiao",
    "NotoSansMongolian", "NotoSansNagMundari", "NotoSansNewa", "NotoSansNewTaiLue", "NotoSansNKo",
    "NotoSansOlChiki", "NotoSansOsage", "NotoSansOsmanya", "NotoSansPahawhHmong", "NotoSansPauCinHau",
    "NotoSansSaurashtra", "NotoSansSoraSompeng", "NotoSansSundanese", "NotoSansSunuwar", "NotoSansSylotiNagri",
    "NotoSansSyriac", "NotoSansSyriacEastern", "NotoSansSyriacWestern", "NotoSansTagalog", "NotoSansTagbanwa", "NotoSansTaiLe", "NotoSansTaiTham",
    "NotoSansTaiViet", "NotoSansTangsa", "NotoSansThaana", "NotoSansTifinagh", "NotoSansVai",
    "NotoSansWancho", "NotoSansWarangCiti", "NotoSansYi", "NotoSerifNPHmong", "NotoSerifToto",
]
# Scripts no longer written but read: inscriptions, manuscripts, scholarship.
HISTORIC = [
    "NotoSansAnatolianHieroglyphs", "NotoSansAvestan", "NotoSansBhaiksuki", "NotoSansBrahmi", "NotoSansCarian",
    "NotoSansCaucasianAlbanian", "NotoSansChorasmian", "NotoSansCoptic", "NotoSansCuneiform", "NotoSansCypriot",
    "NotoSansCyproMinoan", "NotoSansDeseret", "NotoSansDuployan", "NotoSansEgyptianHieroglyphs", "NotoSansElbasan",
    "NotoSansElymaic", "NotoSansGlagolitic", "NotoSansGothic", "NotoSansGrantha", "NotoSerifGrantha",
    "NotoSansHatran", "NotoSansImperialAramaic", "NotoSansIndicSiyaqNumbers", "NotoSansInscriptionalPahlavi",
    "NotoSansInscriptionalParthian", "NotoSansKaithi", "NotoSansKawi", "NotoSansKharoshthi", "NotoSansKhojki",
    "NotoSerifKhojki", "NotoSansKhudawadi", "NotoSansLinearA", "NotoSansLinearB", "NotoSansLycian",
    "NotoSansLydian", "NotoSansMahajani", "NotoSansMandaic", "NotoSansManichaean", "NotoSansMarchen",
    "NotoSansMayanNumerals", "NotoSansMeroitic", "NotoSansModi", "NotoSansMro", "NotoSansMultani",
    "NotoSansNabataean", "NotoSansNandinagari", "NotoSansNushu", "NotoSansOgham", "NotoSansOldHungarian",
    "NotoSansOldItalic", "NotoSansOldNorthArabian", "NotoSansOldPermic", "NotoSansOldPersian",
    "NotoSansOldSogdian", "NotoSansOldSouthArabian", "NotoSansOldTurkic", "NotoSansPalmyrene", "NotoSansPhagsPa",
    "NotoSansPhoenician", "NotoSansPsalterPahlavi", "NotoSansRejang", "NotoSansRunic", "NotoSansSamaritan",
    "NotoSansSharada", "NotoSansShavian", "NotoSansSiddham", "NotoSansSignWriting", "NotoSansSogdian",
    "NotoSansSoyombo", "NotoSansTakri", "NotoSansTamilSupplement", "NotoSansTirhuta", "NotoSansUgaritic",
    "NotoSansVithkuqi", "NotoSerifVithkuqi", "NotoSansZanabazarSquare", "NotoSerifAhom", "NotoSerifDivesAkuru",
    "NotoSerifDogra", "NotoSerifKhitanSmallScript", "NotoSerifMakasar", "NotoSerifOldUyghur",
    "NotoSerifOttomanSiyaq", "NotoSerifTangut", "NotoSerifTodhri", "NotoSerifYezidi", "NotoTraditionalNushu",
    "NotoZnamennyMusicalNotation",
]



URW = "/usr/share/fonts/opentype/urw-base35"
COLLECTIONS = [
    {
        "id": "standins",
        "title": "Book fonts",
        # What the families are, for those whose fonts do not say (their OS/2 family class and
        # PANOSE left empty): the firmware reads fonts/ID.classes for its font picker's groups.
        "classes": {"C059": "serif", "P052": "serif", "URW Bookman": "serif", "Gelasio": "serif",
                    "EB Garamond": "serif", "Libre Baskerville": "serif", "Charis SIL": "serif",
                    "URW Gothic": "sans-serif", "Carlito": "sans-serif", "Jost*": "sans-serif",
                    "Z003": "cursive"},
        "description": "Free fonts for the ones books ask for most: Times, Arial, Helvetica, "
                       "Courier, Georgia, Palatino, Calibri, Cambria, Century Schoolbook, Bookman, "
                       "Garamond, Baskerville, Futura, and Verdana, with the same widths where they "
                       "exist, hinted for the panel.",
        "families": [
            ("Tinos (for Times New Roman and Times)",
             github("tinos", "fonts/ttf", [f"Tinos-{s}.ttf" for s in STYLES])),
            ("Arimo (for Arial and Helvetica)",
             github("arimo", "fonts/ttf", [f"Arimo-{s}.ttf" for s in STYLES])),
            ("Cousine (for Courier New and Courier)",
             github("cousine", "fonts/ttf", [f"Cousine-{s}.ttf" for s in STYLES])),
            ("P052 (for Palatino), hinted for the Diptyx",
             tuned(URW, [f"P052-{s}" for s in ("Roman", "Bold", "Italic", "BoldItalic")])),
            ("URW base 35 (for Century Schoolbook, Bookman, Avant Garde, and Zapf Chancery)",
             deb("urw", URW,
                 [f"C059-{s}.otf" for s in ("Roman", "Bold", "Italic", "BdIta")]
                 + [f"URWBookman-{s}.otf" for s in ("Light", "Demi", "LightItalic", "DemiItalic")]
                 + [f"URWGothic-{s}.otf" for s in ("Book", "Demi", "BookOblique", "DemiOblique")]
                 + ["Z003-MediumItalic.otf"], "urw-base35")),
            ("Carlito (for Calibri)",
             github("carlito", "ofl/carlito", [f"Carlito-{s}.ttf" for s in STYLES], "ofl/carlito/OFL.txt")),
            ("Caladea (for Cambria)",
             github("caladea", "ofl/caladea", [f"Caladea-{s}.ttf" for s in STYLES], "ofl/caladea/OFL.txt")),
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
             github("ebgaramond", "fonts/ttf", [f"EBGaramond-{s}.ttf" for s in STYLES])),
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
        "classes": {"Literata": "serif", "Atkinson Hyperlegible": "sans-serif", "Old Standard TT": "serif"},
        "description": "Literata, designed for reading on screens, Atkinson Hyperlegible, "
                       "designed for readers with low vision, Old Standard TT, after the "
                       "Modern faces of nineteenth-century books (the sample Alice asks for it), "
                       "and Bitstream Vera Serif, which the firmware also builds in, for older firmware.",
        "families": [
            ("Literata",
             github("literata", "fonts/ttf",
                    [f"Literata-{s}.ttf" for s in ("Regular", "Bold", "Italic", "BoldItalic")])),
            ("Atkinson Hyperlegible",
             github("atkinson", "ofl/atkinsonhyperlegible", [f"AtkinsonHyperlegible-{s}.ttf" for s in STYLES],
                    "ofl/atkinsonhyperlegible/OFL.txt")),
            ("Old Standard TT",
             github("oldstandard", "ofl/oldstandardtt", [f"OldStandard-{s}.ttf" for s in ("Regular", "Bold", "Italic")],
                    "ofl/oldstandardtt/OFL.txt")),
            ("Bitstream Vera Serif",
             deb("vera", "/usr/share/fonts/truetype/ttf-bitstream-vera",
                 ["VeraSe.ttf", "VeraSeBd.ttf"], "bitstream-vera")),
        ],
    },
    {
        "id": "world",
        "title": "Writing systems",
        # Noto's families set only their own scripts, so the firmware uses them for text its
        # fonts lack rather than listing them in its font picker.
        "classes": {"Noto Serif*": "serif", "Noto Naskh Arabic": "serif", "Noto Nastaliq Urdu": "serif",
                    "Noto Rashi Hebrew": "serif", "Noto Kufi Arabic": "sans-serif",
                    "Noto Sans*": "sans-serif", "Noto Music": "symbol"},
        "description": "Noto fonts for the world's living writing systems, from the Noto project's "
                       "current releases: Arabic, Persian, Urdu (in Nastaliq, as it is printed), Hebrew, "
                       "the scripts of India and Sri Lanka, Southeast Asia, Tibet and Mongolia, Africa, "
                       "and the Americas, with symbols, mathematics, and music; used for text the book's "
                       "font lacks. Chinese, Japanese, and Korean are their own collection.",
        "families": [
            ("Noto Serif and Noto Sans (Latin, Greek, Cyrillic, in full)",
             noto("NotoSerif", "NotoSans", styles=("Regular", "Bold", "Italic", "BoldItalic"))),
            ("Noto Naskh Arabic and Noto Sans Arabic (Arabic, Persian)", noto("NotoNaskhArabic", "NotoSansArabic")),
            # The Kufi and Rashi styles set only text that asks for them by name.
            ("Noto Kufi Arabic", noto("NotoKufiArabic")),
            # CSS Fonts 4: "It is important not to fall back to a naskh style for languages
            # such as Urdu and Kashmiri." The firmware uses it for text in those languages.
            ("Noto Nastaliq Urdu (Urdu, Kashmiri)", noto("NotoNastaliqUrdu")),
            ("Noto Serif Hebrew and Noto Sans Hebrew", noto("NotoSerifHebrew", "NotoSansHebrew")),
            ("Noto Rashi Hebrew", noto("NotoRashiHebrew")),
            ("Noto Serif and Sans Devanagari (Hindi, Marathi, Nepali, Sanskrit)", noto("NotoSerifDevanagari", "NotoSansDevanagari")),
            ("Noto Serif and Sans Bengali (Bengali, Assamese)", noto("NotoSerifBengali", "NotoSansBengali")),
            ("Noto Serif and Sans Gurmukhi (Punjabi)", noto("NotoSerifGurmukhi", "NotoSansGurmukhi")),
            ("Noto Serif and Sans Gujarati", noto("NotoSerifGujarati", "NotoSansGujarati")),
            ("Noto Serif and Sans Oriya (Odia)", noto("NotoSerifOriya", "NotoSansOriya")),
            ("Noto Serif and Sans Tamil", noto("NotoSerifTamil", "NotoSansTamil")),
            ("Noto Serif and Sans Telugu", noto("NotoSerifTelugu", "NotoSansTelugu")),
            ("Noto Serif and Sans Kannada", noto("NotoSerifKannada", "NotoSansKannada")),
            ("Noto Serif and Sans Malayalam", noto("NotoSerifMalayalam", "NotoSansMalayalam")),
            ("Noto Serif and Sans Sinhala", noto("NotoSerifSinhala", "NotoSansSinhala")),
            ("Noto Serif and Sans Thai, and the looped Sans", noto("NotoSerifThai", "NotoSansThai", "NotoSansThaiLooped")),
            ("Noto Serif and Sans Lao, and the looped Sans", noto("NotoSerifLao", "NotoSansLao", "NotoSansLaoLooped")),
            ("Noto Serif and Sans Khmer", noto("NotoSerifKhmer", "NotoSansKhmer")),
            ("Noto Serif and Sans Myanmar (Burmese)", noto("NotoSerifMyanmar", "NotoSansMyanmar")),
            ("Noto Serif Tibetan", noto("NotoSerifTibetan")),
            ("Noto Serif and Sans Ethiopic (Amharic, Tigrinya)", noto("NotoSerifEthiopic", "NotoSansEthiopic")),
            ("Noto Serif and Sans Georgian", noto("NotoSerifGeorgian", "NotoSansGeorgian")),
            ("Noto Serif and Sans Armenian", noto("NotoSerifArmenian", "NotoSansArmenian")),
            ("Noto for the other living scripts (Syriac, Thaana, N'Ko, Tifinagh, Cherokee, "
             "Canadian syllabics, Mongolian, Javanese, Yi, and more)", noto(*LIVING)),
            ("Noto Sans Symbols, Symbols 2, and Math; Noto Music",
             noto("NotoSansSymbols", "NotoSansSymbols2", "NotoSansMath", "NotoMusic")),
        ],
    },
    {
        "id": "eastasian",
        "title": "Chinese, Japanese, and Korean",
        "description": "Noto Serif CJK and Noto Sans CJK, regular and bold: Japanese, Korean, and "
                       "Simplified, Traditional, and Hong Kong Chinese in each, as font collections, "
                       "with Noto Serif Hentaigana for Japanese's historic kana.",
        "classes": {"Noto Serif CJK*": "serif", "Noto Sans CJK*": "sans-serif", "Noto Sans Mono CJK*": "monospace",
                    "Noto Serif Hentaigana": "serif"},
        "families": [
            ("Noto Serif CJK", noto_cjk("serif", "OTC/NotoSerifCJK-Regular.ttc", "OTC/NotoSerifCJK-Bold.ttc")),
            ("Noto Sans CJK", noto_cjk("sans", "NotoSansCJK-Regular.ttc", "NotoSansCJK-Bold.ttc")),
            ("Noto Serif Hentaigana", noto("NotoSerifHentaigana")),
        ],
    },
    {
        "id": "historic",
        "title": "Historic scripts",
        "description": "Noto fonts for scripts no longer written but read: hieroglyphs, cuneiform, "
                       "the alphabets of antiquity, and the historic scripts of India and Central Asia.",
        "classes": {"Noto Serif*": "serif", "Noto Sans*": "sans-serif", "Noto Traditional Nushu": "sans-serif",
                    "Noto Znamenny Musical Notation": "symbol"},
        "families": [("Noto for historic scripts", noto(*HISTORIC))],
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


HINTS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "hints")
HINTED_NOTE = ("P052-Roman.ttf, P052-Bold.ttf, P052-Italic.ttf, and P052-BoldItalic.ttf are\n"
               "modified versions of URW's P052 from Debian's fonts-urw-base35 (20200910): their\n"
               "CFF outlines are converted to TrueType quadratic outlines by fontTools, and hinted\n"
               "by ttfautohint 1.8.4 with the control files in the font-collections branch's\n"
               "tools/hints/, for the Diptyx e-reader's 1-bit panels, by tools/build-fonts.py in\n"
               "https://github.com/keith-packard/Diptyx/tree/font-collections. They remain under\n"
               "URW's license, in urw-base35.txt beside this file.\n")


def hint_p052(otf, control):
    """P052's CFF font as TrueType, hinted by ttfautohint with the tuned control file."""
    from fontTools.ttLib import TTFont, newTable
    from fontTools.pens.cu2quPen import Cu2QuPen
    from fontTools.pens.ttGlyphPen import TTGlyphPen
    font = TTFont(io.BytesIO(otf), recalcTimestamp=False)
    glyphs = font.getGlyphSet()
    order = font.getGlyphOrder()
    outlines = {}
    for name in order:
        pen = TTGlyphPen(None)
        glyphs[name].draw(Cu2QuPen(pen, 1.0, reverse_direction=True))
        outlines[name] = pen.glyph()
    del font["CFF "]
    glyf = newTable("glyf")
    glyf.glyphOrder = order
    glyf.glyphs = outlines
    font["glyf"] = glyf
    font["loca"] = newTable("loca")
    maxp = newTable("maxp")
    maxp.tableVersion = 0x00010000
    for field in ("maxZones", "maxTwilightPoints", "maxStorage", "maxFunctionDefs", "maxInstructionDefs",
                  "maxStackElements", "maxSizeOfInstructions", "maxComponentElements"):
        setattr(maxp, field, 0)
    maxp.maxZones = 1
    font["maxp"] = maxp
    font["head"].indexToLocFormat = 0
    font["head"].glyphDataFormat = 0
    font["post"].formatType = 2.0
    font["post"].extraNames = []
    font["post"].mapping = {}
    font["post"].glyphOrder = order
    font.sfntVersion = "\0\1\0\0"
    names = font["name"]
    for record in names.names:
        if record.nameID == 5:
            record.string = record.toUnicode() + "; TrueType, hinted for the Diptyx"
    with tempfile.TemporaryDirectory() as work:
        unhinted, hinted = os.path.join(work, "in.ttf"), os.path.join(work, "out.ttf")
        font.save(unhinted)
        subprocess.run(["ttfautohint", "--stem-width-mode=sss", "--no-info", "-m", control, unhinted, hinted],
                       check=True)
        # ttfautohint stamps the font with the time it ran; the collection's fixed date replaces it.
        font = TTFont(hinted, recalcTimestamp=False)
        epoch = datetime.datetime(1904, 1, 1, tzinfo=datetime.timezone.utc)
        font["head"].modified = int((datetime.datetime(*FIXED_DATE, tzinfo=datetime.timezone.utc) - epoch).total_seconds())
        out = io.BytesIO()
        font.save(out)
        return out.getvalue()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--firmware", required=True, help="a checkout of keith-packard/Diptyx's keithp branch")
    ap.add_argument("--cache", default=os.path.expanduser("~/.cache/diptyx-fonts"))
    ap.add_argument("--out", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "fonts"))
    args = ap.parse_args()
    fetcher = Fetcher(args.cache)
    os.makedirs(args.out, exist_ok=True)
    debs = {}
    # Each Noto family's files and release, from the site's state.json: by its folder name.
    noto_state = json.loads(fetcher.get(f"{RAW}/{NOTO_SITE}/state.json")[0])
    noto_families = {}
    for repo in noto_state.values():
        for name, family in repo.get("families", {}).items():
            folders = {f.split("/")[1] for f in family.get("files", [])}
            for folder in folders:
                noto_families[folder] = {"name": name, "files": set(family["files"]),
                                         "release": family.get("latest_release", {})}
    noto_zips = {}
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
            elif "tuned" in source:
                if source["tuned"] not in debs:
                    debs[source["tuned"]] = deb_files(fetcher.get(*DEBS[source["tuned"]])[0])
                files = debs[source["tuned"]]
                for name in source["files"]:
                    control = os.path.join(HINTS, name + ".ctl")
                    pack.add(name + ".ttf", hint_p052(files[f"{source['folder']}/{name}.otf"], control))
                pack.add("p052-hinted.txt", HINTED_NOTE.encode(), font=False)
            elif "noto" in source:
                versions = {}
                for folder in source["noto"]:
                    if folder not in noto_families:
                        raise SystemExit(f"{folder}: not in {NOTO_SITE}")
                    known = noto_families[folder]
                    added = 0
                    for style in source["styles"]:
                        font = f"fonts/{folder}/hinted/ttf/{folder}-{style}.ttf"
                        if font in known["files"]:
                            pack.add(f"{folder}-{style}.ttf", fetcher.get(f"{RAW}/{NOTO_SITE}/{font}")[0])
                            added += 1
                    if not added:
                        raise SystemExit(f"{folder}: none of {', '.join(source['styles'])} hinted in {NOTO_SITE}")
                    release = known["release"]
                    versions[known["name"]] = {"version": release.get("version", ""), "release": release.get("url", "")}
                if "noto" not in licenses:
                    pack.add("noto.txt", fetcher.get(f"{RAW}/{NOTO_SITE}/fonts/LICENSE")[0], font=False)
                    licenses.add("noto")
            elif "noto_cjk" in source:
                url, sha, license_path = NOTO_CJK[source["noto_cjk"]]
                if source["noto_cjk"] not in noto_zips:
                    noto_zips[source["noto_cjk"]] = zipfile.ZipFile(io.BytesIO(fetcher.get(url, sha)[0]))
                for name in source["files"]:
                    pack.add(name.rsplit("/", 1)[-1], noto_zips[source["noto_cjk"]].read(name))
                license_name = "noto-cjk-" + source["noto_cjk"]
                if license_name not in licenses:
                    pack.add(license_name + ".txt", fetcher.get(f"{RAW}/{license_path}")[0], font=False)
                    licenses.add(license_name)
                versions = {"Noto " + source["noto_cjk"].title() + " CJK": {"version": url.split("/")[-2], "release": url}}
            elif "unifont" in source:
                for name, data in build_unifont(fetcher, args.firmware).items():
                    pack.add(name, data)
                pack.add("unifont.txt", fetcher.get(*UNIFONT_LICENSE)[0], font=False)
            entry = {"title": title, "files": pack.fonts[start:]}
            if ("noto" in source or "noto_cjk" in source) and versions:
                entry["releases"] = versions
            families.append(entry)
        classes = None
        if "classes" in collection:
            lines = ["# The families' kinds, for those whose fonts do not say: a family name, a tab, and",
                     "# serif, sans-serif, monospace, cursive, fantasy, or symbol."]
            lines += [f"{family}\t{kind}" for family, kind in sorted(collection["classes"].items())]
            classes = "\n".join(lines) + "\n"
            pack.add_path(f"fonts/{collection['id']}.classes", classes.encode())
        pack.close()
        data = open(path, "rb").read()
        index["collections"].append({
            "id": collection["id"], "title": collection["title"], "description": collection["description"],
            "file": os.path.basename(path), "size": len(data), "sha256": hashlib.sha256(data).hexdigest(),
            # The class list too, so an installer taking the fonts from elsewhere (diptyx
            # install, from this computer's packages) writes it without the zip.
            **({"classes": {"file": collection["id"] + ".classes", "text": classes}} if "classes" in collection else {}),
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

    # Translations of the interface: the firmware's locale/TAG.po, each with only its reviewed
    # entries (msgattrib --translated --no-fuzzy), so a draft awaiting review is not shipped;
    # a language with none is left out, and the pseudo-locales (en-XA, ar-XB) always are.
    import subprocess
    locale = os.path.join(args.firmware, "firmware_source", "locale")
    path = os.path.join(args.out, "translations.zip")
    pack = Pack(path)
    shipped = []
    for po in sorted(glob.glob(os.path.join(locale, "*.po"))):
        tag = os.path.basename(po)[:-3]
        if tag.lower() in ("en-xa", "ar-xb"):
            continue
        reviewed = subprocess.run(["msgattrib", "--translated", "--no-fuzzy", "--no-wrap", "--sort-output", po],
                                  check=True, capture_output=True).stdout
        if b'\nmsgid "' not in reviewed.replace(b'msgid ""', b''):
            continue
        pack.add_path(f"locale/{tag}.po", reviewed)
        shipped.append(tag)
    pack.close()
    data = open(path, "rb").read()
    index["collections"].append({
        "id": "translations", "title": "Translations",
        "description": ("The interface in other languages, chosen in Device settings, Language; each "
                        "with the entries its reviewers have confirmed. They go in the card's locale folder."),
        "file": os.path.basename(path), "size": len(data), "sha256": hashlib.sha256(data).hexdigest(),
        "unit": "languages", "families": [{"title": tag, "files": [f"{tag}.po"]} for tag in shipped],
    })
    print(f"translations: {len(shipped)} languages, {len(data) / 1048576:.2f} MB", file=sys.stderr)

    # Sample books, for the card's Samples folder: our Alice (tools/samples/alice.py makes it
    # from our edition, kept beside it). Stored, as an EPUB is compressed already.
    samples = os.path.join(os.path.dirname(os.path.abspath(__file__)), "samples")
    path = os.path.join(args.out, "samples.zip")
    pack = Pack(path)
    with tempfile.TemporaryDirectory() as work:
        alice = os.path.join(work, "alice.epub")
        subprocess.run([sys.executable, os.path.join(samples, "alice.py"),
                        os.path.join(samples, "alice-first-edition-layout.epub"), alice], check=True)
        name = "Alice's Adventures in Wonderland - Lewis Carroll.epub"
        info = zipfile.ZipInfo(f"Samples/{name}", FIXED_DATE)
        info.compress_type = zipfile.ZIP_STORED
        info.external_attr = 0o644 << 16
        pack.zip.writestr(info, open(alice, "rb").read())
    pack.close()
    data = open(path, "rb").read()
    index["collections"].append({
        "id": "samples", "title": "Sample books",
        "description": ("Alice's Adventures in Wonderland, with Tenniel's illustrations, its pictures "
                        "placed and pages set as Macmillan's first edition of 1866 sets them; adapted "
                        "from Standard Ebooks' edition, and like it dedicated to the public domain. "
                        "It goes in the card's Samples folder, and asks for Old Standard TT (reading)."),
        "file": os.path.basename(path), "size": len(data), "sha256": hashlib.sha256(data).hexdigest(),
        "unit": "books", "families": [{"title": "Alice's Adventures in Wonderland", "files": [name]}],
    })
    print(f"samples: 1 book, {len(data) / 1048576:.1f} MB", file=sys.stderr)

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
