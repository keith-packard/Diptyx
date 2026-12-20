# Duodecimo's web pages

This folder is published with GitHub Pages at www.duodecimo.org (`CNAME`; duodecimo.org
redirects there), from the `main` branch: the firmware flasher and the font installer, and the comparisons in `interface/`
and `books/`, which Jekyll renders (`_config.yml`).

## The flasher

`index.html`, `flasher.js`, and `flasher.css` install Duodecimo on a Diptyx over
USB, in Chrome or Edge. `esptool-js-0.7.1/` is Espressif's
[esptool-js](https://github.com/espressif/esptool-js) 0.7.1 (`bundle.js` from its npm
package, with its Apache License 2.0).

The page lists the images in the `main` branch's `firmware_release` folder, through
GitHub's contents API, so each release pushed there appears without changing the page. It
reads the app description in a chosen image to show its version, places a full image at 0x0
and a patch at 0x10000, and refuses anything else. A Diptyx running this fork's firmware is
sent to its ROM bootloader with a 1200 bps line coding change; after the image is written,
the chip is restarted into the app by clearing RTC_CNTL_FORCE_DOWNLOAD_BOOT and setting
RTC_CNTL_SW_SYS_RST.

## The font installer

`fonts.html` and `fonts.js` install font collections on a Diptyx's SD card: they switch a
connected Diptyx to USB drive mode (a 4800 bps line coding change), and write into the
`fonts` folder of the drive the reader opens, through the File System Access API. The
collections, and Microsoft's core fonts as their original installers with their EULA, are
on the `font-collections` branch, with the tool that builds them; the page fetches them
through raw.githubusercontent.com. `cab.js` takes Microsoft's fonts out of the installers'
LZX cabinets in the browser, once the reader has accepted the EULA; it was checked against
libarchive's extraction of all eleven installers.
