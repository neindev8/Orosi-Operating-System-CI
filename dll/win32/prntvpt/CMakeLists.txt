spec2def(prntvpt.dll prntvpt.spec ADD_IMPORTLIB)

list(APPEND SOURCE
    main.c
    ticket.c
    ${CMAKE_CURRENT_BINARY_DIR}/prntvpt_stubs.c
    ${CMAKE_CURRENT_BINARY_DIR}/prntvpt.def)

add_library(prntvpt MODULE ${SOURCE})
set_module_type(prntvpt win32dll)
target_link_libraries(prntvpt uuid wine)
add_importlibs(prntvpt winspool gdi32 ole32 oleaut32 msvcrt kernel32 ntdll)
add_dependencies(prntvpt psdk)
add_cd_file(TARGET prntvpt DESTINATION reactos/system32 FOR all)
