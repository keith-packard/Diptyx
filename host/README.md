# duodecimo

`duodecimo` works with a [Diptyx](https://www.diptyx.dev/) e-reader running the Duodecimo
firmware from a Linux computer: it installs firmware, saves and restores the settings,
copies books and fonts to and from the SD card, installs font and hyphenation collections,
and captures the screens. It needs this repository's firmware; upstream's firmware lacks
the commands it uses, except that `duodecimo flash` can replace upstream's firmware with
this one once the device is started in its ROM bootloader by hand.

```sh
duodecimo status                 # what the Diptyx is doing, and its firmware's version
duodecimo flash duodecimo_firmware_1.0_patch.bin
duodecimo backup settings.bin    # and duodecimo restore settings.bin
duodecimo transfer               # open the card as a USB drive; --eject gives it back
duodecimo cp book.epub :books/   # over Wi-Fi, as scp does; :PATH is on the card
duodecimo ls :books
duodecimo install standins       # book fonts, from this computer's font packages where it has them
duodecimo capture screen         # writes screen.png
```

`duodecimo -h` lists the commands, and each takes `-h`; `man duodecimo` describes them all.

## Connecting

Over USB, `duodecimo` finds the Diptyx by its USB vendor ID (Espressif's, 303a), or uses
`$DUODECIMO_PORT`. To open the port without being root, install `70-duodecimo.rules` in
`/usr/lib/udev/rules.d` (the Debian package does), which gives the user logged in at the
seat access to the Diptyx's ports. The Diptyx asks at boot whether to charge or connect when
USB is plugged in; the USB commands need it charging (page left), and say so when it is
still asking.

Over Wi-Fi, choose "Transfer files over Wi-Fi" in the Diptyx's main menu. `duodecimo` finds
it as `diptyx.local` (or `$DUODECIMO_HOST`, or `--host`), asking mDNS itself when the system
cannot resolve `.local` names. If the Diptyx has a password, give it with `--password` or
`$DUODECIMO_PASSWORD`, or type it when asked.

The tool was called `diptyx` before; its `DIPTYX_` variables, `~/.cache/diptyx`, and
`/etc/default/diptyx` are still read when the new ones are absent.

## Installing

`duodecimo` is Python 3 and needs pyserial, esptool (4.5 or later), and requests; Pillow too
for `duodecimo capture --photo`. Install it with pip (`pip install .` here), or run it from
here as `python3 -m duodecimo`.

## Problems and questions

Report them as [issues](https://github.com/keith-packard/duodecimo/issues) in this
repository, and send changes as [pull requests](https://github.com/keith-packard/duodecimo/pulls).
The original Diptyx project, by Martijn den Hoed, does not support this tool or this
firmware.

## License

MIT; see `LICENSE`.
