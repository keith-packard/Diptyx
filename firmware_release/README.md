Here, the compiled firmware of this fork of the Diptyx can be found. Upstream's own releases
are in [MartijndenHoed/Diptyx](https://github.com/MartijndenHoed/Diptyx/tree/main/firmware_release).

## Releases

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
To enter flash mode on your device, make sure it is fully turned off for at least 20 seconds. Then, press and hold the center joystick whilst connecting the device with a USB type-C cable to your pc. 

From there, you can flash the firmware binary with your preferred ESP32 flasher (such as https://www.espboards.dev/tools/program/), in a browser that supports WebSerial (Chrome, Edge)



### Patching
To patch the firmware without resetting all settings upload the diptyx_firmware **patch** file, select address **0x10000**, and proceed to flash the device.


### Fully flashing
To fully flash the device, upload the diptyx_firmware file, select address **0x0000**, and proceed to flash the device. Re-flashing the firmware will reset the device settings and the book metadata stored on the device itself (only if selected from the settings)


After flashing, remove the USB cable, wait for 20 seconds, and boot the device with the power button.
