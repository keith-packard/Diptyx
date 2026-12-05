# Diptyx firmware flasher

The web page that installs this fork's firmware on a Diptyx over USB, in Chrome or Edge,
published with GitHub Pages from this branch.

- `index.html`, `flasher.js`, and `flasher.css` are the page.
- `esptool-js-0.7.1/` is Espressif's [esptool-js](https://github.com/espressif/esptool-js)
  0.7.1 (`bundle.js` from its npm package, with its Apache License 2.0).

The page lists the images in the `keithp` branch's `firmware_release` folder, through
GitHub's contents API, so each release pushed there appears without changing the page. It
reads the app description in a chosen image to show its version, places a full image at 0x0
and a patch at 0x10000, and refuses anything else. A Diptyx running this fork's firmware is
sent to its ROM bootloader with a 1200 bps line coding change; after the image is written,
the chip is restarted into the app by clearing RTC_CNTL_FORCE_DOWNLOAD_BOOT and setting
RTC_CNTL_SW_SYS_RST.
