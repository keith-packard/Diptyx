# Diptyx font collections

The font collections that the fonts page (`docs/fonts.html` on the `keithp` branch,
published at keith-packard.github.io/Diptyx/fonts.html) installs on a Diptyx's SD card. The
page fetches them from this branch through raw.githubusercontent.com, so they stay out of
the history of the firmware's branches.

- `fonts/*.zip` and `fonts/index.json` are built by `tools/build-fonts.py --firmware
  CHECKOUT` (a checkout of `keithp`) from pinned, checksummed sources: Debian's packages,
  the fonts' own repositories at fixed commits, GNU Unifont 18.0.02 (built by the firmware's
  `make_ui_fonts.py`). Rebuilding gives the same bytes. Each zip holds `fonts/` and
  `fonts/licenses/`.
- `fonts/microsoft/` holds Microsoft's core fonts for the web as their original installers,
  checked against Debian's msttcorefonts checksums, with Microsoft's EULA (`EULA.txt`, the
  `Licen.TXT` of the Webdings installer, kept as `tools/microsoft-eula.txt`). Their EULA
  allows copying the installers only, unchanged and with the EULA, so the fonts are never
  repackaged: the page shows the EULA, and after the reader accepts it, the page's `cab.js`
  takes the fonts out of the installers' LZX cabinets in the browser and writes them under
  their own names.

A change to the collections is committed here and pushed; the page sees it once
raw.githubusercontent.com's cache expires, within about five minutes.
