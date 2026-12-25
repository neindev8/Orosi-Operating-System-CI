
spec2def(mmdevapi.dll mmdevapi.spec ADD_IMPORTLIB)

include_directories(
    ${REACTOS_SOURCE_DIR}/sdk/include/reactos/libs/sound
    ${REACTOS_SOURCE_DIR}/drivers/wdm/audio/legacy/wdmaud)

list(APPEND SOURCE
    audiosessionmanager.c
    audiovolume.c
    client.c
    devenum.c
    main.c
    reactos_session.c
    session.c
    spatialaudio.c
    mmdevapi_private.h
    unixlib.h
    precomp.h
    ${CMAKE_CURRENT_BINARY_DIR}/mmdevapi_stubs.c)

if(NOT ARCH STREQUAL "arm")
    list(APPEND SOURCE
        reactos_capture_engine.c
        reactos_devicetopology.c
        reactos_capture_engine.h
        reactos_render_engine.h
        reactos_wdmaud.c)
    if(NOT OROSI_AUDIO_CLIENT)
        list(APPEND SOURCE reactos_render_engine.c)
    endif()
endif()

if(OROSI_AUDIO_CLIENT)
    if(NOT LIBERNT_ENABLE_RUST)
        message(FATAL_ERROR "OROSI_AUDIO_CLIENT needs LIBERNT_ENABLE_RUST")
    endif()

    # Programs play through the audio service
    include_directories(${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl)
    add_rpc_files(client ${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl/orosiaudio.idl)
    list(APPEND PCH_SKIP_SOURCE ${CMAKE_CURRENT_BINARY_DIR}/orosiaudio_c.c)

    set(_audio ${REACTOS_SOURCE_DIR}/base/services/audiodg)
    add_rust_staticlib(orosi_audio_client
        MANIFEST_DIR ${_audio}/orosi-audio-client
        CRATE orosi_audio_client
        FEATURES link
        FORBID_PANIC
        USERMODE
        CRATE_SOURCES ${_audio}/orosi-audio-win ${_audio}/orosi-audio-engine ${_audio}/orosi-audio-dsp ${_audio}/orosi-audio-proto
        ALLOWED_EXTERNS
            memcpy memmove memset memcmp
            # stack probes of the C compilers for large frames
            ___chkstk_ms __chkstk_ms __chkstk _chkstk _alloca
            reactos_wdmaud_path
            # made from orosiaudio.idl
            AudioClose AudioConnect AudioDisconnect AudioFind AudioGiveBack AudioOpen AudioOrder AudioTake AudioVolumes
            AcquireSRWLockExclusive
            CloseHandle
            CreateEventW
            CreateFileW
            DeviceIoControl
            GetLastError
            GetProcessHeap
            GetTickCount64
            HeapAlloc
            HeapFree
            MapViewOfFile
            QueryPerformanceCounter
            QueryPerformanceFrequency
            ReleaseSRWLockExclusive
            RpcBindingFree
            RpcBindingFromStringBindingW
            RpcBindingSetAuthInfoExW
            RpcSsDestroyClientContext
            RtlDllShutdownInProgress
            UnmapViewOfFile)
endif()

list(APPEND PCH_SKIP_SOURCE
    guid.c)

add_library(mmdevapi MODULE
    ${SOURCE}
    ${PCH_SKIP_SOURCE}
    mmdevapi.rc
    ${CMAKE_CURRENT_BINARY_DIR}/mmdevapi.def)

set_module_type(mmdevapi win32dll)
target_compile_definitions(mmdevapi PRIVATE _FORCENAMELESSUNION _FORCENAMELESSSTRUCT CONST_VTABLE CP_UNIXCP=CP_ACP)
if(WOW64_I386_RUNTIME)
    target_compile_definitions(mmdevapi PRIVATE WOW64_I386_RUNTIME)
endif()
target_link_libraries(mmdevapi uuid wine)
if(OROSI_AUDIO_CLIENT)
    target_compile_definitions(mmdevapi PRIVATE OROSI_AUDIO_CLIENT)
    target_link_libraries(mmdevapi orosi_audio_client)
    add_importlibs(mmdevapi rpcrt4)
endif()
add_importlibs(mmdevapi ole32 oleaut32 user32 advapi32 version setupapi msvcrt kernel32_vista kernel32 ntdll)
add_delay_importlibs(mmdevapi cfgmgr32 winmm)
add_dependencies(mmdevapi dxsdk)
add_cd_file(TARGET mmdevapi DESTINATION reactos/system32 FOR all)
set_wine_module(mmdevapi)
