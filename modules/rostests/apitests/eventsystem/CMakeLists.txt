
add_executable(eventsystem_apitest
    delivery.cpp
    testlist.c)

target_include_directories(eventsystem_apitest PRIVATE ${REACTOS_SOURCE_DIR}/modules/rostests/apitests/include)
set_module_type(eventsystem_apitest win32cui)
target_link_libraries(eventsystem_apitest uuid cpprt)
add_importlibs(eventsystem_apitest ole32 oleaut32 advapi32 user32 msvcrt kernel32 ntdll)
add_rostests_file(TARGET eventsystem_apitest)
