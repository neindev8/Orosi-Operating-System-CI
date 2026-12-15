
spec2def(odbccp32i.cpl odbccp32.spec)
add_rc_deps(odbccp32.rc ${REACTOS_SOURCE_DIR}/base/applications/rapps/res/updatedb.ico)

add_library(odbccp32i MODULE
    admin.c
    odbccp32.c
    odbccp32.rc
    ${CMAKE_CURRENT_BINARY_DIR}/odbccp32i.def)

set_module_type(odbccp32i cpl UNICODE)
add_importlibs(odbccp32i odbccp32 advapi32 shell32 user32 comctl32 msvcrt kernel32)
add_cd_file(TARGET odbccp32i DESTINATION reactos/system32 FOR all)
