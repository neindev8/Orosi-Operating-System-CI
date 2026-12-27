include_directories(../../include)

list(APPEND NETIORS_DRV_SOURCE
    ../../kmtest_drv/kmtest_standalone.c
    netio_rs.c
    netio_tw.c)

add_library(netiors_drv MODULE ${NETIORS_DRV_SOURCE})
set_module_type(netiors_drv kernelmodedriver)
target_link_libraries(netiors_drv kmtest_printf uuid ${PSEH_LIB})
add_importlibs(netiors_drv netio ntoskrnl hal)
target_compile_definitions(netiors_drv PRIVATE KMT_STANDALONE_DRIVER)
add_rostests_file(TARGET netiors_drv)
