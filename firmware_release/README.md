Here are Duodecimo's releases for the Diptyx: from 2.0.0 named `duodecimo_firmware_VERSION`,
and before the rename, from 1.2.0+keithp1 to 1.2.0+keithp6, `diptyx_firmware_VERSION`.
Upstream's own releases are in
[MartijndenHoed/Diptyx](https://github.com/MartijndenHoed/Diptyx/tree/main/firmware_release).

## Releases

### 1.2.0+keithp6

- `diptyx_firmware_1.2.0+keithp6.bin`: the full image, flashed at 0x0
- `diptyx_firmware_1.2.0+keithp6_patch.bin`: the app alone, flashed at 0x10000

A release of the world's scripts, page layout, and a library of any size:

- Scripts: Arabic, Persian, Urdu, Hebrew, the Indic scripts, Thai, and the others that need
  shaping are set with HarfBuzz, joined and ordered as they are written; right-to-left and
  mixed text follows the Unicode bidirectional algorithm and the book's `dir` and
  `direction`; Thai, Lao, Khmer, and Burmese break between words. Each character is set in
  a font that has it, chosen by the text's language and script from the card's fonts
  before Unifont, and font collections (`.ttc`) are read. Install the fonts page's
  collections again for the Noto fonts that cover them.
- The interface in other languages: translations are read from the card (gettext `.po`
  files); drafts in German, Spanish, French, and Japanese await review, and a right-to-left
  interface mirrors the menus.
- Page layout: pictures float to a page's head or foot as books ask (CSS Page Floats),
  float beside text in circles, ellipses, and insets, and sit in their lines; a picture that
  does not fit moves to the next page whole. Chapters begin on the next page, either side,
  unless the book asks for a side (Book settings' "Chapters begin" keeps the old way).
  Letter spacing and inline blocks are read.
- A large library is shown as letter ranges ("A–C", "Sa–Sm") filling a spread, each with its
  first and last entries, by title, author, or folder.
- Memory: a long session of books in many scripts no longer leaves the memory in pieces,
  which made a few books fall short of memory with plenty free.
- Bluetooth: page-turn remotes made for phones, which act as a finger on a touch screen,
  turn pages with their arrows and press Center with their main button.
- The screens clear as soon as the Diptyx starts, before the card is read, to show that it
  is starting.
- A text or comic book no longer keeps the Diptyx busy as long as it is open, which kept it
  from sleeping between presses.
- If the Diptyx stops responding, hold both page buttons for about ten seconds: it restarts,
  keeping your books and settings (see Troubleshooting in the manual).

Coming from 1.2.0+keithp5, the patch keeps your settings. Each book is paginated again in
the background when first opened, as the layout has changed.

### 1.2.0+keithp5

- `diptyx_firmware_1.2.0+keithp5.bin`: the full image, flashed at 0x0
- `diptyx_firmware_1.2.0+keithp5_patch.bin`: the app alone, flashed at 0x10000

A release of stability: every book, picture, and catalog is read within fixed memory, so
no book is too large to open, and running out of memory is survived rather than a crash.

- Memory: chapters, pictures, fonts, catalogs, and Calibre's messages are read as they
  arrive, never whole; each cache keeps to a fixed budget, freeing its least recently
  used entries, and gives way when another task needs the memory. Should memory still run
  out, the chapter ends there, or the picture is left out, and the Diptyx says so.
- Pictures: JPEGs and PNGs are decoded and resized a row at a time, progressive JPEGs
  included, at the size they are shown.
- The card over MTP: while the Diptyx runs, Windows and Linux desktops open its card as a
  phone's storage (macOS needs an MTP client such as OpenMTP). On USB power it charges
  without asking; drive mode is in the menu.
- The card over 9P: on Linux, the `diptyx` package mounts the card at `/media/USER/Diptyx`
  when the Diptyx is plugged in, with vfat's `umask`, `dmask`, and `fmask` options to share
  it through a group.
- The card's health: Device settings' "Check card and library" checks the card's FAT and
  frees space lost to a cut-short write; it runs by itself after a crash.
- The manual opens in the book reader, with its settings and bookmarks.
- Bluetooth: a media remote's track keys turn pages and its volume keys move; bonded
  devices are reconnected after a restart.
- Wi-Fi: a password that was refused is offered again to correct, rather than typed anew.
  A mistyped catalog address says so, rather than that memory ran out.
- Fonts: a family of several weights is set in its regular weight; synthesized italics
  keep the space before them; a large font, such as Noto Sans CJK, takes the room it needs
  from the caches, and after a file transfer the library no longer holds every book's
  page counts, which left too little for it.
- A press made as the panels power down is no longer lost.

Coming from 1.2.0+keithp4, the patch keeps your settings, and the library and books are
kept as they were. On Linux, install this release's host tools for the 9P mount: 9P has moved to the USB
interface MTP uses, which the older tools do not find.

### 1.2.0+keithp4

- `diptyx_firmware_1.2.0+keithp4.bin`: the full image, flashed at 0x0
- `diptyx_firmware_1.2.0+keithp4_patch.bin`: the app alone, flashed at 0x10000

A release of gray pages, speed, and the card on your computer:

- Gray: pages are drawn in four levels of gray. Text is antialiased, and pictures and
  engravings are dithered to gray. Turns update only the pixels that change, refreshing
  fully when a large picture leaves the page.
- Keeping up: presses and keys taken while the panels update are all applied before the
  next screen is drawn, so the screen shows where they end, not each step on the way. Menu
  moves, the keyboard in text boxes such as the Wi-Fi password, and typing in notes show in
  black and white at once, settling to gray a moment after the last; the menus refresh fully when you go in or out once a page's worth has
  changed.
- Books open quickly: their pages are counted in the background, a chapter at a time,
  page numbers resting on estimates shown in italics until then; each page is drawn from
  where it starts, so turns late in a long chapter are as quick as early ones. The library
  loads in about a third of the time, and a firmware update keeps the library and font
  indexes.
- The card over the cable: with the Diptyx plugged in, a Linux computer mounts its card as
  a folder while you keep reading (the `diptyx` package mounts it for the user at the
  seat), and `diptyx cp`, `ls`, and `rm` work over USB. Fonts copied there appear once the
  copy ends. The Diptyx takes its clock and time zone from the computer.
- Power: tap the power button for standby, hold it to power off; standby keeps the page in
  memory and resumes at once. The chip sleeps between presses, even with a Bluetooth
  keyboard connected, so Bluetooth now stays on until you choose otherwise. Standby's
  screen shows a Resume key over the power button, and Standby timeout offers Never.
- Reading: the in-book bar shows all its actions, in icons and words; the contents list
  reads downward; a double press of a page button goes to the next chapter, or back, by
  the table of contents, and the page buttons and joystick each have their own double
  press time. Pages begin on the side a book asks for (recto or verso).
- Layout: Chinese and Japanese text breaks between characters, with kinsoku; tables are
  set by their widths and each cell's alignment; headings stay with what follows, and
  figures with their captions; CSS's `:first-child`, `:last-child`, and `:only-child`
  match.
- Fonts: Book settings' font picker lists each family by kind, its name in its own face;
  URW's code-named families show as Palladio, Schoolbook, and Chancery. Notes' Font menu
  uses the same groups.
- Notes: typing keeps up, notes can be deleted from the notes list (Right), and each note
  names the device as its author.
- Book settings' "Use my font for" and "Page display" are the former "User specified font
  used for" and "Reading progress percentage/pages".
- For the host tools: numbered presses, settings set by name, background work reported,
  core dumps read with `diptyx dev core`, the battery's readings in `status`, the console
  found on macOS and Windows, and a device test suite.

Coming from 1.2.0+keithp3, the patch keeps your settings. Each book is paginated again in
the background when first opened, as the layout has changed. On Linux, the card is
mounted on plug-in once the host tools from this release are installed (the `diptyx`
package, or `host/` by hand: its udev rules, `mount.diptyx`, and `diptyx-mount.service`).

### 1.2.0+keithp3

- `diptyx_firmware_1.2.0+keithp3.bin`: the full image, flashed at 0x0
- `diptyx_firmware_1.2.0+keithp3_patch.bin`: the app alone, flashed at 0x10000

A release of layout fixes, for books with pictures and those that ask for more of CSS:

- Pictures: PNG drawings with transparency, such as Standard Ebooks' illustrations, are
  drawn rather than coming out black, and every picture is resized smoothly (a Lanczos
  filter, in linear light), keeping fine lines and hatching. Pictures stay above the page
  number, a picture that nearly fits the rest of a page shrinks to fit there, only the
  cover fills the screen, and centered pictures are centered.
- Floats: drop caps, and pictures a book floats beside its text, are set with the text
  running beside them, including drop caps made with `::first-letter`. Books can shape the
  text's edge around a picture (`shape-outside`) and float a picture to the top of a left
  or right page (`float-reference: page`, from CSS Page Floats).
- A chapter's heading is set as far down its first page as the book asks.
- Bitstream Vera Serif is built in, with DejaVu Serif's italics, and serif text a book asks
  for in a font the card lacks is set in it. The fonts page also offers it.
- The page number is set in the font of the book's text, a little smaller.
- Fonts a book asks for are replaced by stand-ins hinted for the panel: Arimo, Tinos, and
  Cousine for Arial and Helvetica, Times, and Courier, which set letters more evenly than
  Liberation's and URW's fonts, and Carlito and Caladea for Calibri and Cambria. The fonts
  page's book fonts carry them, with Palatino's stand-in, P052, hinted for the Diptyx, and
  EB Garamond and Atkinson Hyperlegible as hinted TrueType; install them again from the
  fonts page, the Wi-Fi web page's Fonts tab, or `diptyx install standins reading`.
- The hyphenation patterns' license and index files are no longer listed in the library as
  books (af.txt, as.txt, and so on, since 1.2.0+keithp2).
- Books whose file names hold letters outside plain ASCII are listed by their real names:
  a name with a character such as a curly apostrophe was left out of the library, and
  accented letters showed garbled.
- For the host tools: the USB console takes lines of any length (a long `open` path had
  stopped it taking input), and answers at once while the device asks whether to charge
  or connect.

Coming from 1.2.0+keithp2, the patch keeps your settings. Each book is paginated again when
first opened, as the layout has changed.

### 1.2.0+keithp2

- `diptyx_firmware_1.2.0+keithp2.bin`: the full image, flashed at 0x0
- `diptyx_firmware_1.2.0+keithp2_patch.bin`: the app alone, flashed at 0x10000

New in this release:

- Hyphenation: words are broken at the ends of lines by TeX's patterns for the book's
  language, so justified lines are spaced more evenly. US and British English are built in;
  80 more languages install onto the card from the fonts page or the Wi-Fi web page. Book
  settings' Hyphenation turns it off, or follows the book's style sheet.
- Bluetooth keyboards and page-turn remotes (Settings, Bluetooth): a keyboard drives the
  whole interface, with the arrows as the buttons, Enter as Center, and Escape to go back,
  and types into text boxes such as Wi-Fi passwords.
- Notes (main menu): write and format notes, with a Bluetooth keyboard or the on-screen
  keyboard. Each note is an EPUB in the card's `notes` folder, so it is also in the library.
- Books are set more as their style sheets ask: lines by their CSS line heights, and
  paragraphs spaced by their CSS margins. Book settings' Line height (which replaces Line
  spacing) scales the book's line heights, and Line height, Paragraph spacing, and Paragraph
  indent start at "As book"; a chosen spacing or indent still replaces the book's.
- Center opens books, as it opens everything else; the Right page button marks a favorite.
- Every press of a button counts, even while the device is still drawing the last one, and
  a double press of up or down (a page in menus) is two presses within 350 ms.
- With a keyboard, held arrows repeat in menus, Page Up and Page Down jump a page, and
  Escape (or the key it shares, on small keyboards) goes back.
- Books received from Calibre over Wi-Fi go where Calibre's save template puts them, as
  they do over USB, rather than into a `calibre` folder.
- Fonts dropped on the Wi-Fi web page, or installed from its Fonts tab, are found at once,
  without restarting; transfers show their progress on the device.
- Books are indexed faster, and a book reopened at power on is paginated again when a new
  firmware changes the layout.
- The `diptyx` command-line tool, in the repository's `host` folder, installs releases and
  fonts, backs up and restores settings, and copies files over USB or Wi-Fi.

Coming from 1.2.0+keithp1, the patch keeps your settings, except that a line spacing
becomes the nearest line height, and a line or paragraph spacing of "None", the old
default, becomes "As book". Each book is paginated again when first opened, as the layout
has changed.

### 1.2.0+keithp1

The first release, based on upstream's 1.2.0:

- `diptyx_firmware_1.2.0+keithp1.bin`: the full image, flashed at 0x0
- `diptyx_firmware_1.2.0+keithp1_patch.bin`: the app alone, flashed at 0x10000

It adds FreeType fonts (TrueType and OpenType, from the card's `fonts` folder), books laid
out by their style sheets and set in their own fonts, a new interface across both pages,
and Wi-Fi: transfer with a web browser, network libraries (OPDS), and Calibre's wireless
device connection. The built-in manual, from the main menu's Device Manual, describes them.

Coming from upstream's firmware:

- Every book is paginated again when first opened, as the layout has changed.
- The margins, line spacing, paragraph spacing, and paragraph indent return to their
  defaults, as they are now kept in new units; the other settings carry over.
- Upstream's bitmap fonts, YAFF files in the card's `fonts` folder, are not read, and a
  font chosen from them becomes the built-in Vera Sans. Scalable fonts take their place:
  TrueType and OpenType files (`.ttf`, `.otf`) in the card's `fonts` folder, set at any size.
  The easiest way to add them is the [fonts page](https://keith-packard.github.io/Diptyx/fonts.html),
  in Chrome or Edge, which installs collections onto the card over USB: free fonts for the
  ones books ask for most (Times, Arial, Georgia, Palatino, and others), Literata and
  Atkinson Hyperlegible for reading, Unifont for every alphabet, and Microsoft's core fonts
  from their original installers. Fonts can also be dropped on the device's Wi-Fi web page,
  which sends them to the `fonts` folder, or copied there with the card open as a USB drive.
  The device finds new fonts when it starts. The YAFF files can be deleted.

## Manual flashing instructions:
To enter flash mode on your device, connect it to your computer with a USB type-C cable, hold the joystick's center down, hold both page buttons down for about ten seconds, let go of the page buttons, and then of the center. The computer then sees a "USB JTAG/serial debug unit". After flashing, hold both page buttons down for about ten seconds, without the center, to start the device.

Holding both page buttons for about ten seconds is the device's reset: whatever it is doing, it restarts when they are let go, keeping its books and settings. The screens do not change while they are held; a shorter press does nothing. Use it whenever the device stops responding; with a USB cable connected it cannot be turned off, as the cable powers it.

From there, you can flash the firmware binary with your preferred ESP32 flasher (such as https://www.espboards.dev/tools/program/), in a browser that supports WebSerial (Chrome, Edge)



### Patching
To patch the firmware without resetting all settings upload the diptyx_firmware **patch** file, select address **0x10000**, and proceed to flash the device.


### Fully flashing
To fully flash the device, upload the diptyx_firmware file, select address **0x0000**, and proceed to flash the device. Re-flashing the firmware will reset the device settings and the book metadata stored on the device itself (only if selected from the settings)


After flashing, remove the USB cable, wait for 20 seconds, and boot the device with the power button.
