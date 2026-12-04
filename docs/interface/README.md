# The Diptyx interface, before and after

These are the Diptyx's two screens as the firmware drew them, side by side, before and
after the work on the `fonts-and-ui` branch. **Before** is firmware 1.1.2's interface: the
upstream code, with only the fixes for book metadata and the developer tooling needed to
capture its screens. **After** is the `fonts-and-ui` branch. Both were captured on the same
device, with the same SD card and settings, by pressing its buttons and reading back its
screens over USB, through commands the firmware takes on its USB console for testing; the
notices were drawn on request by the same means, rather than by entering their modes.
Select a spread to see it at full size.

## Power on

### Starting up

<a href="fonts-and-ui/splash.png"><img src="fonts-and-ui/splash-photo.jpg" alt="Starting up" width="100%"></a>

*The screens as the firmware draws them, set into a photograph of the Diptyx from [diptyx.dev](https://www.diptyx.dev/); select it for [the screens alone](fonts-and-ui/splash.png), pixel for pixel.*

The panels showed whatever they last held until the menu or book appeared, about 30
seconds after power on. Now, as soon as the card is mounted, the printing shop of
Stradanus's *Impressio Librorum* fills both pages, with "Loading library…", a progress bar,
and the firmware version in a white band. The library itself loads from an index in about
4 seconds, rather than 26.

### Charge or connect

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="original/usb-question.png"><img src="original/usb-question.png" alt="Charge or connect before" width="100%"></a></td><td width="50%"><a href="fonts-and-ui/usb-question.png"><img src="fonts-and-ui/usb-question.png" alt="Charge or connect after" width="100%"></a></td></tr>
</table>

Asked when USB power arrives, and at power on with a cable connected, before the
library loads, so books can be added without waiting for it. The question was a box on the
left page, leaving the right page as it was. Now it is set over Stradanus's spectacle
sellers (*Conspicilla*), with Charge and Connect above the page buttons that choose
them.

### Connected to a computer

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="original/transfer.png"><img src="original/transfer.png" alt="Connected to a computer before" width="100%"></a></td><td width="50%"><a href="fonts-and-ui/transfer.png"><img src="fonts-and-ui/transfer.png" alt="Connected to a computer after" width="100%"></a></td></tr>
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
<tr><td width="50%"><a href="original/main-menu.png"><img src="original/main-menu.png" alt="Main menu before" width="100%"></a></td><td width="50%"><a href="fonts-and-ui/main-menu.png"><img src="fonts-and-ui/main-menu.png" alt="Main menu after" width="100%"></a></td></tr>
</table>

The interface is set in outline fonts through FreeType, here Frutiger at 9 points; it
is Vera Sans unless another family is chosen in Device settings. Each item is a line for
its name and one for its description, with a rule between items, so the slots are sized
from the text rather than from a fixed 80-pixel grid. Settings and Transfer files come
after the library, and the rarely needed manual and firmware version come last. The right
page counts the menu's items and shows the battery.

### Library

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="original/library.png"><img src="original/library.png" alt="Library before" width="100%"></a></td><td width="50%"><a href="fonts-and-ui/library.png"><img src="fonts-and-ui/library.png" alt="Library after" width="100%"></a></td></tr>
</table>

Menus spread across both pages: items fill the left page, then continue on the right
in the same rows, so twice as many show at once. Above the right column, guide words name
the first and last entries on the spread, as in a dictionary, with the spread's number.
Authors and folders are sorted ignoring case; they were in byte order, which puts every
name beginning in lowercase after all the capitals.

### A folder of books

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="original/folder.png"><img src="original/folder.png" alt="A folder of books before" width="100%"></a></td><td width="50%"><a href="fonts-and-ui/folder.png"><img src="fonts-and-ui/folder.png" alt="A folder of books after" width="100%"></a></td></tr>
</table>

Books are listed by title, ignoring a leading "The", "A", or "An" and case, or by the
sort title the book gives. A book not yet opened shows nothing for its progress rather
than "?%".

## Opening a book

### Loading a book

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="original/loading-book.png"><img src="original/loading-book.png" alt="Loading a book before" width="100%"></a></td><td width="50%"><a href="fonts-and-ui/loading-book.png"><img src="fonts-and-ui/loading-book.png" alt="Loading a book after" width="100%"></a></td></tr>
</table>

A book new to the device is read for its title and author, over the engraver's
workshop of Stradanus's *Sculptura in Aes*, with the book's whole title, which the box cut
off at 50 bytes; at power on, the splash's progress bar stands for these. Indexing and
opening a book use the same engraving.

### Indexing a book

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="original/indexing.png"><img src="original/indexing.png" alt="Indexing a book before" width="100%"></a></td><td width="50%"><a href="fonts-and-ui/indexing.png"><img src="fonts-and-ui/indexing.png" alt="Indexing a book after" width="100%"></a></td></tr>
</table>

The progress bar sits in the white band, counting each chapter's size rather than
the number of chapters, and is redrawn without waiting for the panel.

### Opening an indexed book

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="original/opening.png"><img src="original/opening.png" alt="Opening an indexed book before" width="100%"></a></td><td width="50%"><a href="fonts-and-ui/opening.png"><img src="fonts-and-ui/opening.png" alt="Opening an indexed book after" width="100%"></a></td></tr>
</table>

The same engraving, for a book already indexed.

## Reading

### A book page

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="original/reading.png"><img src="original/reading.png" alt="A book page before" width="100%"></a></td><td width="50%"><a href="fonts-and-ui/reading.png"><img src="fonts-and-ui/reading.png" alt="A book page after" width="100%"></a></td></tr>
</table>

Text is rendered by FreeType from the book font, with the font's own hints, placed by
its unhinted advances so words are spaced as designed. Headings are set at their real size
in a scaled face, rather than as bitmap glyphs doubled pixel for pixel. The status line,
with the page number and the battery, is set in the book's font, and the page leaves room
for its height. Both show the start of Appendix I of Einstein's *Relativity* (Project
Gutenberg), reached through the in-book menu's chapter list, as the two firmwares paginate
differently.

### The in-book menu

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="original/in-book-menu.png"><img src="original/in-book-menu.png" alt="The in-book menu before" width="100%"></a></td><td width="50%"><a href="fonts-and-ui/in-book-menu.png"><img src="fonts-and-ui/in-book-menu.png" alt="The in-book menu after" width="100%"></a></td></tr>
</table>

The in-book menu is a bar of actions in the book's font, each as wide as its label,
with ❬ and ❭ where more continue past the page. "Book settings" opens Book settings from
the book: its right page shows the book's own right page, laid out again with each change,
and leaving returns to the book.

## Settings and file transfer

### Settings

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="original/settings.png"><img src="original/settings.png" alt="Settings before" width="100%"></a></td><td width="50%"><a href="fonts-and-ui/settings.png"><img src="fonts-and-ui/settings.png" alt="Settings after" width="100%"></a></td></tr>
</table>

The same three entries, laid out like every other menu.

### Book settings

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="original/book-settings.png"><img src="original/book-settings.png" alt="Book settings before" width="100%"></a></td><td width="50%"><a href="fonts-and-ui/book-settings.png"><img src="fonts-and-ui/book-settings.png" alt="Book settings after" width="100%"></a></td></tr>
</table>

Book fonts are TrueType, OpenType, Type 1, and bitmap-only OpenType files in
`/sdcard/fonts`, grouped into families with their bold and italic faces; Vera Sans is
built in, so there is always a scalable font. Outline fonts are offered at every point
size from 6 to 24 points, then every other size to 72, at the panels' 138 dots per inch;
bitmap fonts at their strikes. Before, sizes were bitmap strikes in pixels, scaled by
whole pixels for larger text, and an unknown font fell back to UniFont, as here.

Line spacing is a fraction of the line, so it scales with the font. Paragraph spacing and
paragraph indent are new. The margins are in points, the same at both sides and above and
below, since they keep text clear of the bezels, which do not change with the font. All
ten settings fit on one page, and the right page shows a sample in the chosen settings.

### Device settings

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="original/device-settings.png"><img src="original/device-settings.png" alt="Device settings before" width="100%"></a></td><td width="50%"><a href="fonts-and-ui/device-settings.png"><img src="fonts-and-ui/device-settings.png" alt="Device settings after" width="100%"></a></td></tr>
</table>

The menu font and its size are chosen here, from the same pickers as the book's font
and size. Held buttons repeat, after "Key repeat delay" and then every "Key repeat
interval"; while repeating through a long list, the display uses a faster partial update
and skips entries, so scrolling keeps up with the button.

### Waiting for a cable

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%" align="center"><i>none</i></td><td width="50%"><a href="fonts-and-ui/transfer-uncabled.png"><img src="fonts-and-ui/transfer-uncabled.png" alt="Waiting for a cable after" width="100%"></a></td></tr>
</table>

"Transfer files" chosen from the menu without a cable asks for one, with Exit above
the Page Right button; Exit returns to the menu without restarting, as the old screen
did not.

## Standby and power off

### Standby

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="original/standby.png"><img src="original/standby.png" alt="Standby before" width="100%"></a></td><td width="50%"><a href="fonts-and-ui/standby.png"><img src="fonts-and-ui/standby.png" alt="Standby after" width="100%"></a></td></tr>
</table>

Standby keeps the cover of the book being read on the left page, with the message in a
white band across its bottom rather than in a black box in its corner.

### Powered off

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="original/power-off.png"><img src="original/power-off.png" alt="Powered off before" width="100%"></a></td><td width="50%"><a href="fonts-and-ui/power-off.png"><img src="fonts-and-ui/power-off.png" alt="Powered off after" width="100%"></a></td></tr>
</table>

Two more of Luyken's trades, the engraver and the bookbinder, with "Powered off" on
the right page and a button labeled Power drawn above the power button. Before, a small
black box said "POWER OFF" in the corner of the standby cover.

## Errors

### A book that cannot be read

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="original/error.png"><img src="original/error.png" alt="A book that cannot be read before" width="100%"></a></td><td width="50%"><a href="fonts-and-ui/error.png"><img src="fonts-and-ui/error.png" alt="A book that cannot be read after" width="100%"></a></td></tr>
</table>

Errors sit across the middle of the left page, over two of Jan Luyken's etchings of
trades, the papermaker and the printer.

### A card that cannot be read

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="original/sd-error.png"><img src="original/sd-error.png" alt="A card that cannot be read before" width="100%"></a></td><td width="50%"><a href="fonts-and-ui/sd-error.png"><img src="fonts-and-ui/sd-error.png" alt="A card that cannot be read after" width="100%"></a></td></tr>
</table>


## Making these

The firmware takes a few commands on its USB console for testing: `press NAME` presses a
button, `show NAME` draws a notice, and a 38400 bps line coding change dumps the screens as
they were last sent to the panels. Before is the first commit to have them, "Add developer
tooling over the USB console"; after is the branch's last code commit.
