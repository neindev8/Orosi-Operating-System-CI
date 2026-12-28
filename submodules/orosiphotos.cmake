# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Leeway Open Software
# Orosi Photos source, pinned. The application lives in LeewayOpenSoftware/Orosi-Photos; the OS
# tree builds exactly the revision named here. Raise OROSIPHOTOS_RELEASE, OROSIPHOTOS_COMMIT and
# OROSIPHOTOS_SHA256 together with the orosiphotos line in feeds.conf.default, and nothing else.
#
# Source, first match wins:
#   1. OROSIPHOTOS_SOURCE: a checkout or an unpacked tree, used as is (development, offline work).
#   2. submodules/orosiphotos, created by "scripts/feeds update orosiphotos".
#   3. OROSIPHOTOS_PAYLOAD: a local copy of the release source tarball (air-gapped builds).
#   4. The release source tarball, downloaded once into payload-cache/ in the build directory and
#      reused while its SHA-256 matches. The hash is checked for 3 and 4.
# Sets OROSIPHOTOS_SOURCE_DIR.

include("${REACTOS_SOURCE_DIR}/submodules/payload-download.cmake")

set(OROSIPHOTOS_RELEASE "v0.2.0")
set(OROSIPHOTOS_COMMIT "75acfcde8e4959092e0098d18323f1178beeab8a")
set(OROSIPHOTOS_SHA256 "a96929663a75edebc05f7f2622106cadc37fba2685548e7ff96cc3516170cb92")
set(OROSIPHOTOS_SOURCE "" CACHE PATH "Orosi Photos source tree used instead of the pinned release tarball")
set(OROSIPHOTOS_PAYLOAD "" CACHE FILEPATH "Local copy of the pinned Orosi Photos source tarball, used instead of downloading it")

string(REGEX REPLACE "^v" "" _orosiphotos_version "${OROSIPHOTOS_RELEASE}")
set(_orosiphotos_asset "orosi-photos-${_orosiphotos_version}.tar.gz")
set(_orosiphotos_feed "${REACTOS_SOURCE_DIR}/submodules/orosiphotos")
set(_orosiphotos_missing "Orosi Photos source missing: set OROSIPHOTOS_SOURCE or OROSIPHOTOS_PAYLOAD, run scripts/feeds update orosiphotos, or configure with -DENABLE_OROSIPHOTOS=OFF")

if(OROSIPHOTOS_SOURCE)
    get_filename_component(OROSIPHOTOS_SOURCE_DIR "${OROSIPHOTOS_SOURCE}" ABSOLUTE)
    message(STATUS "Orosi Photos: source tree ${OROSIPHOTOS_SOURCE_DIR} (OROSIPHOTOS_SOURCE)")
elseif(EXISTS "${_orosiphotos_feed}/src/viewer.cpp")
    set(OROSIPHOTOS_SOURCE_DIR "${_orosiphotos_feed}")
    find_package(Git QUIET)
    if(GIT_FOUND)
        execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_orosiphotos_feed}" rev-parse HEAD
            OUTPUT_VARIABLE _orosiphotos_head OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(NOT _orosiphotos_head STREQUAL OROSIPHOTOS_COMMIT)
            message(WARNING "Orosi Photos: submodules/orosiphotos is at '${_orosiphotos_head}', not the pinned ${OROSIPHOTOS_COMMIT} (${OROSIPHOTOS_RELEASE})")
        endif()
    endif()
    message(STATUS "Orosi Photos: feed checkout ${OROSIPHOTOS_SOURCE_DIR}")
else()
    if(OROSIPHOTOS_PAYLOAD)
        get_filename_component(_orosiphotos_tarball "${OROSIPHOTOS_PAYLOAD}" ABSOLUTE)
        if(NOT EXISTS "${_orosiphotos_tarball}")
            message(FATAL_ERROR "Orosi Photos payload override does not exist: ${_orosiphotos_tarball}")
        endif()
    else()
        set(_orosiphotos_tarball "${CMAKE_BINARY_DIR}/payload-cache/${_orosiphotos_asset}")
        file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/payload-cache")
        libernt_download_payload(LeewayOpenSoftware/Orosi-Photos "${OROSIPHOTOS_RELEASE}" "${_orosiphotos_asset}"
            "${_orosiphotos_tarball}" "${OROSIPHOTOS_SHA256}" _orosiphotos_error)
        if(NOT _orosiphotos_error STREQUAL "")
            message(FATAL_ERROR "${_orosiphotos_missing}\nDownloading ${_orosiphotos_asset} failed: ${_orosiphotos_error}")
        endif()
    endif()
    file(SHA256 "${_orosiphotos_tarball}" _orosiphotos_hash)
    if(NOT _orosiphotos_hash STREQUAL OROSIPHOTOS_SHA256)
        message(FATAL_ERROR "Orosi Photos: ${_orosiphotos_tarball} has SHA-256 ${_orosiphotos_hash}, expected ${OROSIPHOTOS_SHA256}")
    endif()
    set(_orosiphotos_extract "${CMAKE_BINARY_DIR}/orosiphotos-source")
    set(_orosiphotos_stamp "${_orosiphotos_extract}/.payload-sha256")
    set(_orosiphotos_have "")
    if(EXISTS "${_orosiphotos_stamp}")
        file(READ "${_orosiphotos_stamp}" _orosiphotos_have)
    endif()
    if(NOT _orosiphotos_have STREQUAL _orosiphotos_hash)
        file(REMOVE_RECURSE "${_orosiphotos_extract}")
        file(ARCHIVE_EXTRACT INPUT "${_orosiphotos_tarball}" DESTINATION "${_orosiphotos_extract}")
        file(WRITE "${_orosiphotos_stamp}" "${_orosiphotos_hash}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_orosiphotos_tarball}")
    set(OROSIPHOTOS_SOURCE_DIR "${_orosiphotos_extract}/orosi-photos-${_orosiphotos_version}")
    message(STATUS "Orosi Photos: ${OROSIPHOTOS_RELEASE} from ${_orosiphotos_tarball}")
endif()

if(NOT EXISTS "${OROSIPHOTOS_SOURCE_DIR}/src/viewer.cpp")
    message(FATAL_ERROR "${_orosiphotos_missing}\n(${OROSIPHOTOS_SOURCE_DIR} has no src/viewer.cpp)")
endif()
