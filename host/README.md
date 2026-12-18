# diptyx

`diptyx` works with a [Diptyx](https://www.diptyx.dev/) e-reader from a Linux computer:
it installs firmware, saves and restores the settings, copies books and fonts to and from
the SD card, installs font and hyphenation collections, and captures the screens. It
needs this repository's firmware (the `keithp` branch); upstream's firmware lacks the
commands it uses, except that `diptyx flash` can replace upstream's firmware with this one
once the device is started in its ROM bootloader by hand.

```sh
diptyx status                 # what the Diptyx is doing, and its firmware's version
diptyx flash diptyx_firmware_1.2.0+keithp2_patch.bin
diptyx backup settings.bin    # and diptyx restore settings.bin
diptyx transfer               # open the card as a USB drive; --eject gives it back
diptyx cp book.epub :books/   # over Wi-Fi, as scp does; :PATH is on the card
diptyx ls :books
diptyx install standins       # book fonts, from this computer's font packages where it has them
diptyx capture screen         # writes screen.png
```

`diptyx -h` lists the commands, and each takes `-h`; `man diptyx` describes them all.

## Connecting

Over USB, `diptyx` finds the Diptyx by its USB vendor ID (Espressif's, 303a), or uses
`$DIPTYX_PORT`. To open the port without being root, install `70-diptyx.rules` in
`/usr/lib/udev/rules.d` (the Debian package does), which gives the user logged in at the
seat access to the Diptyx's ports. The Diptyx asks at boot whether to charge or connect when
USB is plugged in; the USB commands need it charging (page left), and say so when it is
still asking.

Over Wi-Fi, choose "Transfer files over Wi-Fi" in the Diptyx's main menu. `diptyx` finds it
as `diptyx.local` (or `$DIPTYX_HOST`, or `--host`), asking mDNS itself when the system cannot
resolve `.local` names. If the Diptyx has a password, give it with `--password` or
`$DIPTYX_PASSWORD`, or type it when asked.

## Installing

`diptyx` is Python 3 and needs pyserial, esptool (4.5 or later), and requests; Pillow too
for `diptyx capture --photo`. Install it with pip (`pip install .` here), or run it from
here as `python3 -m diptyx`.

## Problems and questions

Report them as [issues](https://github.com/keith-packard/Diptyx/issues) in this repository, and send changes as
[pull requests](https://github.com/keith-packard/Diptyx/pulls). The original Diptyx project does not support this tool or
this firmware.

## License

MIT; see `LICENSE`.
