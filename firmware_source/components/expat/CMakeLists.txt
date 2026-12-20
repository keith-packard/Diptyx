# libexpat 2.11.0 (MIT), the XML parser for books' XHTML, OPF, NCX, and nav documents and for
# OPDS feeds: lib/ is the release's lib/ unchanged but for expat_config.h, ours, and one change
# in xmlparse.c marked Diptyx (a comparison with XML_CONTEXT_BYTES of 0). The sources are
# the ones Expat's own build compiles without an entropy source (XML_POOR_ENTROPY).
idf_component_register(
    SRCS "lib/xcs.c" "lib/xmlparse.c" "lib/xmlrole.c" "lib/xmltok.c"
    INCLUDE_DIRS "lib"
)
target_compile_definitions(${COMPONENT_LIB} PRIVATE HAVE_EXPAT_CONFIG_H)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-unused-function -Wno-missing-field-initializers)
