<!--
SPDX-License-Identifier: MIT

Copyright © 2026 Keith Packard

Permission is hereby granted, free of charge, to any person obtaining a copy of this
software and associated documentation files (the "Software"), to deal in the Software
without restriction, including without limitation the rights to use, copy, modify, merge,
publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or
substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.
-->

# Sample books

`alice-first-edition-layout.epub` is our edition of *Alice's Adventures in Wonderland*
with John Tenniel's illustrations: Standard Ebooks' edition, its pictures placed and its
pages set as Macmillan's first edition of 1866 sets them. `alice.py` makes the sample
book from it, published as ours rather than under Standard Ebooks' name:

    python3 tools/samples/alice.py tools/samples/alice-first-edition-layout.epub \
        "Alice's Adventures in Wonderland - Lewis Carroll.epub"

The script checks the edition's SHA-256, so a changed layout must be given its new hash
there. The `font-collections` branch's `samples` collection and the Debian simulator package
are made from it.

## License

Lewis Carroll's text and Tenniel's illustrations are in the public domain. Standard
Ebooks' edition of them, and our changes to it, are dedicated to the public domain under
CC0 1.0 (https://creativecommons.org/publicdomain/zero/1.0/); the book's own Uncopyright
page and colophon say so. They are not covered by the MIT License. `alice.py` and this
file are under the MIT License, as the notice above says.
