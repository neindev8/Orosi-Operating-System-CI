
add_definitions(-D_CRT_DECLARE_NONSTDC_NAMES=1)
spec2def(appwiz.cpl appwiz.spec)

list(APPEND SOURCE
    addons.c
    appwiz.c
    createlink.c
    removestartmenuitems.c
    appwiz.h)

file(GLOB appwiz_rc_deps resources/*.*)
add_rc_deps(appwiz.rc ${appwiz_rc_deps})

add_library(appwiz MODULE
    ${SOURCE}
    programs.cpp
    appwiz.rc
    ${CMAKE_CURRENT_BINARY_DIR}/appwiz.def)

set_module_type(appwiz cpl UNICODE)
set_property(TARGET appwiz PROPERTY CXX_STANDARD 20)
set_property(TARGET appwiz PROPERTY CXX_STANDARD_REQUIRED ON)
set_target_cpp_properties(appwiz WITH_EXCEPTIONS WITH_RTTI)
target_include_directories(appwiz PRIVATE ${REACTOS_SOURCE_DIR}/sdk/lib/orosi_software/include)
target_link_libraries(appwiz $<LINK_ONLY:orosi_software> cppstl17 cpprt uuid wine)
add_delay_importlibs(appwiz msi)
add_importlibs(appwiz urlmon ole32 comctl32 advapi32 gdi32 shell32 shlwapi user32 bcrypt msvcrt kernel32 ntdll)
add_pch(appwiz appwiz.h SOURCE)
add_cd_file(TARGET appwiz DESTINATION reactos/system32 FOR all)
set_wine_module_FIXME(appwiz) # CORE-5743: No CONST_VTABLE
