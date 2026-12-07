# Gather source files
FILE(GLOB_RECURSE app_sources ${CMAKE_SOURCE_DIR}/src/*.cpp)

# Register component and declare dependencies
idf_component_register(
    SRCS ${app_sources}
    INCLUDE_DIRS "." "../include"
    REQUIRES esp_tinyusb esp-dsp esp_wifi esp_netif esp_http_server esp_http_client mbedtls bt
)

# lwIP's hooks include our lwip_hooks.h, which declares the types its DHCP option hook takes
idf_component_get_property(lwip lwip COMPONENT_LIB)
target_compile_options(${lwip} PRIVATE "-I${CMAKE_CURRENT_SOURCE_DIR}/../include")
target_compile_options(${lwip} PRIVATE "-DESP_IDF_LWIP_HOOK_FILENAME=\"lwip_hooks.h\"")

# Embed unifont.hex binary data
target_add_binary_data(${COMPONENT_TARGET} "fonts/Vera.ttf" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/VeraBd.ttf" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/VeraIt.ttf" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/VeraBI.ttf" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/VeraMono.ttf" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/VeraMoBd.ttf" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/VeraMoIt.ttf" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/VeraMoBI.ttf" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/VeraSe.ttf" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/VeraSeBd.ttf" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/DejaVuSeIt.ttf" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/DejaVuSeBI.ttf" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/ui-icons.ttf" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/unifont-ui.otb" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/pageShowcase.html" BIN)
# US and British English hyphenation, from TeX's hyph-utf8 (hyphenation/README.md)
target_add_binary_data(${COMPONENT_TARGET} "hyphenation/en-us.hyph" BIN)
target_add_binary_data(${COMPONENT_TARGET} "hyphenation/en-gb.hyph" BIN)
target_add_binary_data(${COMPONENT_TARGET} "images/conspicilla_left.bin" BIN)
target_add_binary_data(${COMPONENT_TARGET} "images/conspicilla_right.bin" BIN)
target_add_binary_data(${COMPONENT_TARGET} "images/casse_left.bin" BIN)
target_add_binary_data(${COMPONENT_TARGET} "images/casse_right.bin" BIN)
target_add_binary_data(${COMPONENT_TARGET} "images/impressio_left.bin" BIN)
target_add_binary_data(${COMPONENT_TARGET} "images/impressio_right.bin" BIN)
target_add_binary_data(${COMPONENT_TARGET} "images/sculptura_left.bin" BIN)
target_add_binary_data(${COMPONENT_TARGET} "images/sculptura_right.bin" BIN)
target_add_binary_data(${COMPONENT_TARGET} "images/luyken_binder_left.bin" BIN)
target_add_binary_data(${COMPONENT_TARGET} "images/luyken_binder_right.bin" BIN)
target_add_binary_data(${COMPONENT_TARGET} "images/luyken_paper_left.bin" BIN)
target_add_binary_data(${COMPONENT_TARGET} "images/luyken_paper_right.bin" BIN)
target_add_binary_data(${COMPONENT_TARGET} "images/readers.bin" BIN)
target_add_binary_data(${COMPONENT_TARGET} "images/compositor.bin" BIN)
target_add_binary_data(${COMPONENT_TARGET} "images/pressman.bin" BIN)
target_add_binary_data(${COMPONENT_TARGET} "images/apprentice.bin" BIN)
target_add_binary_data(${COMPONENT_TARGET} "images/favicon.png" BIN)
