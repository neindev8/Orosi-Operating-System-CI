# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Leeway Open Software
# Orosi-Mesa WGL ICD: orosi_mesa_wgl.dll, upstream Mesa built with the LevBE toolchain from
# LeewayOpenSoftware/Orosi-Mesa branch orosi/26.3 (source commit 27d7c3f511a332555517113d129e14bb92dcc218 =
# upstream mesa-26.3.1 + two Orosi changes + the orosi/ build recipe; release wgl-26.3.1-2), llvmpipe + softpipe, static LLVM.
# Registered as the MSOGL software OpenGL driver in place of the mesa_gallium.dll feed build; hardware ICD
# discovery keeps priority. The Lavapipe Vulkan payload (ENABLE_MESA_LLVMPIPE) is independent of this ICD.
# On amd64 with WoW64 the i386 payload provides the 32-bit ICD in SysWOW64 (Wow6432Node registration).

if(NOT ARCH MATCHES "^(amd64|i386)$")
    message(FATAL_ERROR "The Orosi-Mesa payload exists for amd64 and i386 only.")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/payload-download.cmake")

set(OROSI_MESA_PAYLOAD_VERSION "26.3.1-2")
set(OROSI_MESA_PAYLOAD_RELEASE "wgl-${OROSI_MESA_PAYLOAD_VERSION}")
set(OROSI_MESA_PAYLOAD_SHA256_amd64 "0b74ff8da9e4d3510f8befccd17a7224a400e53b5f7f51d69d258df3b764292c")
set(OROSI_MESA_PAYLOAD_SHA256_i386 "05e1b8b7693120f64c09e7fb2d7eb52f64301de749fb6e640ea6fec30fbb25b1")
set(OROSI_MESA_PAYLOAD "" CACHE FILEPATH "Local Orosi-Mesa payload .zip for the native architecture, used instead of downloading the release asset")
set(OROSI_MESA_PAYLOAD_I386 "" CACHE FILEPATH "Local i386 Orosi-Mesa payload .zip for the WoW64 ICD on amd64, used instead of downloading the release asset")

set(_orosi_mesa_licenses MESA-LICENSE.rst LLVM-LICENSE.txt LIBCXX-LICENSE.txt MINGW-W64-COPYING.txt BUILD.txt)

# Fetch (or take the local override), verify, extract and validate one architecture's payload.
# Sets <out_var> to the extraction directory.
function(_orosi_mesa_payload _arch _local_zip _out_var)
    set(_payload_name "orosi-mesa-wgl-${OROSI_MESA_PAYLOAD_VERSION}-${_arch}.zip")
    set(_payload_dir "${CMAKE_CURRENT_BINARY_DIR}/orosi-mesa-payload")
    set(_payload_extract "${_payload_dir}/${OROSI_MESA_PAYLOAD_RELEASE}-${_arch}")
    file(MAKE_DIRECTORY "${_payload_dir}")
    if(_local_zip)
        get_filename_component(_payload_zip "${_local_zip}" ABSOLUTE)
        if(NOT EXISTS "${_payload_zip}")
            message(FATAL_ERROR "Orosi-Mesa payload override does not exist: ${_payload_zip}")
        endif()
    else()
        set(_payload_hash "${OROSI_MESA_PAYLOAD_SHA256_${_arch}}")
        if(NOT _payload_hash)
            message(FATAL_ERROR "No published Orosi-Mesa payload for ${_arch} release ${OROSI_MESA_PAYLOAD_RELEASE}")
        endif()
        set(_payload_zip "${_payload_dir}/${_payload_name}")
        libernt_download_payload(LeewayOpenSoftware/Orosi-Mesa "${OROSI_MESA_PAYLOAD_RELEASE}" "${_payload_name}"
            "${_payload_zip}" "${_payload_hash}" _payload_error)
        if(NOT _payload_error STREQUAL "")
            message(FATAL_ERROR "Downloading the Orosi-Mesa ${_arch} payload failed: ${_payload_error}")
        endif()
    endif()
    file(SHA256 "${_payload_zip}" _payload_zip_hash)
    set(_payload_stamp "${_payload_extract}/.payload-sha256")
    set(_payload_extracted_hash "")
    if(EXISTS "${_payload_stamp}")
        file(READ "${_payload_stamp}" _payload_extracted_hash)
    endif()
    if(NOT _payload_extracted_hash STREQUAL _payload_zip_hash)
        file(REMOVE_RECURSE "${_payload_extract}")
        file(ARCHIVE_EXTRACT INPUT "${_payload_zip}" DESTINATION "${_payload_extract}")
        file(WRITE "${_payload_stamp}" "${_payload_zip_hash}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_payload_zip}")
    if(NOT EXISTS "${_payload_extract}/system32/orosi_mesa_wgl.dll")
        message(FATAL_ERROR "The Orosi-Mesa ${_arch} payload lacks system32/orosi_mesa_wgl.dll")
    endif()
    foreach(_license ${_orosi_mesa_licenses})
        if(NOT EXISTS "${_payload_extract}/3rdParty/orosi-mesa/${_license}")
            message(FATAL_ERROR "The Orosi-Mesa ${_arch} payload lacks 3rdParty/orosi-mesa/${_license}")
        endif()
    endforeach()
    message(STATUS "Orosi-Mesa: WGL ICD orosi_mesa_wgl.dll ${OROSI_MESA_PAYLOAD_RELEASE} for ${_arch} from ${_payload_zip}")
    set(${_out_var} "${_payload_extract}" PARENT_SCOPE)
endfunction()

# Native ICD: system32 + licences + MSOGL registration.
_orosi_mesa_payload("${ARCH}" "${OROSI_MESA_PAYLOAD}" _orosi_mesa_native)
set(_orosi_mesa_dll "${_orosi_mesa_native}/system32/orosi_mesa_wgl.dll")
foreach(_license ${_orosi_mesa_licenses})
    add_cd_file(FILE "${_orosi_mesa_native}/3rdParty/orosi-mesa/${_license}" DESTINATION reactos/3rdParty/orosi-mesa FOR all)
endforeach()
add_cd_file(FILE "${_orosi_mesa_dll}" DESTINATION reactos/system32 FOR all)
add_optional_registry_inf(INF "${CMAKE_CURRENT_LIST_DIR}/orosi-mesa.inf" REQUIRES "${_orosi_mesa_dll}")
set_property(GLOBAL APPEND PROPERTY CI_SYSTEM_FILES "${_orosi_mesa_dll}")

# WoW64: the 32-bit opengl32 resolves its ICD from SysWOW64 and the Wow6432Node key (wow64.cmake does the same
# for mesa_gallium when that target exists; with this ICD it does not, so the i386 payload takes its place).
if(ARCH STREQUAL "amd64" AND ENABLE_WOW64)
    _orosi_mesa_payload(i386 "${OROSI_MESA_PAYLOAD_I386}" _orosi_mesa_wow64)
    set(_orosi_mesa_wow64_dll "${_orosi_mesa_wow64}/system32/orosi_mesa_wgl.dll")
    add_cd_file(FILE "${_orosi_mesa_wow64_dll}" DESTINATION reactos/SysWOW64 FOR all)
    add_optional_registry_inf(INF "${CMAKE_CURRENT_LIST_DIR}/orosi-mesa-wow64.inf" REQUIRES "${_orosi_mesa_wow64_dll}")
    set_property(GLOBAL APPEND PROPERTY CI_SYSTEM_FILES "${_orosi_mesa_wow64_dll}")
endif()
