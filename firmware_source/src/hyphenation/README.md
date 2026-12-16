# Built-in hyphenation

US and British English, built into the firmware, so books in English are hyphenated without
anything on the card; the other languages install onto the card's `hyphenation` folder, as
the font collections do, and a copy there of either of these takes its place.

`en-us.hyph` and `en-gb.hyph` are TeX's hyph-utf8 patterns (github.com/hyphenation/tex-hyphen,
commit 5684c0f51c0b), converted by `tools/hyphenation.py en-us en-gb` from the top of the
repository, which downloads them from that commit (`tools/hyph-utf8.json`) or reads a copy
(`--from DIR`, such as TeX Live's), checking each against its git blob hash. Their authors and licenses are in `licenses/`: the US English patterns may be copied
and changed with their notice kept, and the British English patterns are under the MIT license.
