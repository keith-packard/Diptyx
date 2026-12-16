# Diptyx font collections

The font collections that the fonts page (`docs/fonts.html` on the `keithp` branch,
published at keith-packard.github.io/Diptyx/fonts.html) installs on a Diptyx's SD card. The
page fetches them from this branch through raw.githubusercontent.com, so they stay out of
the history of the firmware's branches.

- `fonts/*.zip` and `fonts/index.json` are built by `tools/build-fonts.py --firmware
  CHECKOUT` (a checkout of `keithp`) from pinned, checksummed sources: Debian's packages,
  the fonts' own repositories at fixed commits, GNU Unifont 18.0.02 (built by the firmware's
  `make_ui_fonts.py`). Rebuilding gives the same bytes. Each zip holds `fonts/` and
  `fonts/licenses/`. The stand-ins are hinted for the panels' 1-bit pixels: Google's builds
  (Arimo, Tinos, Cousine, Carlito, Caladea, Atkinson Hyperlegible) and EB Garamond's
  upstream TrueType are hinted by ttfautohint, and P052, for Palatino, is converted from
  URW's CFF to TrueType and hinted by ttfautohint with the tuned control files in
  `tools/hints/`, so building needs ttfautohint 1.8.4.
- Noto comes from the Noto project's current releases, hinted, as its site's repository
  (`notofonts/notofonts.github.io`, at the commit `NOTO_SITE` names) publishes them; its
  `state.json` names the release each family's files come from, which `index.json` records.
  Noto CJK comes from its release archives (Sans 2.004, Serif 2.003, pinned by SHA-256) as
  font collections (`.ttc`), which the firmware reads face by face. `world.zip` holds the
  living scripts, symbols, mathematics, and music; `eastasian.zip` Chinese, Japanese, and
  Korean; `historic.zip` the scripts no longer written. Debian's package of the host tool
  takes the fonts Debian packages from the computer instead (`diptyx install`), and
  downloads only the rest.
- `fonts/microsoft/` holds Microsoft's core fonts for the web as their original installers,
  checked against Debian's msttcorefonts checksums, with Microsoft's EULA (`EULA.txt`, the
  `Licen.TXT` of the Webdings installer, kept as `tools/microsoft-eula.txt`). Their EULA
  allows copying the installers only, unchanged and with the EULA, so the fonts are never
  repackaged: the page shows the EULA, and after the reader accepts it, the page's `cab.js`
  takes the fonts out of the installers' LZX cabinets in the browser and writes them under
  their own names.

- `fonts/hyphenation.zip` holds hyphenation patterns for 81 languages, from TeX's hyph-utf8
  at a pinned commit (`tools/hyph-utf8.json`, each file checked against its git blob hash),
  converted by `tools/hyphenation.py` into one `.hyph` file a language, with an `index.txt`
  mapping language tags to files and each language's license; it installs into the card's
  `hyphenation` folder. The firmware has US and British English built in.

- `fonts/translations.zip` holds the interface's translations, the firmware checkout's
  `firmware_source/locale/TAG.po`, each with only the entries its reviewers have confirmed
  (`msgattrib --translated --no-fuzzy`, which building needs); a language with none is left
  out, as are the drafts awaiting review and the pseudo-locale. It installs into the card's
  `locale` folder.

- `fonts/samples.zip` holds the sample books, for the card's `Samples` folder: our Alice's
  Adventures in Wonderland, made by `tools/samples/alice.py` from our edition kept beside it
  (Standard Ebooks' edition with Tenniel's illustrations, set as Macmillan's 1866 first
  edition sets it), published under our name, with their credit and the CC0 dedication kept.

A change to the collections is committed here and pushed; the page sees it once
raw.githubusercontent.com's cache expires, within about five minutes.
