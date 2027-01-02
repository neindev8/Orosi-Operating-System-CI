
include_directories(${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl)
add_rpc_files(client ${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl/msiuser.idl)

add_executable(msi_apitest basicui.c classesroot.c diskfull.c elevation.c exeaction.c featurecost.c filesource.c folders.c installdir.c installend.c logpolicy.c msgbox.c peruser.c readaccess.c reboot.c removepatches.c rollback.c scope.c testlist.c uiphase.c userservice.c ${CMAKE_CURRENT_BINARY_DIR}/msiuser_c.c)
set_module_type(msi_apitest win32cui)
target_link_libraries(msi_apitest ${PSEH_LIB})
add_importlibs(msi_apitest msi cabinet advapi32 ole32 oleaut32 rpcrt4 shell32 user32 ntdll msvcrt kernel32)
add_rostests_file(TARGET msi_apitest)
