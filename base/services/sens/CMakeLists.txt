
include_directories(${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl)
add_rpc_files(server ${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl/sens.idl)
spec2def(sens.dll sens.spec)

add_library(sens MODULE
    sens.cpp
    sens.rc
    ${CMAKE_CURRENT_BINARY_DIR}/sens_s.c
    ${CMAKE_CURRENT_BINARY_DIR}/sens.def)

set_module_type(sens win32dll UNICODE)
set_entrypoint(sens DllMain 12)
target_link_libraries(sens uuid)
add_importlibs(sens ole32 oleaut32 rpcrt4 advapi32 msvcrt kernel32 ntdll)
add_cd_file(TARGET sens DESTINATION reactos/system32 FOR all)
