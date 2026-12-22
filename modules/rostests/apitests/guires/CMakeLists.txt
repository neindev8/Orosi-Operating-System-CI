add_executable(guires_probe probe.c)
set_module_type(guires_probe win32cui)
add_importlibs(guires_probe user32 msvcrt kernel32)
add_rostests_file(TARGET guires_probe)
