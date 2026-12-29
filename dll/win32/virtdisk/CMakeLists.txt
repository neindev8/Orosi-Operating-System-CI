
spec2def(virtdisk.dll virtdisk.spec ADD_IMPORTLIB)

add_library(virtdisk MODULE
    virtdisk.c
    version.rc
    ${CMAKE_CURRENT_BINARY_DIR}/virtdisk.def)

set_module_type(virtdisk win32dll UNICODE)
add_importlibs(virtdisk msvcrt user32 kernel32)
add_cd_file(TARGET virtdisk DESTINATION reactos/system32 FOR all)
