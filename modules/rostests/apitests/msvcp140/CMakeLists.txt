
add_executable(msvcp140_apitest exports.c testlist.c)
set_module_type(msvcp140_apitest win32cui)
add_importlibs(msvcp140_apitest version msvcrt kernel32)
add_rostests_file(TARGET msvcp140_apitest)
