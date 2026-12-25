
add_executable(prntvpt_apitest prntvpt.c testlist.c)
target_link_libraries(prntvpt_apitest wine uuid)
set_module_type(prntvpt_apitest win32cui)
add_importlibs(prntvpt_apitest prntvpt winspool ole32 msvcrt kernel32 ntdll)
add_rostests_file(TARGET prntvpt_apitest)
