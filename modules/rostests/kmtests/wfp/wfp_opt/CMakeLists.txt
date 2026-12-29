include_directories(../../include)

list(APPEND WFPOPT_DRV_SOURCE
    ../../kmtest_drv/kmtest_standalone.c
    wfp_opt.c)

add_library(wfpopt_drv MODULE ${WFPOPT_DRV_SOURCE})
set_module_type(wfpopt_drv kernelmodedriver)
target_link_libraries(wfpopt_drv kmtest_printf uuid ${PSEH_LIB})
add_importlibs(wfpopt_drv fwpkclnt ndis ntoskrnl hal)
target_compile_definitions(wfpopt_drv PRIVATE KMT_STANDALONE_DRIVER NDIS630)
add_rostests_file(TARGET wfpopt_drv)
