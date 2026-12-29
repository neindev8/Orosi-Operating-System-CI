include_directories(../../include)

list(APPEND WFPPROBE_DRV_SOURCE
    ../../kmtest_drv/kmtest_standalone.c
    wfp_probe.c)

add_library(wfpprobe_drv MODULE ${WFPPROBE_DRV_SOURCE})
set_module_type(wfpprobe_drv kernelmodedriver)
target_link_libraries(wfpprobe_drv kmtest_printf uuid ${PSEH_LIB})
add_importlibs(wfpprobe_drv fwpkclnt ndis ntoskrnl hal)
target_compile_definitions(wfpprobe_drv PRIVATE KMT_STANDALONE_DRIVER NDIS630)
add_rostests_file(TARGET wfpprobe_drv)
