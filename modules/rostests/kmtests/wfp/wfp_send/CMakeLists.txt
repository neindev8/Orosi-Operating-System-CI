include_directories(../../include)

list(APPEND WFPSEND_DRV_SOURCE
    ../../kmtest_drv/kmtest_standalone.c
    wfp_send.c)

add_library(wfpsend_drv MODULE ${WFPSEND_DRV_SOURCE})
set_module_type(wfpsend_drv kernelmodedriver)
target_link_libraries(wfpsend_drv kmtest_printf uuid ${PSEH_LIB})
add_importlibs(wfpsend_drv fwpkclnt ndis ntoskrnl hal)
target_compile_definitions(wfpsend_drv PRIVATE KMT_STANDALONE_DRIVER NDIS630)
add_rostests_file(TARGET wfpsend_drv)
