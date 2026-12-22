
include_directories(${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl)
add_rpc_file(server ${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl/esrpc.idl PREFIX_CLIENT Client_ PREFIX_SERVER Server_)
add_rpc_file(client ${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl/esrpc.idl PREFIX_CLIENT Client_ PREFIX_SERVER Server_)
add_typelib(eventsystem_tlb.idl)
spec2def(es.dll eventsystem.spec)

add_library(es MODULE
    eventsystem.cpp
    escom.cpp
    eventsystem.rc
    ${CMAKE_CURRENT_BINARY_DIR}/esrpc_s.c
    ${CMAKE_CURRENT_BINARY_DIR}/esrpc_c.c
    ${CMAKE_CURRENT_BINARY_DIR}/es.def)

set_source_files_properties(eventsystem.rc PROPERTIES OBJECT_DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/eventsystem_tlb.tlb)
add_dependencies(es stdole2)
set_module_type(es win32dll UNICODE)
set_entrypoint(es DllMain 12)
target_link_libraries(es uuid ${PSEH_LIB})
add_importlibs(es ole32 oleaut32 rpcrt4 advapi32 msvcrt kernel32 ntdll)
add_cd_file(TARGET es DESTINATION reactos/system32 FOR all)
