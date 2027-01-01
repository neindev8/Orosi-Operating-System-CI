
add_executable(netsh_apitest advfirewall.c testlist.c)
set_module_type(netsh_apitest win32cui)
target_link_libraries(netsh_apitest uuid wine)
add_importlibs(netsh_apitest iphlpapi ole32 msvcrt kernel32)
add_rostests_file(TARGET netsh_apitest)
