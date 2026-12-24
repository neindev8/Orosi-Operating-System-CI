
include_directories(${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl)
add_rpc_files(server ${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl/msiuser.idl)

list(APPEND SOURCE
    msiexec.c
    service.c
    precomp.h)

list(APPEND PCH_SKIP_SOURCE
    userproducts.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/msiuser_s.c)

add_executable(msiexec ${SOURCE} ${PCH_SKIP_SOURCE} rsrc.rc version.rc)
set_module_type(msiexec win32gui)
target_link_libraries(msiexec uuid wine)
add_importlibs(msiexec user32 advapi32 ole32 comctl32 msi rpcrt4 msvcrt kernel32 ntdll)
add_pch(msiexec precomp.h "${PCH_SKIP_SOURCE}")
add_cd_file(TARGET msiexec DESTINATION reactos/system32 FOR all)
set_wine_module_FIXME(msiexec) # CORE-5743: No ARRAY_SIZE macro
