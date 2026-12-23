add_executable(hotplug_apitest
    broadcast.c
    testlist.c)

target_include_directories(hotplug_apitest PRIVATE ${REACTOS_SOURCE_DIR}/modules/rostests/apitests/include)
set_module_type(hotplug_apitest win32cui)
add_importlibs(hotplug_apitest user32 msvcrt kernel32)
add_rostests_file(TARGET hotplug_apitest)
