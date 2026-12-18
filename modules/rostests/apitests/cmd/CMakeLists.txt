
list(APPEND SOURCE
    cacls.c
    cmd.c
    confirm.c
    fc.c
    fsutil.c
    icacls.c
    script.c
    shutdown.c
    tasklist.c
    testlist.c)

add_executable(cmd_apitest ${SOURCE})
target_link_libraries(cmd_apitest wine ${PSEH_LIB})
set_module_type(cmd_apitest win32cui)
add_importlibs(cmd_apitest shlwapi msvcrt kernel32 advapi32)
add_rostests_file(TARGET cmd_apitest)
