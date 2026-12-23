# Gather source files: the firmware's, then each board's own (board/NAME), the ones for the
# board built for (include/board.h).
FILE(GLOB app_sources ${CMAKE_SOURCE_DIR}/src/*.cpp ${CMAKE_SOURCE_DIR}/src/*.c)
if(IDF_TARGET STREQUAL "esp32c3")
    # The Xteink X3: no USB OTG (MTP, 9P, drive mode), for now no radios, and no notes, which
    # are written with a Bluetooth keyboard (board.h's BOARD_NOTES); its own start and main
    # loop, card, buttons, and stand-ins for what it lacks.
    list(FILTER app_sources EXCLUDE REGEX "/(main|mtp|ninep|usbMassStorage|wifi|webServer|calibre|http|bluetooth|sdDiagnostics|note|noteEditor)\\.cpp$")
    FILE(GLOB board_sources ${CMAKE_SOURCE_DIR}/src/board/x3/*.cpp)
    list(APPEND app_sources ${board_sources})
    set(board_requires esp_adc esp_driver_i2c esp_driver_spi esp_driver_sdspi esp_driver_usb_serial_jtag)
else()
    set(board_requires esp_tinyusb esp_adc esp_wifi esp_netif esp_http_server esp_http_client mbedtls bt http_parser)
endif()

# Register component and declare dependencies
idf_component_register(
    SRCS ${app_sources}
    INCLUDE_DIRS "." "../include"
    REQUIRES harfbuzz tlsf ${board_requires}
)

# Every fwrite is the one in fwrite.c, for picolibc 1.8.10's issue 1374.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=fwrite")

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
# Didymus, a family for books, its Bold the menus' titles too (its own repository builds it)
target_add_binary_data(${COMPONENT_TARGET} "fonts/Didymus-Regular.ttf" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/Didymus-Bold.ttf" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/Didymus-Italic.ttf" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/Didymus-BoldItalic.ttf" BIN)
target_add_binary_data(${COMPONENT_TARGET} "fonts/pageShowcase.html" BIN)
# US and British English hyphenation, from TeX's hyph-utf8 (hyphenation/README.md)
target_add_binary_data(${COMPONENT_TARGET} "hyphenation/en-us.hyph" BIN)
target_add_binary_data(${COMPONENT_TARGET} "hyphenation/en-gb.hyph" BIN)
# Each board's dog-ear, drawn by make_art.py before the build from art/dogear.5c
target_add_binary_data(${COMPONENT_TARGET} "../generated/dogear-diptyx.bin" BIN)
target_add_binary_data(${COMPONENT_TARGET} "../generated/dogear-x3.bin" BIN)
# The pictures (art.h), drawn likewise from art/logos.5c: the logo's, and the vignettes
foreach(logo name line-small line)
    target_add_binary_data(${COMPONENT_TARGET} "../generated/logo-${logo}.art" BIN)
endforeach()
foreach(vignette transfer-left transfer-right transfer-x3 opening-left opening-right opening-x3
        indexing-left indexing-right indexing-x3 standby-left standby-right standby-x3
        off-left off-right off-x3 error-left error-right error-x3
        menu library settings notice hedgehog mole)
    target_add_binary_data(${COMPONENT_TARGET} "../generated/vignette-${vignette}.art" BIN)
endforeach()
# The menus' titles' creatures, both boards' (art.cpp takes the board's)
foreach(creature squirrel hedgehog badger mole rabbit wren)
    foreach(mirrored "" "-mirrored")
        foreach(board diptyx x3)
            foreach(size small large)
                target_add_binary_data(${COMPONENT_TARGET} "../generated/title-${creature}${mirrored}-${board}-${size}.art" BIN)
            endforeach()
        endforeach()
    endforeach()
endforeach()
target_add_binary_data(${COMPONENT_TARGET} "images/favicon.png" BIN)
