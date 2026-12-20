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

# The card's shared files, which the simulator reads as if on each user's card (installed in
# share/duodecimo-simulator/card): the sample book, made from our edition by alice.py, and the
# interface's translations, each with only the entries a speaker has confirmed (one with none
# is left out, and so are the pseudo-locales, which are for testing).
#
#   cmake -DPYTHON=python3 -DMSGATTRIB=msgattrib -DSAMPLE=SOURCE -DALICE=alice.py
#         -DLOCALE=firmware_source/locale -DCARD=OUT -P card.cmake
#
# SAMPLE is the edition as an EPUB (in keithp) or unpacked (as the dfsg tree carries it);
# without MSGATTRIB (gettext's), the card has no translations.

set(SAMPLE_NAME "Alice's Adventures in Wonderland - Lewis Carroll.epub")
file(REMOVE_RECURSE "${CARD}")
file(MAKE_DIRECTORY "${CARD}/Samples")
execute_process(COMMAND "${PYTHON}" "${ALICE}" "${SAMPLE}" "${CARD}/Samples/${SAMPLE_NAME}"
                COMMAND_ERROR_IS_FATAL ANY)
if(MSGATTRIB)
    file(GLOB translations "${LOCALE}/*.po")
    foreach(po IN LISTS translations)
        get_filename_component(tag "${po}" NAME_WE)
        if(tag STREQUAL "en-XA" OR tag STREQUAL "ar-XB")
            continue()
        endif()
        file(MAKE_DIRECTORY "${CARD}/locale")
        execute_process(COMMAND "${MSGATTRIB}" --translated --no-fuzzy --no-wrap --sort-output
                                "${po}" -o "${CARD}/locale/${tag}.po"
                        COMMAND_ERROR_IS_FATAL ANY)
        # With nothing to keep, msgattrib writes no file.
        set(confirmed "")
        if(EXISTS "${CARD}/locale/${tag}.po")
            file(STRINGS "${CARD}/locale/${tag}.po" confirmed REGEX "^msgid \"[^\"]")
        endif()
        if(NOT confirmed)
            file(REMOVE "${CARD}/locale/${tag}.po")
        endif()
    endforeach()
    file(GLOB kept "${CARD}/locale/*")
    if(NOT kept)
        file(REMOVE_RECURSE "${CARD}/locale")
    endif()
endif()
