
include_directories(../../include)

list(APPEND WFPPEND_DRV_SOURCE
    ../../kmtest_drv/kmtest_standalone.c
    wfp_pend.c)

add_library(wfppend_drv MODULE ${WFPPEND_DRV_SOURCE})
set_module_type(wfppend_drv kernelmodedriver)
target_link_libraries(wfppend_drv kmtest_printf ${PSEH_LIB})
add_importlibs(wfppend_drv fwpkclnt ndis ntoskrnl hal)
target_compile_definitions(wfppend_drv PRIVATE KMT_STANDALONE_DRIVER NDIS630)
add_rostests_file(TARGET wfppend_drv)
