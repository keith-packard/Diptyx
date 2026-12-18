/* Expat's configuration for the Diptyx firmware (ESP32-S3, ESP-IDF) and its host tools. */
#ifndef EXPAT_CONFIG_H
#define EXPAT_CONFIG_H 1

#define BYTEORDER 1234
#define HAVE_STDINT_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_UNISTD_H 1
#define STDC_HEADERS 1
#define PACKAGE "expat"
#define PACKAGE_NAME "expat"
#define PACKAGE_VERSION "2.11.0"
#define PACKAGE_URL ""

/* No context kept for error reports, so the parser's buffer holds only the token being read. */
#define XML_CONTEXT_BYTES 0
/* For XML_UseForeignDTD: entities a document names without declaring (XHTML's &nbsp;) are
   passed through, as an external DTD would declare them, rather than stopping the parse. */
#define XML_DTD 1
#define XML_GE 1

/* Every parser is given its hash salt (XML_SetHashSalt, from the hardware's random number
   generator in xmlTree.cpp), so Expat's own entropy sources, none of which ESP-IDF has, are
   never asked; this only lets it build without them. */
#define XML_POOR_ENTROPY 1

#endif
