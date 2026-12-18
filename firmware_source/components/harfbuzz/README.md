# HarfBuzz for the Diptyx

HarfBuzz 15.2.0, from its release tarball
(https://github.com/harfbuzz/harfbuzz/releases/download/15.2.0/harfbuzz-15.2.0.tar.xz,
SHA-256 e2ec49090744383cdbe7df808c1cedaafba06a97be8dc4211fe546ba585f12cb), under the "Old
MIT" license in `COPYING`. `src/` holds the files of the tarball's `src/` that its single-file
build, `src/harfbuzz.cc`, includes (`g++ -MM -DHB_TINY src/harfbuzz.cc`), unchanged, and
`src/ms-use/COPYING`, the MIT license of Microsoft's Universal Shaping Engine data that
`src/hb-ot-shaper-use-table.hh` is generated from.

Some of those files are generated, and their sources are kept beside them, from the same
tarball: the shapers' state machines (`*-machine.hh`) are Ragel's output from the
`*-machine.rl` files, and the tables from Unicode's and Microsoft's data
(`hb-ucd-table.hh`, `hb-unicode-emoji-table.hh`, `hb-ot-tag-table.hh`,
`hb-ot-os2-unicode-ranges.hh`, and the Arabic, Indic, USE, and vowel-constraint tables) are
written by the `gen-*.py` scripts, which read those data files (named in each table's
header) and, for some, the packTab Python package. None of them is rebuilt here.

`hb-diptyx-config.h` and `CMakeLists.txt` are ours: HarfBuzz is built with `HB_TINY`, and
allocates through the firmware's `Memory`.
