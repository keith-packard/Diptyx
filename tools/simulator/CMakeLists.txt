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
# The Diptyx interface on a computer: the firmware's menus, reader, notes, and settings,
# built for the host with SDL3 drawing the two panels and the keyboard standing in for the
# buttons, a folder standing in for the card. For translators, testing, and pictures.
cmake_minimum_required(VERSION 3.20)
project(diptyx-simulator C CXX ASM)

set(FW "${CMAKE_CURRENT_SOURCE_DIR}/../../firmware_source" CACHE PATH "The firmware's source folder")
option(SANITIZE "Build with AddressSanitizer and UBSan" OFF)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL3 IMPORTED_TARGET sdl3)
pkg_check_modules(CJSON IMPORTED_TARGET libcjson)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)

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
    "${CMAKE_CURRENT_SOURCE_DIR}/stubs" "${FW}/include" "${FW}/src"
    "${FW}/lib/tinyxml2_local" "${FW}/components/expat/lib" "${FW}/lib/miniz-2.2.0"
    "${FW}/lib/JPEGDEC-master/src" "${FW}/lib/png/PNGdec/src" "${FW}/lib/tjpgd3/src"
    "${FW}/lib/stb_image/src" "${FREETYPE}/include")
target_compile_definitions(sim-settings INTERFACE __LINUX__ DIPTYX_SIMULATOR NO_SIMD CFF_CONFIG_OPTION_OLD_ENGINE
    T1_CONFIG_OPTION_OLD_ENGINE "FT_CONFIG_MODULES_H=\"diptyx_ftmodule.h\"")
target_compile_options(sim-settings INTERFACE -g ${OPT} $<$<COMPILE_LANGUAGE:CXX>:-Wno-deprecated-declarations>)
target_link_options(sim-settings INTERFACE ${OPT})

set(FREETYPE_SOURCES base/ftbase.c base/ftinit.c base/ftsystem.c base/ftdebug.c base/ftbitmap.c
    base/ftglyph.c base/ftmm.c base/ftsynth.c base/ftbbox.c autofit/autofit.c truetype/truetype.c
    type1/type1.c cff/cff.c psaux/psaux.c pshinter/pshinter.c psnames/psnames.c sfnt/sfnt.c
    raster/raster.c smooth/smooth.c gzip/ftgzip.c)
list(TRANSFORM FREETYPE_SOURCES PREPEND "${FREETYPE}/src/")
add_library(sim-freetype STATIC ${FREETYPE_SOURCES})
target_compile_definitions(sim-freetype PRIVATE FT2_BUILD_LIBRARY)
target_link_libraries(sim-freetype PUBLIC sim-settings)

add_library(sim-harfbuzz STATIC "${FW}/components/harfbuzz/src/harfbuzz.cc")
target_include_directories(sim-harfbuzz PUBLIC "${FW}/components/harfbuzz/src" "${FW}/components/harfbuzz")
target_compile_definitions(sim-harfbuzz PUBLIC HB_TINY "HB_CONFIG_OVERRIDE_H=\"hb-diptyx-config.h\"")
target_link_libraries(sim-harfbuzz PUBLIC sim-settings)

# The files the firmware embeds, as the build embeds them: _binary_NAME_start and _end.
file(STRINGS "${FW}/platformio.ini" INI)
set(EMBEDDED)
foreach(line ${INI})
    if(line MATCHES "^[ \t]+(src/[^ \t]+)$")
        list(APPEND EMBEDDED "${CMAKE_MATCH_1}")
    endif()
endforeach()
set(EMBEDDED_ASM "")
foreach(file ${EMBEDDED})
    get_filename_component(name "${file}" NAME)
    string(REGEX REPLACE "[.-]" "_" symbol "_binary_${name}")
    string(APPEND EMBEDDED_ASM "\t.section .rodata\n\t.global ${symbol}_start\n\t.global ${symbol}_end\n"
        "${symbol}_start:\n\t.incbin \"${FW}/${file}\"\n${symbol}_end:\n\t.byte 0\n")
endforeach()
string(APPEND EMBEDDED_ASM "\t.section .note.GNU-stack,\"\",@progbits\n")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/embedded.S" CONTENT "${EMBEDDED_ASM}")

# The firmware's interface, books, notes, and settings; the hardware, radio, USB, and the
# card layer are the host's (host/).
set(FIRMWARE_SOURCES pageShowcase fileParser byteSource choiceBar orthography TxtParser
    bookMarkMenuHandler textEntry allocation CbzParser textSetter bookFontCache jsonReader
    softKeyboard ZipFile localTime hyphenator notificationHandler bidi styleHandler translation
    note miniCSS opds UIElements xmlTree reader outlineFont device imageHandler contentParser
    htmlParser noteEditor renderer fontHandler Epub bookHandler menuHandler buttons)
list(TRANSFORM FIRMWARE_SOURCES PREPEND "${FW}/src/")
list(TRANSFORM FIRMWARE_SOURCES APPEND ".cpp")
set(PNG_ZLIB adler32 crc32 zutil inftrees inffast inflate infback)
list(TRANSFORM PNG_ZLIB PREPEND "${FW}/lib/png/PNGdec/src/")
list(TRANSFORM PNG_ZLIB APPEND ".c")

file(GLOB HOST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/host/*.cpp")
add_executable(diptyx-simulator ${HOST_SOURCES} "${CMAKE_CURRENT_BINARY_DIR}/embedded.S" ${FIRMWARE_SOURCES}
    "${FW}/components/expat/lib/xmlparse.c" "${FW}/components/expat/lib/xmlrole.c" "${FW}/components/expat/lib/xmltok.c"
    "${FW}/lib/miniz-2.2.0/miniz_custom.c" "${FW}/lib/JPEGDEC-master/src/JPEGDEC.cpp"
    "${FW}/lib/png/PNGdec/src/PNGdec.cpp" ${PNG_ZLIB} "${FW}/lib/tjpgd3/src/tjpgd.c"
    "${FW}/lib/stb_image/src/stb_image.c")
target_link_libraries(diptyx-simulator PRIVATE sim-freetype sim-harfbuzz sim-settings PkgConfig::CURL pthread)
# The version shown on the splash and in the menu, from git as the firmware takes it.
execute_process(COMMAND git -C "${FW}" describe --tags --dirty OUTPUT_VARIABLE SIM_VERSION OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
# As the firmware forms it (its CMakeLists.txt): v1.2.0+keithp5-21-gabc is 1.2.0+keithp5+21.gabc.
string(REGEX REPLACE "^v" "" SIM_VERSION "${SIM_VERSION}")
string(REGEX REPLACE "-([0-9]+)-g" "+\\1.g" SIM_VERSION "${SIM_VERSION}")
string(REPLACE "-dirty" ".dirty" SIM_VERSION "${SIM_VERSION}")
if(NOT SIM_VERSION)
    set(SIM_VERSION "unknown")
endif()
target_compile_definitions(diptyx-simulator PRIVATE "SIM_VERSION=\"${SIM_VERSION}\"")
if(SDL3_FOUND)
    target_link_libraries(diptyx-simulator PRIVATE PkgConfig::SDL3)
    target_compile_definitions(diptyx-simulator PRIVATE HAVE_SDL3)
endif()
if(CJSON_FOUND)
    target_link_libraries(diptyx-simulator PRIVATE PkgConfig::CJSON)
else()
    set(IDF_JSON "$ENV{HOME}/.platformio/packages/framework-espidf@4.50505.0/components/json/cJSON")
    target_sources(diptyx-simulator PRIVATE "${IDF_JSON}/cJSON.c")
    target_include_directories(diptyx-simulator PRIVATE "${IDF_JSON}")
endif()
target_compile_options(diptyx-simulator PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-include;${FW}/include/ZipFile.h>")
# Paths under /sdcard, /littlefs, and /assets are the host's folders (host/paths.cpp).
foreach(call fopen open opendir stat lstat mkdir remove unlink rename access rmdir truncate statvfs)
    target_link_options(diptyx-simulator PRIVATE "-Wl,--wrap=${call}")
endforeach()
