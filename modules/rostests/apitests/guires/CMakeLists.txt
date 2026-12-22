add_executable(guires_apitest probe.c)
set_module_type(guires_apitest win32cui)
add_importlibs(guires_apitest user32 msvcrt kernel32)
add_rostests_file(TARGET guires_apitest)
