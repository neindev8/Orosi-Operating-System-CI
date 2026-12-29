add_executable(cfgmgr32_apitest
    DevGetObjectsContainer.c
    DeviceIdListUser.c
    ReenumerateDevNode.c
    SwDeviceCreate.c
    testlist.c)

set_module_type(cfgmgr32_apitest win32cui)
add_importlibs(cfgmgr32_apitest cfgmgr32 advapi32 msvcrt kernel32)
# The exception wrappers need the structured handling helpers, which i386
# keeps in a library of their own.
target_link_libraries(cfgmgr32_apitest pseh)
add_rostests_file(TARGET cfgmgr32_apitest)
