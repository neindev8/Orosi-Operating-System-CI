
set(LWIP_DIR ${CMAKE_CURRENT_SOURCE_DIR}/lwip)
set(LWIP_INCLUDE_DIRS
    ${LWIP_DIR}/src/include
    ${CMAKE_CURRENT_SOURCE_DIR}/include/lwip
)
include(${LWIP_DIR}/src/Filelists.cmake)
add_dependencies(lwipcore xdk)
if(ARCH STREQUAL "arm64")
    target_compile_definitions(lwipcore PRIVATE LWIP_CHKSUM=tcpip_chksum)
endif()
add_subdirectory(ip)

add_definitions(
    -DNDIS60
    -DNDIS_LEGACY_DRIVER=1
    -D_NTDRIVER_)

spec2def(tcpip.sys tcpip.spec)

list(APPEND SOURCE
    chew/workqueue.c
    datalink/lan.c
    tcpip/ainfo.c
    tcpip/buffer.c
    tcpip/cinfo.c
    tcpip/dispatch.c
    tcpip/fileobjs.c
    tcpip/icmp.c
    tcpip/iinfo.c
    tcpip/info.c
    tcpip/lock.c
    tcpip/main.c
    tcpip/ninfo.c
    tcpip/nsisnap.c
    tcpip/proto.c
    tcpip/tinfo.c
    tcpip/wait.c
    include/lwip/precomp.h)

add_library(tcpip MODULE
    ${SOURCE}
    tcpip.rc
    ${CMAKE_CURRENT_BINARY_DIR}/tcpip.def)

target_include_directories(tcpip BEFORE
    PRIVATE ${LWIP_INCLUDE_DIRS}
    PRIVATE include)

if(ARCH STREQUAL "arm64" AND MSVC)
    add_asm_files(tcpip_arm64_asm tcpip/arm64/chksum.S)
    target_sources(tcpip PRIVATE ${tcpip_arm64_asm})
elseif(ARCH STREQUAL "arm64")
    target_sources(tcpip PRIVATE tcpip/arm64/chksum.S)
else()
    target_sources(tcpip PRIVATE tcpip/chksum.c)
endif()

target_sources(tcpip PRIVATE tcpip/nsiprov.c)

target_link_libraries(tcpip ip uuid ${PSEH_LIB})
# What a write of the NSI interface table means (nsi-rs): no_std Rust, no heap, no imports but the
# fatal stop, panic-free (FORBID_PANIC). Built wherever netio builds its Rust (same options and
# defaults: amd64 by default, i386 with -DLIBERNT_ENABLE_LRM_RS=ON, -DLIBERNT_NETIO_RUST decides
# alone). Without it the NSI interface table stays read-only.
if(DEFINED LIBERNT_NETIO_RUST)
    set(_tcpip_nsi_rust ${LIBERNT_NETIO_RUST})
elseif(DEFINED LIBERNT_ENABLE_LRM_RS)
    set(_tcpip_nsi_rust ${LIBERNT_ENABLE_LRM_RS})
elseif(ARCH STREQUAL "amd64")
    set(_tcpip_nsi_rust ON)
else()
    set(_tcpip_nsi_rust OFF)
endif()
if(NOT (ARCH STREQUAL "amd64" OR ARCH STREQUAL "i386"))
    set(_tcpip_nsi_rust OFF)
endif()
if(_tcpip_nsi_rust)
    if(ARCH STREQUAL "i386")
        set(_tcpip_nsi_externs _TcpipNsiFatalStop)
    else()
        set(_tcpip_nsi_externs TcpipNsiFatalStop)
    endif()
    add_rust_staticlib(tcpip_nsi_rs
        MANIFEST_DIR ${CMAKE_CURRENT_SOURCE_DIR}/nsi-rs
        CRATE tcpip_nsi
        ALLOWED_EXTERNS ${_tcpip_nsi_externs}
        FORBID_PANIC)
    target_link_libraries(tcpip tcpip_nsi_rs)
else()
    set_property(SOURCE tcpip/nsiprov.c APPEND PROPERTY COMPILE_DEFINITIONS TCPIP_NSI_NO_RUST)
endif()
set_module_type(tcpip kernelmodedriver)
add_importlibs(tcpip ndis netio ntoskrnl hal cng)
add_pch(tcpip include/lwip/precomp.h SOURCE)
add_cd_file(TARGET tcpip DESTINATION reactos/system32/drivers FOR all)
