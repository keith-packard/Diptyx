# Books on the Diptyx, before and after

These are pages of books as the Diptyx's two screens showed them, before and after the
work on the `styles` branch. **Before** is the `fonts-and-ui` branch, which sets text in
outline fonts but reads little of a book's CSS: bold, italic, headings, and alignment.
**After** is the `styles` branch, which lays books out by their style sheets, with
selectors, the cascade, and the properties a page of text needs, and sets them in their
own fonts or in fonts of the same kinds.

Both firmwares had the same settings: Bitstream Vera Serif at 9 points, paragraphs spaced
half a line apart and indented 1 em, and, after, "User specified font used for" set to
"Body", the default, under which body text is in the reader's font and the rest is in a
font of the kind the book asks for (serif, sans serif, or monospace). The books are in the
card's "Style tests" folder: *Eloquent JavaScript* (Marijn Haverbeke, CC BY-NC 3.0), the
EPUB 3.0 specification (IDPF), *Moby Dick* from Standard Ebooks, and Einstein's
*Relativity* from Project Gutenberg. Each scene opens a chapter through the firmware's
`chapter` command, as the firmwares paginate differently. Select a spread to see it at
full size.

## Code and verse

### Eloquent JavaScript: a table in code

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="fonts-and-ui/values.png"><img src="fonts-and-ui/values.png" alt="Eloquent JavaScript: a table in code, before" width="100%"></a></td><td width="50%"><a href="styles/values.png"><img src="styles/values.png" alt="Eloquent JavaScript: a table in code, after" width="100%"></a></td></tr>
</table>

The epigraph is a block quotation, indented 3 em and set at 85%, where before it was
body text. The chapter heading is bold, at the book's 130%, in serif, the kind of the
book's Cinzel. Code is set in Vera Sans Mono and keeps its line breaks and spaces, so the
table of bits lines up in columns; before, its lines ran together into one. The chapter's
picture is a progressive JPEG, which tjpgd cannot decode, so it was left out; stb_image
now decodes it, and it is drawn at the 75% of the column the book's CSS allows, centered.
Images are dithered in linear light, in rows of alternating direction.

### Moby Dick: the hymn

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="fonts-and-ui/sermon.png"><img src="fonts-and-ui/sermon.png" alt="Moby Dick: the hymn, before" width="100%"></a></td><td width="50%"><a href="styles/sermon.png"><img src="styles/sermon.png" alt="Moby Dick: the hymn, after" width="100%"></a></td></tr>
</table>

The hymn's lines are set flush left with a hanging indent, the indented lines further
in, as the book's style sheet places them; before, each verse was set flush right. The
chapter's number and title are centered, the title in small capitals.

### Moby Dick: Midnight, Forecastle

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="fonts-and-ui/forecastle.png"><img src="fonts-and-ui/forecastle.png" alt="Moby Dick: Midnight, Forecastle, before" width="100%"></a></td><td width="50%"><a href="styles/forecastle.png"><img src="styles/forecastle.png" alt="Moby Dick: Midnight, Forecastle, after" width="100%"></a></td></tr>
</table>

Speakers' names are centered small capitals and stage directions centered italics,
as the book's classes ask; before, the names were bold body text and the directions plain
paragraphs. Songs are set like the hymn.

## Structure

### The EPUB specification: a definition list

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="fonts-and-ui/terminology.png"><img src="fonts-and-ui/terminology.png" alt="The EPUB specification: a definition list, before" width="100%"></a></td><td width="50%"><a href="styles/terminology.png"><img src="styles/terminology.png" alt="The EPUB specification: a definition list, after" width="100%"></a></td></tr>
</table>

Each term is bold on its own line, with its definition indented below it; before, each
term ran into its definition. The heading is in sans serif, the kind of the
specification's Arial.

### Moby Dick: Etymology

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="fonts-and-ui/etymology.png"><img src="fonts-and-ui/etymology.png" alt="Moby Dick: Etymology, before" width="100%"></a></td><td width="50%"><a href="styles/etymology.png"><img src="styles/etymology.png" alt="Moby Dick: Etymology, after" width="100%"></a></td></tr>
</table>

The table of the whale's names lines up in two columns, with the languages in italics.
Before, each cell was its own paragraph, alternating flush left and right. Citations are
italic and set flush right, and quotations are indented. Small capitals, from
`font-variant`, are capitals at four fifths of the size.

### Relativity: Appendix I

<table>
<tr><th>Before</th><th>After</th></tr>
<tr><td width="50%"><a href="fonts-and-ui/appendix.png"><img src="fonts-and-ui/appendix.png" alt="Relativity: Appendix I, before" width="100%"></a></td><td width="50%"><a href="styles/appendix.png"><img src="styles/appendix.png" alt="Relativity: Appendix I, after" width="100%"></a></td></tr>
</table>

"Appendices" stands alone, as the book starts each appendix on a new page. The
heading is centered, the text justified, and the equations centered on lines of their
own; the primes are superscripts, raised and set smaller.

## The book's own fonts

The same pages with "User specified font used for" set to "None": everything in the
book's own fonts, from the book or from `/sdcard/fonts`, then in fonts of their kinds. A
book's `@font-face` fonts are read from the book, de-obfuscated when the book obscures
them (the IDPF and Adobe schemes), and held in PSRAM while it is open. A family the card
lacks is replaced by a metric-compatible one when the card has it: Arial and Helvetica by
Liberation Sans or Nimbus Sans, Times by Liberation Serif or Nimbus Roman, Courier by
Liberation Mono or Nimbus Mono PS, and so on. The card's fonts are indexed once, in
`fonts.idx`, and the index is read again at each boot while the fonts are unchanged.
*Moby Dick* and *Relativity* name no fonts, so their pages are the same in either
setting.

### Eloquent JavaScript

<table>
<tr><th>"Body"</th><th>"None"</th></tr>
<tr><td width="50%"><a href="styles/values.png"><img src="styles/values.png" alt="Eloquent JavaScript, "body"" width="100%"></a></td><td width="50%"><a href="styles-own-fonts/values.png"><img src="styles-own-fonts/values.png" alt="Eloquent JavaScript, "none"" width="100%"></a></td></tr>
</table>

The book embeds Cinzel for its headings and PT Mono for code, and asks for Georgia,
then Nimbus Roman No9 L, for body text; the card has no Georgia, so body text is in Nimbus
Roman.

### The EPUB specification

<table>
<tr><th>"Body"</th><th>"None"</th></tr>
<tr><td width="50%"><a href="styles/terminology.png"><img src="styles/terminology.png" alt="The EPUB specification, "body"" width="100%"></a></td><td width="50%"><a href="styles-own-fonts/terminology.png"><img src="styles-own-fonts/terminology.png" alt="The EPUB specification, "none"" width="100%"></a></td></tr>
</table>

The specification asks for Arial, which Liberation Sans replaces.


## Making these

The firmware takes a few commands on its USB console for testing: `press NAME` presses a
button, `chapter N` opens a chapter by its place in the book's spine, and a 38400 bps line
coding change dumps the screens as they were last sent to the panels. Before is the last
commit of `fonts-and-ui`; after is the last of `styles`.
