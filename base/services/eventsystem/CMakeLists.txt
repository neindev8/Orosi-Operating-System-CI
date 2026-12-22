
include_directories(${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl)
add_rpc_files(server ${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl/esrpc.idl)
spec2def(es.dll eventsystem.spec)

add_library(es MODULE
    eventsystem.cpp
    eventsystem.rc
    ${CMAKE_CURRENT_BINARY_DIR}/esrpc_s.c
    ${CMAKE_CURRENT_BINARY_DIR}/es.def)

set_module_type(es win32dll UNICODE)
set_entrypoint(es DllMain 12)
target_link_libraries(es uuid)
add_importlibs(es ole32 oleaut32 rpcrt4 advapi32 msvcrt kernel32 ntdll)
add_cd_file(TARGET es DESTINATION reactos/system32 FOR all)
