# PROJECT:     Orosi AutoPlay
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Asks what to do with a drive that arrives, with the Orosi Forma icon

spec2def(autoplay.dll autoplay.spec)
file(GLOB autoplay_rc_deps lang/*.rc)
add_rc_deps(autoplay.rc ${autoplay_rc_deps} ${CMAKE_CURRENT_SOURCE_DIR}/res/1.ico)

add_library(autoplay MODULE
    autoplay.c
    autoplay.rc
    ${CMAKE_CURRENT_BINARY_DIR}/autoplay.def)

set_module_type(autoplay win32dll UNICODE)
add_importlibs(autoplay shell32 shlwapi advapi32 user32 msvcrt kernel32)
add_cd_file(TARGET autoplay DESTINATION reactos/system32 FOR all)
