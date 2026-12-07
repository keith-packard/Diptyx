# The Diptyx interface, before and after

These are the Diptyx's two screens as the firmware drew them, side by side, before and
in this fork's release 1.2.0+keithp3. **Before** is upstream's firmware 1.2.0, with only
the fixes for book metadata and the developer tooling needed to capture its screens, and
its default book settings, Espy Sans at 12 pixels. **After** is release `v1.2.0+keithp3`.
Both were captured on the same device, with the same SD card, by pressing its buttons and
reading back its
screens over USB, through commands the firmware takes on its USB console for testing; the
notices were drawn on request by the same means, rather than by entering their modes.
Select a spread to see it at full size.

## Power on

### Starting up

<a href="keithp/splash.png"><img src="keithp/splash-photo.jpg" alt="Starting up" width="100%"></a>

*The screens as the firmware draws them, set into a photograph of the Diptyx from [diptyx.dev](https://www.diptyx.dev/); select it for [the screens alone](keithp/splash.png), pixel for pixel.*

The panels showed whatever they last held until the menu or book appeared, about 30
seconds after power on. Now, as soon as the card is mounted, the printing shop of
Stradanus's *Impressio Librorum* fills both pages, with "Loading library…", a progress bar,
and the firmware version in a white band. The library itself loads from an index in about
4 seconds, rather than 26.

### Charge or connect

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="upstream/usb-question.png"><img src="upstream/usb-question.png" alt="Charge or connect before" width="100%"></a></td><td width="50%"><a href="keithp/usb-question.png"><img src="keithp/usb-question.png" alt="Charge or connect after" width="100%"></a></td></tr>
</table>

Asked when USB power arrives, and at power on with a cable connected, before the
library loads, so books can be added without waiting for it. The question was a box on the
left page, leaving the right page as it was. Now it is set over Stradanus's spectacle
sellers (*Conspicilla*), with Charge and Connect above the page buttons that choose
them.

### Connected to a computer

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="upstream/transfer.png"><img src="upstream/transfer.png" alt="Connected to a computer before" width="100%"></a></td><td width="50%"><a href="keithp/transfer.png"><img src="keithp/transfer.png" alt="Connected to a computer after" width="100%"></a></td></tr>
</table>

The card is the drive DIPTYX on the computer. Before, file transfer from the USB
question changed nothing on the screen, so the device looked wedged until the drive was
ejected; the menu's "Transfer files" showed this box. Now both show the composing room from
Diderot and d'Alembert's *Encyclopédie*, with the text on the right page, above the USB
connector.

## The library

### Main menu

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="upstream/main-menu.png"><img src="upstream/main-menu.png" alt="Main menu before" width="100%"></a></td><td width="50%"><a href="keithp/main-menu.png"><img src="keithp/main-menu.png" alt="Main menu after" width="100%"></a></td></tr>
</table>

The interface is set in outline fonts through FreeType, here Vera Sans at 9 points,
unless another family is chosen in Device settings. Each item is a line for
its name and one for its description, with a rule between items, so the slots are sized
from the text rather than from a fixed 80-pixel grid. Notes, Settings, file transfer over
USB and Wi-Fi, Calibre, and the network libraries come after the library, and the rarely
needed manual and firmware version come last. The right page counts the menu's items and
shows the clock, the Wi-Fi signal, and the battery.

### Library

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="upstream/library.png"><img src="upstream/library.png" alt="Library before" width="100%"></a></td><td width="50%"><a href="keithp/library.png"><img src="keithp/library.png" alt="Library after" width="100%"></a></td></tr>
</table>

Menus spread across both pages: items fill the left page, then continue on the right
in the same rows, so twice as many show at once. Above the right column, guide words name
the first and last entries on the spread, as in a dictionary, with the spread's number.
Authors and folders are sorted ignoring case; they were in byte order, which puts every
name beginning in lowercase after all the capitals.

### A folder of books

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="upstream/folder.png"><img src="upstream/folder.png" alt="A folder of books before" width="100%"></a></td><td width="50%"><a href="keithp/folder.png"><img src="keithp/folder.png" alt="A folder of books after" width="100%"></a></td></tr>
</table>

Books are listed by title, ignoring a leading "The", "A", or "An" and case, or by the
sort title the book gives. A book not yet opened shows nothing for its progress rather
than "?%".

## Opening a book

### Loading a book

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="upstream/loading-book.png"><img src="upstream/loading-book.png" alt="Loading a book before" width="100%"></a></td><td width="50%"><a href="keithp/loading-book.png"><img src="keithp/loading-book.png" alt="Loading a book after" width="100%"></a></td></tr>
</table>

A book new to the device is read for its title and author, over the engraver's
workshop of Stradanus's *Sculptura in Aes*, with the book's whole title, which the box cut
off at 50 bytes; at power on, the splash's progress bar stands for these. Indexing and
opening a book use the same engraving.

### Indexing a book

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="upstream/indexing.png"><img src="upstream/indexing.png" alt="Indexing a book before" width="100%"></a></td><td width="50%"><a href="keithp/indexing.png"><img src="keithp/indexing.png" alt="Indexing a book after" width="100%"></a></td></tr>
</table>

The progress bar sits in the white band, counting each chapter's size rather than
the number of chapters, and is redrawn without waiting for the panel.

### Opening an indexed book

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="upstream/opening.png"><img src="upstream/opening.png" alt="Opening an indexed book before" width="100%"></a></td><td width="50%"><a href="keithp/opening.png"><img src="keithp/opening.png" alt="Opening an indexed book after" width="100%"></a></td></tr>
</table>

The same engraving, for a book already indexed.

## Reading

### A book page

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="upstream/reading.png"><img src="upstream/reading.png" alt="A book page before" width="100%"></a></td><td width="50%"><a href="keithp/reading.png"><img src="keithp/reading.png" alt="A book page after" width="100%"></a></td></tr>
</table>

Text is rendered by FreeType from the book font, with the font's own hints, placed by
its unhinted advances so words are spaced as designed. Headings are set at their real size
in a scaled face, rather than as bitmap glyphs doubled pixel for pixel. The status line,
with the page number and the battery, is set in the face of the book's text, a size
smaller, and the page leaves room for its height. Both show the start of Appendix I of Einstein's *Relativity* (Project
Gutenberg), reached through the in-book menu's chapter list, as the two firmwares paginate
differently.

### The in-book menu

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="upstream/in-book-menu.png"><img src="upstream/in-book-menu.png" alt="The in-book menu before" width="100%"></a></td><td width="50%"><a href="keithp/in-book-menu.png"><img src="keithp/in-book-menu.png" alt="The in-book menu after" width="100%"></a></td></tr>
</table>

The in-book menu is a bar of actions in the book's font, each as wide as its label,
with ❬ and ❭ where more continue past the page. "Book settings" opens Book settings from
the book: its right page shows the book's own right page, laid out again with each change,
and leaving returns to the book.

## Settings and file transfer

### Settings

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="upstream/settings.png"><img src="upstream/settings.png" alt="Settings before" width="100%"></a></td><td width="50%"><a href="keithp/settings.png"><img src="keithp/settings.png" alt="Settings after" width="100%"></a></td></tr>
</table>

Book, device, and E-ink settings, as before, laid out like every other menu, with
Wi-Fi and Bluetooth added.

### Book settings

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="upstream/book-settings.png"><img src="upstream/book-settings.png" alt="Book settings before" width="100%"></a></td><td width="50%"><a href="keithp/book-settings.png"><img src="keithp/book-settings.png" alt="Book settings after" width="100%"></a></td></tr>
</table>

Book fonts are TrueType, OpenType, Type 1, and bitmap-only OpenType files in
`/sdcard/fonts`, grouped into families with their bold and italic faces; Vera Sans and
Vera Serif are built in, so there is always a scalable font of either kind. Outline fonts
are offered at every point size from 6 to 24 points, then every other size to 72, at the
panels' 138 dots per inch; bitmap fonts at their strikes. Before, sizes were bitmap strikes in pixels, scaled by
whole pixels for larger text.

Line height, paragraph spacing, and paragraph indent start at "As book", setting them as
the book's style sheet does; line height scales the book's line heights, while a chosen
spacing or indent replaces the book's. The margins are in points, the same at both sides and above and
below, since they keep text clear of the bezels, which do not change with the font.
Hyphenation breaks words at the ends of lines by the patterns for the book's language. The
right page shows a sample in the chosen settings.

### Device settings

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="upstream/device-settings.png"><img src="upstream/device-settings.png" alt="Device settings before" width="100%"></a></td><td width="50%"><a href="keithp/device-settings.png"><img src="keithp/device-settings.png" alt="Device settings after" width="100%"></a></td></tr>
</table>

The menu font and its size are chosen here, from the same pickers as the book's font
and size. Held buttons repeat, after "Key repeat delay" and then every "Key repeat
interval"; while repeating through a long list, the display uses a faster partial update
and skips entries, so scrolling keeps up with the button.

### Waiting for a cable

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%" align="center"><i>none</i></td><td width="50%"><a href="keithp/transfer-uncabled.png"><img src="keithp/transfer-uncabled.png" alt="Waiting for a cable after" width="100%"></a></td></tr>
</table>

"Transfer files" chosen from the menu without a cable asks for one, with Exit above
the Page Right button; Exit returns to the menu without restarting, as the old screen
did not.

## Standby and power off

### Standby

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="upstream/standby.png"><img src="upstream/standby.png" alt="Standby before" width="100%"></a></td><td width="50%"><a href="keithp/standby.png"><img src="keithp/standby.png" alt="Standby after" width="100%"></a></td></tr>
</table>

Standby keeps the cover of the book being read on the left page, with the message in a
white band across its bottom rather than in a black box in its corner.

### Powered off

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="upstream/power-off.png"><img src="upstream/power-off.png" alt="Powered off before" width="100%"></a></td><td width="50%"><a href="keithp/power-off.png"><img src="keithp/power-off.png" alt="Powered off after" width="100%"></a></td></tr>
</table>

Two more of Luyken's trades, the engraver and the bookbinder, with "Powered off" on
the right page and a button labeled Power drawn above the power button. Before, a small
black box said "POWER OFF" in the corner of the standby cover.

## Errors

### A book that cannot be read

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="upstream/error.png"><img src="upstream/error.png" alt="A book that cannot be read before" width="100%"></a></td><td width="50%"><a href="keithp/error.png"><img src="keithp/error.png" alt="A book that cannot be read after" width="100%"></a></td></tr>
</table>

Errors sit across the middle of the left page, over two of Jan Luyken's etchings of
trades, the papermaker and the printer.

### A card that cannot be read

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="upstream/sd-error.png"><img src="upstream/sd-error.png" alt="A card that cannot be read before" width="100%"></a></td><td width="50%"><a href="keithp/sd-error.png"><img src="keithp/sd-error.png" alt="A card that cannot be read after" width="100%"></a></td></tr>
</table>

## Networks, keyboards, and notes

### Wi-Fi

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%" align="center"><i>none</i></td><td width="50%"><a href="keithp/wifi.png"><img src="keithp/wifi.png" alt="Wi-Fi after" width="100%"></a></td></tr>
</table>

Networks in range, with their signal, security, and whether they are saved; the
device's name on the network, and the password the web page and Calibre ask for. These are
the example networks shown for pictures (`wifi examples on` on the console), not real
ones.

### Bluetooth

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%" align="center"><i>none</i></td><td width="50%"><a href="keithp/bluetooth.png"><img src="keithp/bluetooth.png" alt="Bluetooth after" width="100%"></a></td></tr>
</table>

Bluetooth keyboards and page-turn remotes, found, paired, and forgotten here. A
paired device reconnects when it wakes, and a keyboard drives the whole interface: arrows
and Enter for the buttons, Escape to go back, and typing in text boxes.

### Notes

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%" align="center"><i>none</i></td><td width="50%"><a href="keithp/notes.png"><img src="keithp/notes.png" alt="Notes after" width="100%"></a></td></tr>
</table>

Notes are EPUBs in the card's `notes` folder, newest first, so they are also books
in the library.

### Writing a note

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%" align="center"><i>none</i></td><td width="50%"><a href="keithp/note.png"><img src="keithp/note.png" alt="Writing a note after" width="100%"></a></td></tr>
</table>

Without a Bluetooth keyboard, the on-screen keyboard appears below the text.
Text is set in the book font and size; headings are sized in ems as books' are, and words
can be bold, italic, larger, smaller, or in another font.

### The note editor's menus

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%" align="center"><i>none</i></td><td width="50%"><a href="keithp/note-menu.png"><img src="keithp/note-menu.png" alt="The note editor's menus after" width="100%"></a></td></tr>
</table>

Tapping Alt (or the soft keyboard's Menu key) opens File, Edit, and Format on the
right page, out of the way of the text, with underlined letters to choose items from the
keyboard and each item's shortcut. The line under the text names the paragraph's style and
the font, size, and alignment being typed.


## Making these

The firmware takes a few commands on its USB console for testing: `press NAME` presses a
button, `show NAME` draws a notice, and a 38400 bps line coding change dumps the screens as
they were last sent to the panels. Before is upstream's 1.2.0 with the commit that added
them, "tools: Drive and inspect the device over the USB console", and the metadata fixes
and build pin beneath it; after is release `v1.2.0+keithp3`, whose `screen` command lets
`tools/ux-tour` choose menu items by name. Upstream's book settings were reset with its own
"Restore book settings", then its font size set to 12 pixels: at the default 11, for which
Espy Sans has no strike, it would not open the books.
