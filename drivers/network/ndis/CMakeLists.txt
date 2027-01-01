
include_directories(BEFORE include)
spec2def(ndis.sys ndis.spec ADD_IMPORTLIB)

add_definitions(
    -DNDIS_WRAPPER
    -DNDIS51
    -DNDIS51_MINIPORT
    -DNDIS_MINIPORT_DRIVER
    -DNDIS_LEGACY_DRIVER=1
    -DNDIS_LEGACY_MINIPORT=1
    -DNDIS_LEGACY_PROTOCOL=1)

list(APPEND SOURCE
    ndis/30stubs.c
    ndis/40stubs.c
    ndis/50stubs.c
    ndis/buffer.c
    ndis/cl.c
    ndis/cm.c
    ndis/co.c
    ndis/config.c
    ndis/control.c
    ndis/efilter.c
    ndis/hardware.c
    ndis/io.c
    ndis/main.c
    ndis/memory.c
    ndis/miniport.c
    ndis/misc.c
    ndis/protocol.c
    ndis/string.c
    ndis/time.c
    ndis/workitem.c
    include/ndissys.h)

# NDIS 6 sources are compiled with NDIS620_MINIPORT / NDIS620 so they see
# the NDIS 6.20 view of ndis.h. They live outside the precompiled header
# because the PCH is built at NDIS 5.1 level. The dev-nt6-1 branch splits
# the NDIS 6 work across several files for clarity:
#   60filterdrv.c - filter driver registration + module lifecycle
#   60protocol.c  - protocol driver registration + binding lifecycle
#   60protodata.c - protocol sends, returns and OID requests
#   60device.c    - NdisRegisterDeviceEx control devices
#   60config.c    - NdisOpenConfigurationEx
#   60nbl.c     - NBL pool allocation
#   60io.c      - MMIO/IO port/DMA/shared memory/interrupts
#   60driver.c  - NdisMRegisterMiniportDriver + AddDevice + attributes
#   60adapter.c - LOGICAL_ADAPTER lifecycle + MiniportInitializeEx
#   60oid.c     - Legacy NDIS 5 OID dispatcher for NDIS 6 adapters
set(NDIS6_SOURCE
    ndis/60filterdrv.c
    ndis/60protocol.c
    ndis/60protodata.c
    ndis/60device.c
    ndis/60config.c
    ndis/60sriov.c
    ndis/60idle.c
    ndis/60nbl.c
    ndis/60io.c
    ndis/60driver.c
    ndis/60adapter.c
    ndis/60wdf.c
    ndis/60wdi.c
    ndis/60wdidata.c
    ndis/60wdidot11.c
    ndis/60oid.c
    ndis/60thunk_tx.c
    ndis/60thunk_rx.c
    ndis/60filter.c
    ndis/60util.c
    ndis/60ifprov.c
    ndis/60compartment.c
    ndis/60processor.c
    include/ndis6_internal.h
    include/ndis6_wdi.h)
set_source_files_properties(${NDIS6_SOURCE} PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

add_library(ndis MODULE
    ${SOURCE}
    ${NDIS6_SOURCE}
    ndis.rc
    ${CMAKE_CURRENT_BINARY_DIR}/ndis.def)

# What an undocumented NDIS call answers (ndis-rs): no_std Rust, no heap, no imports but the fatal
# stop, panic-free (FORBID_PANIC). Built wherever netio builds its Rust, with the same options and
# defaults as tcpip's nsi-rs: amd64 by default, i386 with -DLIBERNT_ENABLE_LRM_RS=ON, and
# -DLIBERNT_NETIO_RUST decides alone. Without it NdisIfUpdateInterface refuses rather than guessing.
if(DEFINED LIBERNT_NETIO_RUST)
    set(_ndis_if_rust ${LIBERNT_NETIO_RUST})
elseif(DEFINED LIBERNT_ENABLE_LRM_RS)
    set(_ndis_if_rust ${LIBERNT_ENABLE_LRM_RS})
elseif(ARCH STREQUAL "amd64")
    set(_ndis_if_rust ON)
else()
    set(_ndis_if_rust OFF)
endif()
if(NOT (ARCH STREQUAL "amd64" OR ARCH STREQUAL "i386"))
    set(_ndis_if_rust OFF)
endif()
if(_ndis_if_rust)
    if(ARCH STREQUAL "i386")
        set(_ndis_if_externs _NdisRsFatalStop)
    else()
        set(_ndis_if_externs NdisRsFatalStop)
    endif()
    add_rust_staticlib(ndis_if_rs
        MANIFEST_DIR ${CMAKE_CURRENT_SOURCE_DIR}/ndis-rs
        CRATE ndis_rs
        ALLOWED_EXTERNS ${_ndis_if_externs}
        FORBID_PANIC)
    target_link_libraries(ndis ndis_if_rs)
else()
    set_property(SOURCE ndis/60ifprov.c ndis/60compartment.c
                 APPEND PROPERTY COMPILE_DEFINITIONS NDIS_IF_NO_RUST)
endif()

set_module_type(ndis kernelmodedriver)
add_importlibs(ndis ntoskrnl hal)
add_pch(ndis include/ndissys.h SOURCE)
add_cd_file(TARGET ndis DESTINATION reactos/system32/drivers FOR all)
