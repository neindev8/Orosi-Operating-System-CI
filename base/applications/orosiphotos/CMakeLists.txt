# Orosi Photos is built from the pinned source of LeewayOpenSoftware/Orosi-Photos
# (submodules/orosiphotos.cmake); only the OS build rules live here.
include("${REACTOS_SOURCE_DIR}/submodules/orosiphotos.cmake")

set(_src "${OROSIPHOTOS_SOURCE_DIR}/src")
add_executable(OrosiPhotos
    ${_src}/viewer.cpp
    ${_src}/editor.cpp
    ${_src}/shell.cpp
    ${_src}/image.cpp
    ${_src}/edit.cpp
    ${_src}/app.rc)
target_include_directories(OrosiPhotos PRIVATE ${_src})
set_module_type(OrosiPhotos win32gui UNICODE)
set_target_cpp_properties(OrosiPhotos WITH_EXCEPTIONS)
target_compile_definitions(OrosiPhotos PRIVATE NOMINMAX $<$<COMPILE_LANGUAGE:CXX>:WIN32_LEAN_AND_MEAN>)
if(MSVC)
    target_compile_options(OrosiPhotos PRIVATE /utf-8)
endif()
set_property(TARGET OrosiPhotos PROPERTY CXX_STANDARD 23)
set_property(TARGET OrosiPhotos PROPERTY CXX_STANDARD_REQUIRED ON)
target_link_libraries(OrosiPhotos cppstl17 cpprt uuid)
add_importlibs(OrosiPhotos
    windowscodecs propsys d2d1 dwmapi comdlg32 comctl32 uxtheme oleacc
    ole32 oleaut32 shell32 shlwapi advapi32 gdi32 user32 kernel32 ucrtbase ntdll)
add_dependencies(OrosiPhotos psdk)
add_cd_file(TARGET OrosiPhotos DESTINATION reactos/system32 FOR all)
