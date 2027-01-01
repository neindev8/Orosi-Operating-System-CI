
spec2def(netio.sys netio.spec ADD_IMPORTLIB)

# Including AFD is needed by the TDI helpers.
# They have been part of AFD before.

include_directories(
    BEFORE include
    ../afd/include
    ../tdihelpers/include
    ${REACTOS_SOURCE_DIR}/sdk/include/reactos/drivers)

list(APPEND SOURCE
    netio.c
    nmr.c
    nsi.c
    nsiconv.c
    mdlcopy.c
    wfp/bfe.c
    wfp/boot.c
    wfp/ipsec_sa.c
    wfp/device.c
    wfp/mode.c
    wfp/events.c
    wfp/engine.c
    wfp/flow.c
    wfp/packet.c
    wfp/pend.c
    wfp/layers.c
    fwp_ipsec.c
    iphlp.c
    iphlpnsi.c
    wskname.c
    wsknamedev.c
    ../tdihelpers/tdi.c
    ../tdihelpers/tdiconn.c
    ${CMAKE_CURRENT_BINARY_DIR}/netio_stubs.c
    ${CMAKE_CURRENT_BINARY_DIR}/netio.def)

add_library(netio MODULE ${SOURCE})
target_link_libraries(netio wdmsec uuid ${PSEH_LIB})

# Pended classification state, the ioctl input check and the security descriptor check (wfp/pend-rs): no_std Rust, no heap, no imports but the fatal stop,
# panic-free (FORBID_PANIC). Built wherever the kernel Rust of LRM-RS is (the same toolchain and
# target): by default on amd64, on i386 with -DLIBERNT_ENABLE_LRM_RS=ON, and never in a build
# configured without it, which then needs no Rust toolchain. -DLIBERNT_NETIO_RUST=ON/OFF decides
# alone. Without the Rust part callouts cannot pend (FwpsPendOperation0/FwpsPendClassify0 fail).
# drivers/ is configured before ntoskrnl/, so the LRM-RS option is read only when it was given on
# the command line or cached; otherwise its defaults apply.
if(DEFINED LIBERNT_NETIO_RUST)
    set(_wfp_pend_rust ${LIBERNT_NETIO_RUST})
elseif(DEFINED LIBERNT_ENABLE_LRM_RS)
    set(_wfp_pend_rust ${LIBERNT_ENABLE_LRM_RS})
elseif(ARCH STREQUAL "amd64")
    set(_wfp_pend_rust ON)
else()
    set(_wfp_pend_rust OFF)
endif()
if(NOT (ARCH STREQUAL "amd64" OR ARCH STREQUAL "i386"))
    set(_wfp_pend_rust OFF)
endif()
# for the kmtests, configured later: without it they skip the pend tests
set(LIBERNT_WFP_PEND_BUILT ${_wfp_pend_rust} CACHE INTERNAL "netio is built with the WFP pend crate")
if(_wfp_pend_rust)
    # i386 names carry the cdecl decoration
    if(ARCH STREQUAL "i386")
        set(_wfp_pend_externs _WfpPendFatalStop)
    else()
        set(_wfp_pend_externs WfpPendFatalStop)
    endif()
    add_rust_staticlib(wfp_pend_rs
        MANIFEST_DIR ${CMAKE_CURRENT_SOURCE_DIR}/wfp/pend-rs
        CRATE wfp_pend
        ALLOWED_EXTERNS ${_wfp_pend_externs}
        FORBID_PANIC)
    target_link_libraries(netio wfp_pend_rs)
else()
    set_source_files_properties(wfp/pend.c wfp/device.c wfp/engine.c wfp/boot.c PROPERTIES COMPILE_DEFINITIONS WFP_PEND_NO_RUST)
    # The Rtl*TimerWheel* exports (timerwheel-rs, x64) are linked in through the wfp-pend crate;
    # without the Rust part they still have to resolve.
    if(ARCH STREQUAL "amd64")
        target_sources(netio PRIVATE timerwheel_stub.c)
    endif()
    # NsiSetAllParameters has no write path without the crate either
    set_property(SOURCE nsi.c APPEND PROPERTY COMPILE_DEFINITIONS NETIO_NSI_NO_RUST)
endif()
target_compile_definitions(netio PRIVATE NDIS620)
if(WFP_TEST_HOOKS)
    # test images: the boot-time reload control that WfpBoot drives
    target_compile_definitions(netio PRIVATE WFP_TEST_HOOKS)
endif()
set_module_type(netio kernelmodedriver)
add_importlibs(netio ndis ntoskrnl hal)
add_cd_file(TARGET netio DESTINATION reactos/system32/drivers FOR all)
add_registry_inf(netio_reg.inf)
