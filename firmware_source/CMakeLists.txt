cmake_minimum_required(VERSION 3.16.0)
# The firmware version names the upstream release the source is based on, then this
# firmware's release, so both are known, ordered as Debian orders versions: a release of
# this firmware is tagged after its upstream release (v1.2.0+keithp1, v1.2.0+keithp2, ...),
# a build after it adds the commits since and the commit, from git describe
# ("1.2.0+keithp1+3.gabc1234", with ".dirty" when the tree was modified), and one before
# the first is release 0 ("1.2.0+keithp0+46.g5a7f0c7"). Each sorts after its upstream
# release and the releases before it, and before the next. The commit is one at
# github.com/keith-packard/Diptyx. Without git, the version is the upstream release's.
execute_process(COMMAND git describe --tags --dirty --match "v[0-9]*"
                WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
                OUTPUT_VARIABLE PROJECT_VER OUTPUT_STRIP_TRAILING_WHITESPACE
                RESULT_VARIABLE describeFailed ERROR_QUIET)
if(describeFailed OR NOT PROJECT_VER)
    set(PROJECT_VER "1.2.0")
endif()
string(REGEX REPLACE "^v" "" PROJECT_VER "${PROJECT_VER}")
if(NOT PROJECT_VER MATCHES "\\+keithp")
    string(REGEX REPLACE "^([0-9.]+)" "\\1+keithp0" PROJECT_VER "${PROJECT_VER}")
endif()
string(REGEX REPLACE "-([0-9]+)-g([0-9a-f]+)" "+\\1.g\\2" PROJECT_VER "${PROJECT_VER}")
string(REGEX REPLACE "-dirty$" ".dirty" PROJECT_VER "${PROJECT_VER}")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
get_filename_component(configName "${CMAKE_BINARY_DIR}" NAME)
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_SOURCE_DIR}/.pio/libdeps/${configName}/esp_littlefs")

# The X3's C3 has no USB OTG, for TinyUSB.
if(IDF_TARGET STREQUAL "esp32c3")
    list(APPEND EXCLUDE_COMPONENTS esp_tinyusb)
endif()

project(ereader)