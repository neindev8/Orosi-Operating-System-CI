
if(LIBERNT_ENABLE_RUST)
    # The part that gives programs access to the audio engine
    include_directories(${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl)
    add_rpc_files(server ${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl/orosiaudio.idl)

    set(_audio ${REACTOS_SOURCE_DIR}/base/services/audiodg)
    add_rust_staticlib(orosi_audiosrv
        MANIFEST_DIR ${_audio}/orosi-audiosrv
        CRATE orosi_audiosrv
        FEATURES link
        FORBID_PANIC
        USERMODE
        CRATE_SOURCES ${_audio}/orosi-audio-win ${_audio}/orosi-audio-engine ${_audio}/orosi-audio-dsp ${_audio}/orosi-audio-proto
        ALLOWED_EXTERNS
            memcpy memmove memset memcmp
            OrosiAudio_v1_0_s_ifspec
            # stack probes of the C compilers for large frames
            ___chkstk_ms __chkstk_ms __chkstk _chkstk _alloca
            AccessCheck
            AcquireSRWLockExclusive
            AssignProcessToJobObject
            CM_Get_Device_Interface_ListW
            CM_Register_Notification
            CM_Unregister_Notification
            CancelIoEx
            CloseHandle
            ConvertStringSecurityDescriptorToSecurityDescriptorW
            CopySid
            CreateEventW
            CreateFileMappingW
            CreateFileW
            CreateJobObjectW
            CreateNamedPipeW
            CreateProcessAsUserW
            CreateRestrictedToken
            CreateThread
            DeleteProcThreadAttributeList
            DeregisterEventSource
            DeviceIoControl
            DuplicateHandle
            DuplicateToken
            GetAce
            GetCurrentProcess
            GetCurrentThread
            GetEnvironmentVariableW
            GetExitCodeProcess
            GetLastError
            GetLengthSid
            GetOverlappedResult
            GetProcessHeap
            GetProcessId
            GetSecurityDescriptorDacl
            GetSecurityDescriptorSacl
            GetSystemDirectoryW
            GetTickCount64
            GetTokenInformation
            HeapAlloc
            HeapFree
            I_RpcOpenClientProcess
            I_RpcServerSetConnectionLimits
            InitializeProcThreadAttributeList
            IsTokenRestricted
            LocalFree
            LogonUserW
            MapViewOfFile
            NtQueryObject
            OpenProcessToken
            OpenThreadToken
            ReadFile
            RegisterEventSourceW
            ReleaseSRWLockExclusive
            ReportEventW
            ResumeThread
            RpcImpersonateClient
            RpcMgmtStopServerListening
            RpcRevertToSelfEx
            RpcServerListen
            RpcServerRegisterIfEx
            RpcServerUnregisterIf
            RpcServerUseProtseqEpW
            SetEvent
            SetInformationJobObject
            SetThreadPriority
            SetTokenInformation
            SystemFunction036
            TerminateProcess
            UnmapViewOfFile
            UpdateProcThreadAttribute
            WaitForMultipleObjects
            WriteFile)
endif()

list(APPEND SOURCE
    main.c
    pnp.c
    services.c
    audiosrv.h)

if(LIBERNT_ENABLE_RUST)
    # Generated, and without the precompiled header
    set(_rpc ${CMAKE_CURRENT_BINARY_DIR}/orosiaudio_s.c)
endif()

add_message_headers(UNICODE audioevent.mc)
include_directories(${CMAKE_CURRENT_BINARY_DIR})
add_executable(audiosrv ${SOURCE} ${_rpc} audiosrv.rc)
set_module_type(audiosrv win32cui UNICODE)
if(LIBERNT_ENABLE_RUST)
    target_compile_definitions(audiosrv PRIVATE OROSI_AUDIO_ENGINE)
    target_link_libraries(audiosrv orosi_audiosrv)
    if(NOT MSVC)
        target_link_libraries(audiosrv ${PSEH_LIB})
    endif()
    add_importlibs(audiosrv rpcrt4 cfgmgr32)
endif()
add_importlibs(audiosrv advapi32 user32 msvcrt kernel32 ntdll)
add_pch(audiosrv audiosrv.h SOURCE)
add_dependencies(audiosrv audioevent)
add_cd_file(TARGET audiosrv DESTINATION reactos/system32 FOR all)
