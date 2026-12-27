# HarfBuzz 15.2.0 (Old MIT), the text shaper: joining, conjuncts, reordering, and marks for
# scripts that need them, through the fonts' OpenType tables. src/ holds the release's files
# that src/harfbuzz.cc, its single-file build, includes; hb-diptyx-config.h and hb-diptyx.cc are ours.
# hb-diptyx.cc compiles src/harfbuzz.cc, naming the configuration, so a change to it rebuilds.
idf_component_register(
    SRCS "hb-diptyx.cc"
    INCLUDE_DIRS "src" "."
)
# HB_TINY leaves out what a reader has no use for (variable fonts, vertical text, AAT, the
# legacy kern table, the fallback shapers that guess for fonts without OpenType tables,
# drawing, thread safety), and is built for size: 290 KB of code at -Os against 410 KB at -O2.
target_compile_definitions(${COMPONENT_LIB} PUBLIC HB_TINY HB_CONFIG_OVERRIDE_H="hb-diptyx-config.h")
target_compile_options(${COMPONENT_LIB} PRIVATE -Os -Wno-cast-function-type -Wno-unused-function
                       -Wno-missing-field-initializers -Wno-maybe-uninitialized)
