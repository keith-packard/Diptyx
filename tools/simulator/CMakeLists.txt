#
# SPDX-License-Identifier: MIT
#
# Copyright © 2026 Keith Packard
#
# Permission is hereby granted, free of charge, to any person obtaining a copy of this
# software and associated documentation files (the "Software"), to deal in the Software
# without restriction, including without limitation the rights to use, copy, modify, merge,
# publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
# to whom the Software is furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all copies or
# substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
# PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
# FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
# OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
# DEALINGS IN THE SOFTWARE.
#
# Duodecimo on a computer: the firmware's menus, reader, notes, and settings,
# built for the host with SDL3 drawing the two panels and the keyboard standing in for the
# buttons, a folder standing in for the card. For translators, testing, and pictures.
cmake_minimum_required(VERSION 3.20)
project(duodecimo-simulator C CXX ASM)

set(FW "${CMAKE_CURRENT_SOURCE_DIR}/../../firmware_source" CACHE PATH "The firmware's source folder")
option(SANITIZE "Build with AddressSanitizer and UBSan" OFF)
# The firmware's profile (profile.h) and per-press accounts (response.h), as the device's
# -D DIPTYX_PROFILE build gives them, for --model's predictions.
option(PROFILE "Build with the firmware's profile and per-press accounts" OFF)
# The board simulated (firmware_source/include/board.h): diptyx, or x3 for the Xteink X3.
# x3ref: the X3's page laid out with PSRAM's ways and memory, unbounded (board.h's
# DIPTYX_X3_REFERENCE), a reference to compare the X3 with.
set(BOARD "diptyx" CACHE STRING "The board simulated: diptyx, x3, or x3ref")
set_property(CACHE BOARD PROPERTY STRINGS diptyx x3 x3ref)
if(NOT BOARD MATCHES "^(diptyx|x3|x3ref)$")
    message(FATAL_ERROR "BOARD must be diptyx, x3, or x3ref, not ${BOARD}")
endif()
if(WIN32)
    # SDL3's MinGW release (SDL3-devel-*-mingw), its x86_64-w64-mingw32 folder; HTTP is
    # WinHTTP's, and cJSON is built from source.
    set(SDL3_MINGW "" CACHE PATH "SDL3's MinGW release, its x86_64-w64-mingw32 folder")
    if(SDL3_MINGW)
        add_library(SDL3::SDL3 SHARED IMPORTED)
        set_target_properties(SDL3::SDL3 PROPERTIES IMPORTED_IMPLIB "${SDL3_MINGW}/lib/libSDL3.dll.a"
            IMPORTED_LOCATION "${SDL3_MINGW}/bin/SDL3.dll" INTERFACE_INCLUDE_DIRECTORIES "${SDL3_MINGW}/include")
        set(SDL3_FOUND TRUE)
    endif()
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SDL3 IMPORTED_TARGET sdl3)
    pkg_check_modules(CJSON IMPORTED_TARGET libcjson)
    pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)
    # The computer's fonts on Linux (host/systemFonts.cpp); elsewhere, its font folders.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        pkg_check_modules(FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig)
    endif()
    if(SDL3_FOUND)
        add_library(SDL3::SDL3 ALIAS PkgConfig::SDL3)
    endif()
endif()

if(EXISTS "${FW}/components/freetype/freetype")
    set(FREETYPE "${FW}/components/freetype/freetype")
else()
    set(FREETYPE "${FW}/managed_components/espressif__freetype/freetype")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_EXTENSIONS ON)
if(SANITIZE)
    set(OPT -O1 -fsanitize=address,undefined -fno-sanitize=alignment -fno-omit-frame-pointer)
else()
    set(OPT -O2)
endif()

add_library(sim-settings INTERFACE)
target_include_directories(sim-settings INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/stubs" "${CMAKE_CURRENT_SOURCE_DIR}/../heap/include" "${FW}/include" "${FW}/src"
    "${FW}/lib/tinyxml2_local" "${FW}/components/expat/lib" "${FW}/lib/miniz"
    "${FW}/lib/JPEGDEC-master/src" "${FW}/lib/png/PNGdec/src" "${FW}/lib/tjpgd3/src"
    "${FW}/lib/stb_image/src" "${FREETYPE}/include")
target_compile_definitions(sim-settings INTERFACE __LINUX__ DIPTYX_SIMULATOR NO_SIMD CFF_CONFIG_OPTION_OLD_ENGINE
    T1_CONFIG_OPTION_OLD_ENGINE "FT_CONFIG_MODULES_H=\"diptyx_ftmodule.h\"")
target_compile_options(sim-settings INTERFACE -g ${OPT} $<$<COMPILE_LANGUAGE:CXX>:-Wno-deprecated-declarations>)
if(PROFILE)
    target_compile_definitions(sim-settings INTERFACE DIPTYX_PROFILE)
endif()
if(BOARD STREQUAL "x3")
    target_compile_definitions(sim-settings INTERFACE DIPTYX_BOARD_X3)
elseif(BOARD STREQUAL "x3ref")
    target_compile_definitions(sim-settings INTERFACE DIPTYX_BOARD_X3 DIPTYX_X3_REFERENCE)
endif()
if(WIN32)
    # MinGW's gaps in POSIX (windows/compat.h), read first everywhere, and the headers it
    # wants of expat and TJpgDec.
    target_include_directories(sim-settings BEFORE INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/windows")
    target_compile_options(sim-settings INTERFACE
        "$<$<COMPILE_LANGUAGE:C,CXX>:SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/windows/compat.h>")
    target_compile_definitions(sim-settings INTERFACE WIN32_LEAN_AND_MEAN NOMINMAX _USE_MATH_DEFINES _CRT_RAND_S)
endif()
target_link_options(sim-settings INTERFACE ${OPT})

set(FREETYPE_SOURCES base/ftbase.c base/ftinit.c base/ftsystem.c base/ftdebug.c base/ftbitmap.c
    base/ftglyph.c base/ftmm.c base/ftsynth.c base/ftbbox.c autofit/autofit.c truetype/truetype.c
    type1/type1.c cff/cff.c psaux/psaux.c pshinter/pshinter.c psnames/psnames.c sfnt/sfnt.c
    raster/raster.c smooth/smooth.c gzip/ftgzip.c)
list(TRANSFORM FREETYPE_SOURCES PREPEND "${FREETYPE}/src/")
add_library(sim-freetype STATIC ${FREETYPE_SOURCES})
target_compile_definitions(sim-freetype PRIVATE FT2_BUILD_LIBRARY)
target_link_libraries(sim-freetype PUBLIC sim-settings)

add_library(sim-harfbuzz STATIC "${FW}/components/harfbuzz/hb-diptyx.cc")   # HarfBuzz and ours
target_include_directories(sim-harfbuzz PUBLIC "${FW}/components/harfbuzz/src" "${FW}/components/harfbuzz")
target_compile_definitions(sim-harfbuzz PUBLIC HB_TINY "HB_CONFIG_OVERRIDE_H=\"hb-diptyx-config.h\"")
target_link_libraries(sim-harfbuzz PUBLIC sim-settings)

# The files the firmware embeds, as the build embeds them: _binary_NAME_start and _end.
file(STRINGS "${FW}/platformio.ini" INI)
set(EMBEDDED)
foreach(line ${INI})
    if(line MATCHES "^[ \t]+((src|generated)/[^ \t]+)$")
        list(APPEND EMBEDDED "${CMAKE_MATCH_1}")
    endif()
endforeach()
# The simulator has no web server, so not the web page's icon, which Debian's source lacks.
list(REMOVE_ITEM EMBEDDED "src/images/favicon.png")
# What the firmware's build draws first (make_art.py), drawn here into generated/: each
# board's dog-ear, from art/dogear.5c at the sizes art/dogears gives.
find_program(NICKLE nickle REQUIRED)
set(GENERATED)
file(STRINGS "${FW}/art/dogears" DOGEARS REGEX "^[^#]")
foreach(line ${DOGEARS})
    separate_arguments(fields UNIX_COMMAND "${line}")
    list(GET fields 0 board)
    list(GET fields 1 size)
    list(GET fields 2 levels)
    set(out "${CMAKE_CURRENT_BINARY_DIR}/generated/dogear-${board}")
    add_custom_command(OUTPUT "${out}.bin"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated"
        COMMAND ${NICKLE} "${FW}/art/dogear.5c" ${size} ${levels} "${out}"
        DEPENDS "${FW}/art/dogear.5c" "${FW}/art/dogears"
        COMMENT "Drawing the ${board}'s dog-ear" VERBATIM)
    list(APPEND GENERATED "${out}.bin")
endforeach()
# The pictures (art.h), from art/logos.5c, run where it loads art/vignettes.5c, which loads
# art/cast.5c and art/logo.5c: the logo's, and the vignettes.
set(LOGOS)
foreach(logo name line-small line)
    list(APPEND LOGOS "${CMAKE_CURRENT_BINARY_DIR}/generated/logo-${logo}.art")
endforeach()
foreach(vignette transfer-left transfer-right transfer-x3 opening-left opening-right opening-x3
        indexing-left indexing-right indexing-x3 standby-left standby-right standby-x3
        off-left off-right off-x3 error-left error-right error-x3
        menu library settings notice hedgehog mole)
    list(APPEND LOGOS "${CMAKE_CURRENT_BINARY_DIR}/generated/vignette-${vignette}.art")
endforeach()
# The menus' titles' creatures, both boards' (art.cpp takes the board's)
foreach(creature squirrel hedgehog badger mole rabbit wren)
    foreach(mirrored "" "-mirrored")
        foreach(board diptyx x3)
            foreach(size small large)
                list(APPEND LOGOS "${CMAKE_CURRENT_BINARY_DIR}/generated/title-${creature}${mirrored}-${board}-${size}.art")
            endforeach()
        endforeach()
    endforeach()
endforeach()
add_custom_command(OUTPUT ${LOGOS}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated"
    COMMAND ${NICKLE} logos.5c "${CMAKE_CURRENT_BINARY_DIR}/generated"
    WORKING_DIRECTORY "${FW}/art"
    DEPENDS "${FW}/art/logos.5c" "${FW}/art/vignettes.5c" "${FW}/art/cast.5c" "${FW}/art/logo.5c"
    COMMENT "Drawing the logo's pictures and the vignettes" VERBATIM)
list(APPEND GENERATED ${LOGOS})
set(EMBEDDED_ASM "")
foreach(file ${EMBEDDED})
    get_filename_component(name "${file}" NAME)
    string(REGEX REPLACE "[.-]" "_" symbol "_binary_${name}")
    if(file MATCHES "^generated/")
        set(path "${CMAKE_CURRENT_BINARY_DIR}/${file}")
    else()
        set(path "${FW}/${file}")
    endif()
    string(APPEND EMBEDDED_ASM "\t.section .rodata\n\t.global ${symbol}_start\n\t.global ${symbol}_end\n"
        "${symbol}_start:\n\t.incbin \"${path}\"\n${symbol}_end:\n\t.byte 0\n")
endforeach()
if(WIN32)
    string(REPLACE ".section .rodata" ".section .rdata,\"dr\"" EMBEDDED_ASM "${EMBEDDED_ASM}")
else()
    # %progbits, as @ begins a comment in 32-bit ARM's assembly; every ELF target takes it.
    string(APPEND EMBEDDED_ASM "\t.section .note.GNU-stack,\"\",%progbits\n")
    # Built with -fcf-protection, the program is marked for control-flow protection only if
    # every object is, this one too: cet.h adds its note.
    string(PREPEND EMBEDDED_ASM "#if defined(__CET__)\n#include <cet.h>\n#endif\n")
endif()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/embedded.S" CONTENT "${EMBEDDED_ASM}")
if(NOT WIN32)
    # Assembled with the C sources' flags (a distribution's -fcf-protection among them), which
    # CMake gives only C.
    separate_arguments(EMBEDDED_FLAGS UNIX_COMMAND "${CMAKE_C_FLAGS}")
    set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/embedded.S" PROPERTIES COMPILE_OPTIONS "${EMBEDDED_FLAGS}")
endif()
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/embedded.S" PROPERTIES OBJECT_DEPENDS "${GENERATED}")

# The firmware's interface, books, notes, and settings; the hardware, radio, USB, and the
# card layer are the host's (host/).
set(FIRMWARE_SOURCES pageShowcase fileParser byteSource choiceBar orthography TxtParser
    bookMarkMenuHandler textEntry allocation CbzParser textSetter bookFontCache jsonReader
    softKeyboard ZipFile localTime hyphenator notificationHandler bidi styleHandler translation
    note miniCSS opds UIElements xmlTree tokenBound xmlScan reader outlineFont device imageHandler contentParser
    htmlParser noteEditor renderer fontHandler Epub bookHandler menuHandler buttons keyMap console catalog cachePool
    debugShow epd5in83b_V2 epdUc8279 edpif response displayList libraryCatalog art menuTitle bookRecord bookIndex pictureSizes chapterSheet compiledChapter stash pageStarts bookArray bidiStored floatQueue styleStack)
list(TRANSFORM FIRMWARE_SOURCES PREPEND "${FW}/src/")
list(TRANSFORM FIRMWARE_SOURCES APPEND ".cpp")

file(GLOB HOST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/host/*.cpp")
add_executable(duodecimo-simulator ${HOST_SOURCES} "${CMAKE_CURRENT_BINARY_DIR}/embedded.S" ${FIRMWARE_SOURCES}
    "${FW}/components/expat/lib/xcs.c" "${FW}/components/expat/lib/xmlparse.c"
    "${FW}/components/expat/lib/xmlrole.c" "${FW}/components/expat/lib/xmltok.c"
    "${FW}/lib/miniz/miniz_custom.c" "${FW}/lib/JPEGDEC-master/src/JPEGDEC.cpp"
    "${FW}/src/inflater.c" "${FW}/lib/png/PNGdec/src/PNGdec.cpp" "${FW}/lib/tjpgd3/src/tjpgd.c"
    "${FW}/lib/stb_image/src/stb_image.c" "${CMAKE_CURRENT_SOURCE_DIR}/../heap/multiHeap.cpp"
    "${FW}/components/tlsf/tlsf.c")
target_link_libraries(duodecimo-simulator PRIVATE sim-freetype sim-harfbuzz sim-settings)
# Its icon, drawn by art/logo.5c (run where it is, as the logo's pictures are) into
# logo/icons with the logo's other pictures: an SVG, PNGs at 16 to 512 px, and an .ico for
# Windows, where it is the program's first icon resource, which Explorer, the Start menu's
# shortcuts, and the uninstall entry show.
set(ICON_DIR "${CMAKE_CURRENT_BINARY_DIR}/logo/icons")
set(ICON_SIZES 16 24 32 48 64 128 256 512)
set(ICON_ICO "${ICON_DIR}/duodecimo-simulator.ico")
set(ICONS "${ICON_DIR}/duodecimo-simulator.svg" "${ICON_ICO}")
foreach(size ${ICON_SIZES})
    list(APPEND ICONS "${ICON_DIR}/duodecimo-simulator-${size}.png")
endforeach()
add_custom_command(OUTPUT ${ICONS}
    COMMAND ${NICKLE} logo.5c "${CMAKE_CURRENT_BINARY_DIR}/logo"
    WORKING_DIRECTORY "${FW}/art"
    DEPENDS "${FW}/art/logo.5c"
    COMMENT "Drawing the simulator's icon" VERBATIM)
add_custom_target(icons ALL DEPENDS ${ICONS})
if(WIN32)
    enable_language(RC)
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/icon.rc"
         CONTENT "1 ICON \"${ICON_ICO}\"\n")
    target_sources(duodecimo-simulator PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/icon.rc")
    set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/icon.rc" PROPERTIES OBJECT_DEPENDS "${ICON_ICO}")
endif()
# --tlsf: ESP-IDF's heap allocator (TLSF, BSD-3-Clause), from its PlatformIO install, so the
# simulator's free memory breaks up as the device's does. Not under the sanitizers, which
# replace malloc themselves, nor on Windows.
set(IDF_HEAP "$ENV{HOME}/.platformio/packages/framework-espidf/components/heap" CACHE PATH "ESP-IDF's heap component")
if(NOT WIN32 AND NOT SANITIZE AND EXISTS "${IDF_HEAP}/tlsf/tlsf.c")
    target_sources(duodecimo-simulator PRIVATE "${IDF_HEAP}/tlsf/tlsf.c" "${CMAKE_CURRENT_SOURCE_DIR}/../heap/tlsfHeap.cpp")
    target_compile_definitions(duodecimo-simulator PRIVATE HAVE_TLSF)
    target_include_directories(duodecimo-simulator PRIVATE "${IDF_HEAP}/tlsf" "${IDF_HEAP}/tlsf/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/../heap")
    target_link_libraries(duodecimo-simulator PRIVATE ${CMAKE_DL_LIBS})
else()
    # The pools' own TLSF (components/tlsf) finds its header there, without ESP-IDF's.
    target_include_directories(duodecimo-simulator PRIVATE "${FW}/components/tlsf/include")
endif()
if(SANITIZE)
    # The pools poison their free blocks (allocation.cpp), inside which TLSF keeps its lists.
    set_source_files_properties("${FW}/components/tlsf/tlsf.c" PROPERTIES COMPILE_OPTIONS "-fno-sanitize=address")
endif()
if(WIN32)
    # Everything but SDL3 linked in, so SDL3.dll is the only file beside the program.
    target_link_libraries(duodecimo-simulator PRIVATE winhttp ws2_32 iphlpapi -static)
    # A window program, so Windows opens no console for it; run from a command prompt, it
    # writes to that prompt's console (host/sim.cpp, attachConsole).
    set_target_properties(duodecimo-simulator PROPERTIES WIN32_EXECUTABLE TRUE)
else()
    target_link_libraries(duodecimo-simulator PRIVATE PkgConfig::CURL pthread)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_libraries(duodecimo-simulator PRIVATE PkgConfig::FONTCONFIG)
        # fontconfig brings the system's FreeType, which it calls; the firmware's own FreeType
        # and HarfBuzz, linked in, are not exported to take its place.
        target_link_options(duodecimo-simulator PRIVATE "-Wl,--exclude-libs,ALL")
    endif()
endif()
# The version shown on the splash and in the menu: given (a package's, built without git), or
# from git as the firmware takes it.
set(SIM_VERSION "" CACHE STRING "The version shown, if not git's")
if(NOT SIM_VERSION)
    execute_process(COMMAND git -C "${FW}" describe --tags --dirty OUTPUT_VARIABLE SIM_VERSION OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    # As the firmware forms it (its CMakeLists.txt): v1.2.0+keithp5-21-gabc is 1.2.0+keithp5+21.gabc.
    string(REGEX REPLACE "^v" "" SIM_VERSION "${SIM_VERSION}")
    string(REGEX REPLACE "-([0-9]+)-g" "+\\1.g" SIM_VERSION "${SIM_VERSION}")
    string(REPLACE "-dirty" ".dirty" SIM_VERSION "${SIM_VERSION}")
endif()
if(NOT SIM_VERSION)
    set(SIM_VERSION "unknown")
endif()
target_compile_definitions(duodecimo-simulator PRIVATE "SIM_VERSION=\"${SIM_VERSION}\"")
# The manual and the firmware's other assets, from its data/ folder unless --assets names one.
set(SIM_ASSETS "${FW}/data" CACHE PATH "The folder /assets is, by default")
get_filename_component(SIM_ASSETS "${SIM_ASSETS}" ABSOLUTE)
target_compile_definitions(duodecimo-simulator PRIVATE "SIM_ASSETS=\"${SIM_ASSETS}\"")
if(WIN32)
    # Expat takes Windows' rand_s as its entropy source there, whatever XML_POOR_ENTROPY says.
    target_sources(duodecimo-simulator PRIVATE "${FW}/components/expat/lib/random_rand_s.c")
    # JPEGDEC's source reads its header by its own folder, past windows/JPEGDEC.h.
    set_source_files_properties("${FW}/lib/JPEGDEC-master/src/JPEGDEC.cpp" PROPERTIES COMPILE_OPTIONS
        "-include;${CMAKE_CURRENT_SOURCE_DIR}/windows/jpegdec-source.h")
endif()
if(SDL3_FOUND)
    target_link_libraries(duodecimo-simulator PRIVATE SDL3::SDL3)
    target_compile_definitions(duodecimo-simulator PRIVATE HAVE_SDL3)
endif()
if(CJSON_FOUND)
    target_link_libraries(duodecimo-simulator PRIVATE PkgConfig::CJSON)
else()
    # The firmware's own cJSON, the registry's espressif/cjson in its managed components
    # (ESP-IDF 6 no longer carries one).
    set(IDF_JSON "${FW}/managed_components/espressif__cjson/cJSON"
        CACHE PATH "cJSON's sources, when the system has no libcjson")
    target_sources(duodecimo-simulator PRIVATE "${IDF_JSON}/cJSON.c")
    target_include_directories(duodecimo-simulator PRIVATE "${IDF_JSON}")
endif()
target_compile_options(duodecimo-simulator PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-include;${FW}/include/ZipFile.h>")
# Paths under /sdcard, /littlefs, and /assets are the host's folders (host/paths.cpp).
if(WIN32)
    # mkdir and stat are mapped by windows/compat.h; the rest by the linker, as on Linux.
    set(WRAPPED fopen open opendir remove unlink rename access rmdir)
else()
    # miniz seeks in books through its large-file branch (ftello64, fseeko64); the firmware
    # opens them itself (ZipFile, note.cpp), so no path reaches miniz on any system.
    set_source_files_properties("${FW}/lib/miniz/miniz_custom.c" PROPERTIES COMPILE_DEFINITIONS _LARGEFILE64_SOURCE)
    set(WRAPPED fopen fopen64 open opendir stat stat64 lstat mkdir remove unlink rename access rmdir truncate statvfs)
    # A card stream's reads, seeks, and flushes, as picolibc takes them (host/cardModel.cpp).
    list(APPEND WRAPPED fread fseek fseeko fseeko64 ftell ftello ftello64 rewind fflush)
endif()
foreach(call ${WRAPPED})
    target_link_options(duodecimo-simulator PRIVATE "-Wl,--wrap=${call}")
endforeach()

# The card's shared files (card.cmake): the sample book, from our edition as the tree carries
# it (the EPUB, or unpacked in the dfsg tree), and the translations' confirmed entries, made
# in the build's card folder whenever either changes.
find_package(Python3 COMPONENTS Interpreter)
find_program(MSGATTRIB msgattrib)
set(SAMPLES "${CMAKE_CURRENT_SOURCE_DIR}/../samples")
if(IS_DIRECTORY "${SAMPLES}/alice-first-edition-layout")
    set(SAMPLE_SOURCE "${SAMPLES}/alice-first-edition-layout")
    file(GLOB_RECURSE SAMPLE_FILES CONFIGURE_DEPENDS "${SAMPLE_SOURCE}/*")
else()
    set(SAMPLE_SOURCE "${SAMPLES}/alice-first-edition-layout.epub")
    set(SAMPLE_FILES "${SAMPLE_SOURCE}")
endif()
if(Python3_FOUND)
    file(GLOB TRANSLATIONS CONFIGURE_DEPENDS "${FW}/locale/*.po")
    set(CARD "${CMAKE_BINARY_DIR}/card")
    add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/card.stamp"
        COMMAND "${CMAKE_COMMAND}" "-DPYTHON=${Python3_EXECUTABLE}" "-DMSGATTRIB=${MSGATTRIB}"
            "-DSAMPLE=${SAMPLE_SOURCE}" "-DALICE=${SAMPLES}/alice.py" "-DLOCALE=${FW}/locale" "-DCARD=${CARD}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/card.cmake"
        COMMAND "${CMAKE_COMMAND}" -E touch "${CMAKE_BINARY_DIR}/card.stamp"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/card.cmake" "${SAMPLES}/alice.py" ${SAMPLE_FILES} ${TRANSLATIONS}
        COMMENT "Making the card's sample book and translations" VERBATIM)
    add_custom_target(card ALL DEPENDS "${CMAKE_BINARY_DIR}/card.stamp")
    if(NOT MSGATTRIB)
        message(STATUS "No msgattrib (gettext): the card has no translations")
    endif()
else()
    message(WARNING "No Python: the card has no sample book")
endif()

# Installed on Linux, as a package does: the program, its manual and the firmware's other
# assets in share/duodecimo-simulator/assets (where host/paths.cpp looks, beside the program's
# folder), its man page, its desktop entry, and its icon in the hicolor theme, as SVG and at
# each size drawn.
if(NOT WIN32)
    include(GNUInstallDirs)
    install(TARGETS duodecimo-simulator RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(FILES "${FW}/data/userManual.epub" "${FW}/data/firmwareVersion.epub"
            DESTINATION ${CMAKE_INSTALL_DATADIR}/duodecimo-simulator/assets)
    install(FILES duodecimo-simulator.1 DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
    install(FILES duodecimo-simulator.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES "${ICON_DIR}/duodecimo-simulator.svg" DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
    foreach(size ${ICON_SIZES})
        install(FILES "${ICON_DIR}/duodecimo-simulator-${size}.png"
                DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps
                RENAME duodecimo-simulator.png)
    endforeach()
    # The card's shared files, where host/paths.cpp looks for them beside the program.
    if(Python3_FOUND)
        install(DIRECTORY "${CMAKE_BINARY_DIR}/card/" DESTINATION ${CMAKE_INSTALL_DATADIR}/duodecimo-simulator/card)
    endif()
endif()

# The Windows installer (windows/installer.nsi): the program and the collections of the
# font-collections branch, its fonts folder named by COLLECTIONS. ninja installer.
if(WIN32 AND SDL3_MINGW)
    set(COLLECTIONS "" CACHE PATH "The font-collections branch's fonts folder, for the installer")
    find_program(MAKENSIS makensis)
    find_package(Python3 COMPONENTS Interpreter)
    if(COLLECTIONS AND MAKENSIS AND Python3_FOUND)
        execute_process(COMMAND git describe --tags --dirty WORKING_DIRECTORY "${FW}"
            OUTPUT_VARIABLE SIM_VERSION OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        string(REGEX REPLACE "^v" "" SIM_VERSION "${SIM_VERSION}")
        string(REGEX REPLACE "-([0-9]+)-g" "+\\1.g" SIM_VERSION "${SIM_VERSION}")
        string(REPLACE "-dirty" ".dirty" SIM_VERSION "${SIM_VERSION}")
        set(INSTALLER "${CMAKE_BINARY_DIR}/duodecimo-simulator-${SIM_VERSION}-setup.exe")
        add_custom_command(OUTPUT "${INSTALLER}"
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/windows/stage.py"
                --program "$<TARGET_FILE:duodecimo-simulator>" --sdl "${SDL3_MINGW}" --firmware "${FW}"
                --cjson "${IDF_JSON}" --collections "${COLLECTIONS}" --out "${CMAKE_BINARY_DIR}/stage"
            COMMAND "${MAKENSIS}" -V2 "-DSTAGE=${CMAKE_BINARY_DIR}/stage" "-DVERSION=${SIM_VERSION}"
                "-DICON=${ICON_ICO}" "-DOUTFILE=${INSTALLER}" "${CMAKE_CURRENT_SOURCE_DIR}/windows/installer.nsi"
            DEPENDS duodecimo-simulator "${CMAKE_CURRENT_SOURCE_DIR}/windows/stage.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/windows/installer.nsi" "${COLLECTIONS}/index.json"
                "${ICON_ICO}"
            COMMENT "Building ${INSTALLER}" VERBATIM)
        add_custom_target(installer DEPENDS "${INSTALLER}")
    endif()
endif()
