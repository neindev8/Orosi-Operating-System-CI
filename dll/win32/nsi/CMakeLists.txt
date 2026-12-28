spec2def(nsi.dll nsi.spec ADD_IMPORTLIB)

include_directories(${REACTOS_SOURCE_DIR}/sdk/lib/tdilib)

add_library(nsi MODULE
    nsi.c
    nsi_reactos.c
    ${CMAKE_CURRENT_BINARY_DIR}/nsi_stubs.c
    ${CMAKE_CURRENT_BINARY_DIR}/nsi.def)

set_module_type(nsi win32dll)
target_link_libraries(nsi iphlpapi_native uuid wine tdilib)
# NsiSetAllParameters: the argument checks and the request layout (nsi-rs), no_std Rust, no heap,
# panic-free (FORBID_PANIC). Same options and defaults as the NSI write path in netio and tcpip
# (amd64 by default, i386 with -DLIBERNT_ENABLE_LRM_RS=ON, -DLIBERNT_NETIO_RUST decides alone);
# without it NsiSetAllParameters returns ERROR_NOT_SUPPORTED.
if(DEFINED LIBERNT_NETIO_RUST)
    set(_nsi_rust ${LIBERNT_NETIO_RUST})
elseif(DEFINED LIBERNT_ENABLE_LRM_RS)
    set(_nsi_rust ${LIBERNT_ENABLE_LRM_RS})
elseif(ARCH STREQUAL "amd64")
    set(_nsi_rust ON)
else()
    set(_nsi_rust OFF)
endif()
if(NOT (ARCH STREQUAL "amd64" OR ARCH STREQUAL "i386"))
    set(_nsi_rust OFF)
endif()
if(_nsi_rust)
    add_rust_staticlib(nsi_um_rs
        MANIFEST_DIR ${CMAKE_CURRENT_SOURCE_DIR}/nsi-rs
        CRATE nsi_um
        FORBID_PANIC
        USERMODE
        ALLOWED_EXTERNS
            memcpy memmove memset memcmp
            ___chkstk_ms __chkstk_ms __chkstk _chkstk _alloca)
    target_link_libraries(nsi nsi_um_rs)
else()
    set_property(SOURCE nsi.c APPEND PROPERTY COMPILE_DEFINITIONS NSI_NO_RUST)
endif()
add_importlibs(nsi advapi32 msvcrt kernel32 ntdll)
add_cd_file(TARGET nsi DESTINATION reactos/system32 FOR all)
set_wine_module_FIXME(nsi)
