add_library(txcsum_sender MODULE txcsum_sender.c)
set_module_type(txcsum_sender kernelmodedriver)
add_importlibs(txcsum_sender ndis ntoskrnl hal)
add_rostests_file(TARGET txcsum_sender)

add_executable(txcsumctl txcsumctl.c)
set_module_type(txcsumctl win32cui UNICODE)
add_importlibs(txcsumctl advapi32 msvcrt kernel32)
add_rostests_file(TARGET txcsumctl)
