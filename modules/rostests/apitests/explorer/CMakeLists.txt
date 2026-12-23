include_directories(${REACTOS_SOURCE_DIR}/base/shell/explorer)

list(APPEND SOURCE
    AppsIndex.cpp
    RemovedDrive.c
    ${REACTOS_SOURCE_DIR}/base/shell/explorer/appsindex.cpp
    StartMenuSwitch.c
    TaskbarMove.c
    VolumeOsd.c
    testlist.c)

add_executable(explorer_apitest ${SOURCE})
target_link_libraries(explorer_apitest wine uuid cpprt atl_classes)
set_module_type(explorer_apitest win32cui)
add_importlibs(explorer_apitest advapi32 ole32 shell32 shlwapi user32 gdi32 msvcrt kernel32)
add_rostests_file(TARGET explorer_apitest)
