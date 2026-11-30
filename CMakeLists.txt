cmake_minimum_required(VERSION 3.22)

project(VikiCAD
    VERSION 0.2.0
    DESCRIPTION "2D drafting / 3D solid CAD for Linux"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(VIKICAD_BUILD_GUI   "Build the vikicad GUI application" ON)
option(VIKICAD_BUILD_CLI   "Build the vikicad-cli headless tool" ON)
option(VIKICAD_BUILD_TESTS "Build the test suite" ON)

# --- Version identity -------------------------------------------------------
# ONE source of truth: the `project(VikiCAD VERSION …)` line above. It is stamped
# into the binaries through a generated header (core/VersionInfo.h) instead of a
# hand-typed constant: `vikicad-cli --version` used to answer "0.1.0" while this
# file declared 0.2.0, so the flag proved nothing about the build in hand.
# The short commit SHA rides along, which makes a binary name the source it was
# compiled from ("unknown" outside a git checkout — a release tarball, say).
set(VIKICAD_VERSION "${PROJECT_VERSION}")
set(VIKICAD_GIT_SHA "unknown")
find_package(Git QUIET)
if(GIT_FOUND AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git")
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --short=7 HEAD
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE _vikicad_sha OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET RESULT_VARIABLE _vikicad_rc)
    if(_vikicad_rc EQUAL 0 AND _vikicad_sha MATCHES "^[0-9a-f]+$")
        set(VIKICAD_GIT_SHA "${_vikicad_sha}")
    endif()
endif()

configure_file(core/VersionInfo.h.in
    "${CMAKE_BINARY_DIR}/generated/vikicad/VersionInfo.h" @ONLY)
message(STATUS "VikiCAD version identity: ${VIKICAD_VERSION} (${VIKICAD_GIT_SHA})")

# A new commit (pull, checkout, branch switch) must re-stamp that header, or a
# fresh build would name the source of an older commit. Watching the LOCAL ref is
# enough — `git fetch` moves refs/remotes/* without changing what we compiled —
# and it keeps `ninja -n` honest: nothing is pending while the ref stands still.
if(IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/.git")
    set(_vikicad_git_stamps "${CMAKE_CURRENT_SOURCE_DIR}/.git/HEAD")
    if(EXISTS "${_vikicad_git_stamps}")
        file(READ "${_vikicad_git_stamps}" _vikicad_head)
        if(_vikicad_head MATCHES "^ref: (refs/heads/[^\n]+)")
            set(_vikicad_ref "${CMAKE_CURRENT_SOURCE_DIR}/.git/${CMAKE_MATCH_1}")
            if(EXISTS "${_vikicad_ref}")
                list(APPEND _vikicad_git_stamps "${_vikicad_ref}")
            endif()
        endif()
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_vikicad_git_stamps})
endif()


list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(VikiWarnings)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network)
find_package(OpenCASCADE REQUIRED)

set(CMAKE_AUTOMOC ON)

# libdxfrw is vendored; tolerate its absence until the sources land so the
# skeleton builds offline. DXF I/O is compiled out when missing.
set(VIKICAD_HAS_DXF OFF)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libdxfrw/src")
    add_subdirectory(third_party/libdxfrw)
    set(VIKICAD_HAS_DXF ON)
else()
    message(WARNING "third_party/libdxfrw/src not found — building without DXF support")
endif()

# cgltf is only an INDEPENDENT reader for the GLB round-trip tests; the
# GLB exporter itself has no third-party dependency, so a missing folder
# only drops those tests.
set(VIKICAD_HAS_CGLTF OFF)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/cgltf/cgltf.h")
    add_subdirectory(third_party/cgltf)
    set(VIKICAD_HAS_CGLTF ON)
else()
    message(WARNING "third_party/cgltf not found — GLB round-trip tests disabled")
endif()

add_subdirectory(core)
add_subdirectory(offscreen)
add_subdirectory(tools)

if(VIKICAD_BUILD_GUI)
    find_package(Qt6 REQUIRED COMPONENTS Widgets)
    add_subdirectory(gui)
endif()

if(VIKICAD_BUILD_CLI)
    add_subdirectory(cli)
endif()

if(VIKICAD_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# --- Installation -----------------------------------------------------------
include(GNUInstallDirs)

if(VIKICAD_BUILD_GUI)
    install(TARGETS vikicad
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
    install(FILES packaging/vikicad.desktop
        DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
    install(FILES packaging/vikicad.svg
        DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps")
    install(FILES packaging/vikicad.xml
        DESTINATION "${CMAKE_INSTALL_DATADIR}/mime/packages")
endif()

if(VIKICAD_BUILD_CLI)
    install(TARGETS vikicad-cli
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
