
add_rust_executable(audiodg
    MANIFEST_DIR ${CMAKE_CURRENT_SOURCE_DIR}
    CRATE audiodg
    RESOURCE_RC ${CMAKE_CURRENT_SOURCE_DIR}/audiodg.rc
    ALLOWED_DLLS kernel32 ntdll advapi32
        api-ms-win-core-synch-l1-2-0
        api-ms-win-crt-environment-l1-1-0
        api-ms-win-crt-heap-l1-1-0
        api-ms-win-crt-math-l1-1-0
        api-ms-win-crt-private-l1-1-0
        api-ms-win-crt-runtime-l1-1-0
        api-ms-win-crt-stdio-l1-1-0
        api-ms-win-crt-string-l1-1-0
        api-ms-win-crt-time-l1-1-0)

add_cd_file(TARGET audiodg DESTINATION reactos/system32 FOR all)
