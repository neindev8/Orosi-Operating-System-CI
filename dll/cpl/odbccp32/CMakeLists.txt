
spec2def(odbccp32.cpl odbccp32.spec)
add_rc_deps(odbccp32.rc ${REACTOS_SOURCE_DIR}/base/applications/rapps/res/updatedb.ico)

add_library(odbccp32i MODULE
    admin.c
    odbccp32.c
    odbccp32.rc
    ${CMAKE_CURRENT_BINARY_DIR}/odbccp32.def)

set_module_type(odbccp32i cpl UNICODE)
set_target_properties(odbccp32i PROPERTIES OUTPUT_NAME "odbccp32" PDB_NAME "odbccp32_cpl")
add_importlibs(odbccp32i odbccp32 version advapi32 shell32 user32 comctl32 msvcrt kernel32)
add_cd_file(TARGET odbccp32i DESTINATION reactos/system32 FOR all)
