include_directories(../../include)

list(APPEND WFPLIFE_DRV_SOURCE
    ../../kmtest_drv/kmtest_standalone.c
    wfp_life.c)

add_library(wfplife_drv MODULE ${WFPLIFE_DRV_SOURCE})
set_module_type(wfplife_drv kernelmodedriver)
target_link_libraries(wfplife_drv kmtest_printf uuid ${PSEH_LIB})
add_importlibs(wfplife_drv fwpkclnt ndis ntoskrnl hal)
target_compile_definitions(wfplife_drv PRIVATE KMT_STANDALONE_DRIVER NDIS630)
add_rostests_file(TARGET wfplife_drv)
