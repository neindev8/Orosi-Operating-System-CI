
# Rust in netio.sys: the first user of the shared orosi-nt crate (self-test, no networking behaviour).
# Part of the standard build on amd64 and i386; -DLIBERNT_NETIO_RUST=OFF is for diagnosing a toolchain problem only.
if(ARCH STREQUAL "amd64" OR ARCH STREQUAL "i386")
    option(LIBERNT_NETIO_RUST "Link the Rust part (orosi-nt self-test) into netio.sys" ON)
else()
    option(LIBERNT_NETIO_RUST "Link the Rust part (orosi-nt self-test) into netio.sys" OFF)
endif()
if(LIBERNT_NETIO_RUST AND NOT (ARCH STREQUAL "amd64" OR ARCH STREQUAL "i386"))
    message(FATAL_ERROR "LIBERNT_NETIO_RUST supports amd64 and i386 only.")
endif()

# The self-test export exists only in a Rust build: the default export table stays the checked-in spec.
set(_NETIO_SPEC netio.spec)
if(LIBERNT_NETIO_RUST)
    set(_netio_rust_spec ${CMAKE_CURRENT_BINARY_DIR}/netio.rust.spec)
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/netio.spec ${_netio_rust_spec} COPYONLY)
    file(APPEND ${_netio_rust_spec} "\n@ cdecl NetioRsSelfTest()\n")
    file(APPEND ${_netio_rust_spec} "
@ stdcall RtlInitializeTimerWheel(ptr long long long long)
@ stdcall RtlCleanupTimerWheel(ptr)
@ stdcall RtlInitializeTimerWheelEntry(ptr ptr long long)
@ stdcall RtlIndicateTimerWheelEntryTimerStart(ptr ptr)
@ stdcall RtlCleanupTimerWheelEntry(ptr ptr ptr)
@ stdcall RtlUpdateCurrentTimerWheelTick(ptr long)
@ stdcall RtlGetNextExpiredTimerWheelEntry(ptr)
@ stdcall RtlReturnTimerWheelEntry(ptr ptr)
@ stdcall RtlGetNextExpirationTimerWheelTick(ptr)
@ stdcall RtlSuspendTimerWheel(ptr)
@ stdcall RtlResumeTimerWheel(ptr long)
@ stdcall RtlIsTimerWheelSuspended(ptr)
@ stdcall RtlInitializeTimerWheelEnumeration(ptr)
@ stdcall RtlEnumerateNextTimerWheelEntry(ptr)
@ stdcall RtlEndTimerWheelEnumeration(ptr)
")
    file(RELATIVE_PATH _NETIO_SPEC ${CMAKE_CURRENT_SOURCE_DIR} ${_netio_rust_spec})
endif()

spec2def(netio.sys ${_NETIO_SPEC} ADD_IMPORTLIB)

# Including AFD is needed by the TDI helpers.
# They have been part of AFD before.

include_directories(
    BEFORE include
    ../afd/include
    ../tdihelpers/include
    ${REACTOS_SOURCE_DIR}/sdk/include/reactos/drivers)

list(APPEND SOURCE
    netio.c
    nmr_stubs.c
    nsi.c
    wfp/device.c
    wfp/engine.c
    wfp/flow.c
    wfp/packet.c
    wfp/layers.c
    fwp_ipsec.c
    iphlp.c
    wskname.c
    wsknamedev.c
    ../tdihelpers/tdi.c
    ../tdihelpers/tdiconn.c
    ${CMAKE_CURRENT_BINARY_DIR}/netio_stubs.c
    ${CMAKE_CURRENT_BINARY_DIR}/netio.def)

if(LIBERNT_NETIO_RUST)
    # Imports the crate may keep: the pool, IRQL and spin lock routines and the Object Manager's reference
    # routines, plus the bug-check shim in netio_rs.c. i386 names carry the calling convention decoration.
    if(ARCH STREQUAL "i386")
        set(_netio_rs_externs @KfAcquireSpinLock@4 @KfReleaseSpinLock@8 _ExAllocatePoolWithTag@12
                              _ExFreePoolWithTag@8 _KeGetCurrentIrql@0 @ObfReferenceObject@4
                              @ObfDereferenceObject@4 _NetioRsFatalStop _memset)
    else()
        set(_netio_rs_externs ExAllocatePoolWithTag ExFreePoolWithTag KeGetCurrentIrql KfAcquireSpinLock
                              KfReleaseSpinLock ObfReferenceObject ObfDereferenceObject NetioRsFatalStop memset)
    endif()
    add_rust_staticlib(netio_rs
        MANIFEST_DIR ${CMAKE_CURRENT_SOURCE_DIR}/rust
        CRATE netio_rs
        CRATE_SOURCES ${REACTOS_SOURCE_DIR}/sdk/lib/rust/orosi-nt
        ALLOWED_EXTERNS ${_netio_rs_externs}
        FORBID_PANIC)
    list(APPEND SOURCE netio_rs.c)
endif()

add_library(netio MODULE ${SOURCE})
if(LIBERNT_NETIO_RUST)
    target_link_libraries(netio netio_rs)
endif()
target_link_libraries(netio wdmsec ${PSEH_LIB})
target_compile_definitions(netio PRIVATE NDIS620)
set_module_type(netio kernelmodedriver)
add_importlibs(netio ndis ntoskrnl hal)
add_cd_file(TARGET netio DESTINATION reactos/system32/drivers FOR all)
add_registry_inf(netio_reg.inf)
