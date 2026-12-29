include_directories(../../include)

list(APPEND WFPIP_DRV_SOURCE
    ../../kmtest_drv/kmtest_standalone.c
    wfp_ip.c)

add_library(wfpip_drv MODULE ${WFPIP_DRV_SOURCE})
set_module_type(wfpip_drv kernelmodedriver)
target_link_libraries(wfpip_drv kmtest_printf uuid ${PSEH_LIB})
add_importlibs(wfpip_drv fwpkclnt netio ndis ntoskrnl hal)
target_compile_definitions(wfpip_drv PRIVATE KMT_STANDALONE_DRIVER NDIS630)
add_rostests_file(TARGET wfpip_drv)
