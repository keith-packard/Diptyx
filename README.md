# Diptyx, with fonts, style sheets, and Wi-Fi

This is the `keithp` branch of a fork of the [Diptyx](https://www.diptyx.dev/) e-reader's
firmware. It adds to upstream's firmware, and releases of it are made from this branch.

[![The opening of Alice's Adventures in Wonderland on the Diptyx: the half-title on the left
page, and on the right Tenniel's White Rabbit heading Chapter I, above the chapter's title
and its first lines, the first word in capitals](docs/alice-photo.png)](docs/alice.png)

*Standard Ebooks' Alice, placed as Macmillan's 1866 edition sets it, in Georgia at 10 points,
captured from the device and set into a photograph from [diptyx.dev](https://www.diptyx.dev/);
select it for [the screens alone](docs/alice.png), pixel for pixel.*

## What it adds

- **Fonts:** books and menus are set with FreeType, in TrueType and OpenType fonts copied to
  the card's `fonts` folder, at any size, with the fonts' own hints. Vera Sans and Vera
  Serif are built in, and Unifont supplies characters a font lacks.
- **Books laid out by their style sheets:** more of CSS (selectors, margins, indents,
  alignment, lists, tables, small capitals, page breaks, and floats, with drop caps, shaped
  edges, and page floats), the books' own embedded fonts, progressive JPEGs, PNGs with
  transparency, and images sized as their style sheets say.
- **The interface:** menus sized from their text across both pages, faster partial updates
  without unexpected flashes, held buttons that repeat, and engravings behind the notices.
- **Hyphenation:** words break at the ends of lines by TeX's patterns, in the book's language:
  English is built in, and 80 more languages install onto the card.
- **Wi-Fi:** transfer books with a web browser, download from online libraries (OPDS 1 and
  2.0: Project Gutenberg and others, Calibre's content server, or any catalog by address),
  and send and fetch books with Calibre's wireless device connection.
- **Bluetooth keyboards and page-turn remotes:** drive the menus, the library, and books from
  a keyboard, type passwords and addresses on it, and turn pages with a remote.
- **Notes:** write notes with a Bluetooth keyboard or the on-screen one, formatted as a word
  processor formats them and kept as books, which other readers and computers open.
- **The card over MTP:** while the Diptyx runs, a computer opens its card as a phone's
  storage (Windows and Linux desktops; macOS needs an MTP client such as OpenMTP). USB power
  charges without asking; drive mode is in the menu.
- **The card over 9P:** on Linux, the `diptyx` package mounts the card as a folder when the
  Diptyx is plugged in, shared through a group if wanted.
- **Fixed memory:** chapters, pictures, fonts, and catalogs are read as they arrive, into
  caches of fixed size, so no book is too large to open.
- **The card's health:** Device settings' "Check card and library" checks the card and
  frees space a cut-short write lost; it runs by itself after a crash.
- **Fixes:** damaged SD cards, large chapters, and many books that failed to open.

The built-in manual (main menu, Device Manual) describes how to use all of it.
[The interface](docs/interface/README.md) and [book pages](docs/books/README.md) show what
it looks like.

| Upstream's 1.2.0 | This firmware |
|:---:|:---:|
| [![Eloquent JavaScript's chapter on values under upstream's 1.2.0: one bitmap font throughout, the picture a blur of dots, and the code examples and exponents run into the text](docs/values-upstream.png)](docs/values-upstream.png) | [![The same chapter under this firmware, laid out by the book's style sheet and fonts](docs/books/keithp/values.png)](docs/books/keithp/values.png) |

*Eloquent JavaScript's chapter on values, under upstream's firmware and this one.*

## Versions and installing

Versions name the upstream release they are based on, then this firmware's release:
`1.2.0+keithp1` is the first release based on upstream's 1.2.0. Releases are tagged
`v1.2.0+keithp1` and so on, and their images are in [firmware_release](firmware_release/),
flashed as upstream's are: the patch image at 0x10000 keeps your settings, and the full image
at 0x0 resets them. The [web flasher](https://keith-packard.github.io/Diptyx/) installs them
from Chrome or Edge, and its [fonts page](https://keith-packard.github.io/Diptyx/fonts.html)
installs collections of free fonts onto the card. The device's main menu shows the version
under "Firmware version".

On Linux, the `diptyx` command in [host](host/) does the same from a terminal, and more:
`diptyx flash` installs a release keeping the settings, `diptyx backup` and `restore` save
and write back the settings, `diptyx cp` copies books and fonts to and from the card over
USB or Wi-Fi, `diptyx mount` mounts the card over 9P (as the package does when the Diptyx
is plugged in), `diptyx install` installs the font collections (from the computer's own
font packages where it has them), and `diptyx capture` saves the screens as an image.

## Branches

- `keithp`: the releases, each tagged (`v1.2.0+keithp1`), and the web pages GitHub Pages
  publishes from its `docs/`; it changes only when a release is made
- `next`, and other branches: work not yet released, rebased as it goes, and folded into
  a readable series on `keithp` at the next release
- `error-recovery`: crash fixes, submitted upstream as
  [PR #34](https://github.com/MartijndenHoed/Diptyx/pull/34); `keithp` merges it
- `font-collections`: the font and hyphenation collections the fonts page installs
- `debian`: packaging of the `diptyx` tool in `host/`, in progress

## Questions, problems, and contributions

Report problems and ask questions about this firmware, the `diptyx` tool, and the simulator
as [issues here](https://github.com/keith-packard/Diptyx/issues), with a copy of the book when one renders wrongly; send
changes as [pull requests here](https://github.com/keith-packard/Diptyx/pulls).

This fork began from [Martijn den Hoed's Diptyx](https://github.com/MartijndenHoed/Diptyx),
the original firmware. That project does not support this fork: please bring questions
about it here, not there.

This fork supports its software only. Problems with the device itself (its battery,
screens, buttons, or case) go to the Diptyx team, at [diptyx.dev](https://www.diptyx.dev/)
or info@diptyx.dev; the device's schematics are to be published in
[upstream's repository](https://github.com/MartijndenHoed/Diptyx/tree/main/schematics).

## Upstream's README

*The original project's README, kept as it was, for reference.*

# Diptyx
Here, technical documentation for the Diptyx E-reader will be provided, including schematics, diagrams and the firmware source. 
For more information on the Diptyx project, see the [Diptyx website](https://www.diptyx.dev/)
For the firmware's interface, see [The Diptyx interface](docs/interface/README.md)
For book pages, see [Books on the Diptyx](docs/books/README.md)
For pre-ordering a Diptyx E-reader, see our [Crowd Supply page](https://www.crowdsupply.com/diptyx/diptyx-e-reader)
