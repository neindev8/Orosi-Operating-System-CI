
list(APPEND SOURCE
    PhonebookPath.c
    testlist.c)

add_executable(rasapi32_apitest ${SOURCE})
target_link_libraries(rasapi32_apitest wine ${PSEH_LIB})
set_module_type(rasapi32_apitest win32cui)
add_importlibs(rasapi32_apitest rasapi32 msvcrt kernel32 ntdll)
add_rostests_file(TARGET rasapi32_apitest)
