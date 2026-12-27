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

# Host build of the firmware's book layout (EpubParser::indexChapters and the HTML, CSS,
# font, and image code under it), for paginating, drawing, and timing a library of books on a
# computer, under AddressSanitizer and UBSan unless -DSANITIZE=OFF.
#
#   cmake -B build && cmake --build build              # layout-check, with the sanitizers
#   cmake -B build-fast -DSANITIZE=OFF && cmake --build build-fast   # -O2, for timing
#   -DPROFILE=ON   the firmware's profiling spans, for --read's PROFILE lines
#   -DFW=PATH      another checkout's firmware_source (default: this one's)
cmake_minimum_required(VERSION 3.20)
project(layout-check C CXX ASM)

set(FW "${CMAKE_CURRENT_SOURCE_DIR}/../../firmware_source" CACHE PATH "The firmware's source folder")
option(SANITIZE "Build with AddressSanitizer and UBSan" ON)
option(PROFILE "Build with the firmware's profiling spans (DIPTYX_PROFILE)" OFF)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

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

# The firmware's headers are copied into the build folder, all but those replaced by stand-ins
# in stubs/, so that their quoted includes find the stand-ins rather than the originals beside
# them.
set(INCLUDE_COPY "${CMAKE_CURRENT_BINARY_DIR}/firmware-include")
file(GLOB FIRMWARE_HEADERS CONFIGURE_DEPENDS "${FW}/include/*.h")
file(GLOB STUB_HEADERS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/stubs/*.h")
set(STUBBED)
foreach(stub ${STUB_HEADERS})
    get_filename_component(name "${stub}" NAME)
    list(APPEND STUBBED "${name}")
endforeach()
set(COPIED_HEADERS)
foreach(header ${FIRMWARE_HEADERS})
    get_filename_component(name "${header}" NAME)
    if(NOT name IN_LIST STUBBED)
        add_custom_command(OUTPUT "${INCLUDE_COPY}/${name}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${header}" "${INCLUDE_COPY}/${name}"
            DEPENDS "${header}")
        list(APPEND COPIED_HEADERS "${INCLUDE_COPY}/${name}")
    endif()
endforeach()
add_custom_target(firmware-headers DEPENDS ${COPIED_HEADERS})

# Settings for everything built here: the firmware's library include paths, and the
# definitions the firmware builds them with. JPEGDEC takes the host for Linux and, without
# NO_SIMD, uses SSE where the device uses its own SIMD code or plain C; the plain C is the
# closer match.
add_library(host-settings INTERFACE)
target_include_directories(host-settings INTERFACE
    "${INCLUDE_COPY}" "${CMAKE_CURRENT_SOURCE_DIR}/stubs" "${CMAKE_CURRENT_SOURCE_DIR}/../heap/include"
    "${FW}/lib/tinyxml2_local" "${FW}/components/expat/lib" "${FW}/lib/miniz"
    "${FW}/lib/JPEGDEC-master/src" "${FW}/lib/png/PNGdec/src" "${FW}/lib/tjpgd3/src"
    "${FW}/lib/stb_image/src" "${FREETYPE}/include")
target_compile_definitions(host-settings INTERFACE __LINUX__ NO_SIMD CFF_CONFIG_OPTION_OLD_ENGINE
    T1_CONFIG_OPTION_OLD_ENGINE "FT_CONFIG_MODULES_H=\"diptyx_ftmodule.h\""
    $<$<BOOL:${PROFILE}>:DIPTYX_PROFILE>)
target_compile_options(host-settings INTERFACE -g ${OPT}
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-deprecated-declarations>)
target_link_options(host-settings INTERFACE ${OPT})

# FreeType, from the firmware's component, with its module list and engine options: the
# files its CMake build compiles for those modules. font-check shares it.
set(FREETYPE_SOURCES base/ftbase.c base/ftinit.c base/ftsystem.c base/ftdebug.c base/ftbitmap.c
    base/ftglyph.c base/ftmm.c base/ftsynth.c base/ftbbox.c autofit/autofit.c truetype/truetype.c
    type1/type1.c cff/cff.c psaux/psaux.c pshinter/pshinter.c psnames/psnames.c sfnt/sfnt.c
    raster/raster.c smooth/smooth.c gzip/ftgzip.c)
list(TRANSFORM FREETYPE_SOURCES PREPEND "${FREETYPE}/src/")
add_library(diptyx-freetype STATIC ${FREETYPE_SOURCES})
target_compile_definitions(diptyx-freetype PRIVATE FT2_BUILD_LIBRARY)
target_link_libraries(diptyx-freetype PUBLIC host-settings)
add_dependencies(diptyx-freetype firmware-headers)

# Sources with functions taken out or kept (extract.py): the renderer without the panel and
# the status line's battery, fileParser.cpp without createFileParser (which would bring in the
# plain text and comic parsers), and the few functions of Book and Device the layout needs.
# HarfBuzz, configured as the firmware's component configures it.
if(EXISTS "${FW}/components/harfbuzz/src/harfbuzz.cc")
    # Where hb-diptyx.cc is, it compiles HarfBuzz itself.
    if(EXISTS "${FW}/components/harfbuzz/hb-diptyx.cc")
        add_library(diptyx-harfbuzz STATIC "${FW}/components/harfbuzz/hb-diptyx.cc")
    else()
        add_library(diptyx-harfbuzz STATIC "${FW}/components/harfbuzz/src/harfbuzz.cc")
    endif()
    target_include_directories(diptyx-harfbuzz PUBLIC "${FW}/components/harfbuzz/src" "${FW}/components/harfbuzz")
    target_compile_definitions(diptyx-harfbuzz PUBLIC HB_TINY "HB_CONFIG_OVERRIDE_H=\"hb-diptyx-config.h\"")
    target_link_libraries(diptyx-harfbuzz PUBLIC host-settings)
    set(HARFBUZZ diptyx-harfbuzz)
endif()

set(EXTRACTED)
function(extract output source)
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${output}"
        COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/extract.py" "${source}"
                "${CMAKE_CURRENT_BINARY_DIR}/${output}" ${ARGN}
        DEPENDS "${source}" "${CMAKE_CURRENT_SOURCE_DIR}/extract.py")
    set(EXTRACTED ${EXTRACTED} "${CMAKE_CURRENT_BINARY_DIR}/${output}" PARENT_SCOPE)
endfunction()
extract(renderer.cpp "${FW}/src/renderer.cpp" --drop Renderer::init Renderer::drawScreen
    Renderer::drawClearScreen Renderer::deepSleep Renderer::drawScreenPartial Renderer::drawBattery
    Renderer::drawBitmap Renderer::drawInset drawEngravingRow)
extract(fileParser.cpp "${FW}/src/fileParser.cpp" --drop createFileParser)
extract(book.cpp "${FW}/src/bookHandler.cpp" --keep Book::Book Book::~Book Book::getCurrentRenderSettings
    Book::matchesRenderSettings --include device.h bookHandler.h)
extract(deviceFont.cpp "${FW}/src/device.cpp" --keep Device::loadFont --include device.h)

# The fonts and hyphenation patterns the firmware embeds, under the symbol names ESP-IDF's
# embed_files gives them (from each file's name).
set(EMBEDDED fonts/Vera.ttf fonts/VeraBd.ttf fonts/VeraIt.ttf fonts/VeraBI.ttf fonts/VeraMono.ttf
    fonts/VeraMoBd.ttf fonts/VeraMoIt.ttf fonts/VeraMoBI.ttf fonts/VeraSe.ttf fonts/VeraSeBd.ttf
    fonts/DejaVuSeIt.ttf fonts/DejaVuSeBI.ttf fonts/ui-icons.ttf fonts/unifont-ui.otb
    hyphenation/en-us.hyph hyphenation/en-gb.hyph)
set(EMBEDDED_ASM "")
set(EMBEDDED_FILES)
foreach(file ${EMBEDDED})
    get_filename_component(name "${file}" NAME)
    string(REGEX REPLACE "[.-]" "_" symbol "_binary_${name}")
    string(APPEND EMBEDDED_ASM "\t.section .rodata\n\t.global ${symbol}_start\n\t.global ${symbol}_end\n"
        "${symbol}_start:\n\t.incbin \"${FW}/src/${file}\"\n${symbol}_end:\n\t.byte 0\n")
    list(APPEND EMBEDDED_FILES "${FW}/src/${file}")
endforeach()
string(APPEND EMBEDDED_ASM "\t.section .note.GNU-stack,\"\",@progbits\n")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/embedded.S" CONTENT "${EMBEDDED_ASM}")
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/embedded.S" PROPERTIES OBJECT_DEPENDS "${EMBEDDED_FILES}")

# The firmware's sources, compiled as they are; XML through Expat under xmlTree.cpp, or
# TinyXML-2 in firmware from before it.
set(FIRMWARE_SOURCES Epub.cpp ZipFile.cpp htmlParser.cpp contentParser.cpp styleHandler.cpp miniCSS.cpp
    fontHandler.cpp outlineFont.cpp imageHandler.cpp bookFontCache.cpp hyphenator.cpp)
foreach(optional allocation.cpp byteSource.cpp xmlTree.cpp bidi.cpp orthography.cpp translation.cpp textSetter.cpp bookIndex.cpp pictureSizes.cpp chapterSheet.cpp compiledChapter.cpp stash.cpp pageStarts.cpp)
    if(EXISTS "${FW}/src/${optional}")
        list(APPEND FIRMWARE_SOURCES ${optional})
    endif()
endforeach()
list(TRANSFORM FIRMWARE_SOURCES PREPEND "${FW}/src/")
if(EXISTS "${FW}/src/xmlTree.cpp")
    set(XML_SOURCES "${FW}/components/expat/lib/xmlparse.c" "${FW}/components/expat/lib/xmlrole.c"
        "${FW}/components/expat/lib/xmltok.c")
else()
    set(XML_SOURCES "${FW}/lib/tinyxml2_local/tinyxml2.cpp")
endif()
# ESP-IDF's own heap allocator (TLSF, BSD-3-Clause), for --tlsf: from the ESP-IDF PlatformIO
# installs, or IDF_PATH; left out under the sanitizers, which replace malloc themselves.
set(IDF_HEAP "$ENV{HOME}/.platformio/packages/framework-espidf/components/heap" CACHE PATH "ESP-IDF's heap component")
if(NOT SANITIZE AND EXISTS "${IDF_HEAP}/tlsf/tlsf.c")
    set(TLSF_SOURCES "${IDF_HEAP}/tlsf/tlsf.c" "${CMAKE_CURRENT_SOURCE_DIR}/../heap/tlsfHeap.cpp")
endif()

add_executable(layout-check main.cpp host.cpp "${CMAKE_CURRENT_BINARY_DIR}/embedded.S"
    ${FIRMWARE_SOURCES} ${EXTRACTED} ${XML_SOURCES}
    "${FW}/lib/miniz/miniz_custom.c" "${FW}/lib/JPEGDEC-master/src/JPEGDEC.cpp"
    "${FW}/src/inflater.c" "${FW}/lib/png/PNGdec/src/PNGdec.cpp" "${FW}/lib/tjpgd3/src/tjpgd.c"
    "${FW}/lib/stb_image/src/stb_image.c" "${CMAKE_CURRENT_SOURCE_DIR}/../heap/multiHeap.cpp" ${TLSF_SOURCES})
if(EXISTS "${FW}/components/tlsf/tlsf.c")
    target_sources(layout-check PRIVATE "${FW}/components/tlsf/tlsf.c")
endif()
if(TLSF_SOURCES)
    target_compile_definitions(layout-check PRIVATE HAVE_TLSF)
    target_include_directories(layout-check PRIVATE "${IDF_HEAP}/tlsf" "${IDF_HEAP}/tlsf/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/../heap")
    target_link_libraries(layout-check PRIVATE ${CMAKE_DL_LIBS})
endif()
target_link_libraries(layout-check PRIVATE diptyx-freetype ${HARFBUZZ} host-settings)
target_compile_options(layout-check PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-include;${INCLUDE_COPY}/ZipFile.h>")
add_dependencies(layout-check firmware-headers)
# Paths under /sdcard (and /littlefs) are mapped to the folders given on the command line.
foreach(call fopen open opendir stat lstat mkdir remove unlink rename access rmdir fread fwrite fseek fseeko64 fclose)
    target_link_options(layout-check PRIVATE "-Wl,--wrap=${call}")
endforeach()

# bidi-check runs Unicode's conformance tests of the bidirectional algorithm against the
# firmware's (bidi-check DIR, DIR holding BidiTest.txt and BidiCharacterTest.txt).
if(EXISTS "${FW}/src/bidi.cpp")
    add_executable(bidi-check bidi-check.cpp "${FW}/src/bidi.cpp")
    target_include_directories(bidi-check PRIVATE "${FW}/include" "${FW}/src")
    target_compile_options(bidi-check PRIVATE -g ${OPT})
    target_link_options(bidi-check PRIVATE ${OPT})
endif()

# font-check measures how evenly fonts' hinted glyphs are spaced, through the same FreeType.
add_executable(font-check font-check.c)
target_link_libraries(font-check PRIVATE diptyx-freetype m)
