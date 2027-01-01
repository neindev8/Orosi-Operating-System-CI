
include_directories(../../include)

list(APPEND WFPPCTX_DRV_SOURCE
    ../../kmtest_drv/kmtest_standalone.c
    wfp_pctx.c)

add_library(wfppctx_drv MODULE ${WFPPCTX_DRV_SOURCE})
set_module_type(wfppctx_drv kernelmodedriver)
target_link_libraries(wfppctx_drv kmtest_printf ${PSEH_LIB})
add_importlibs(wfppctx_drv fwpkclnt ndis ntoskrnl hal)
target_compile_definitions(wfppctx_drv PRIVATE KMT_STANDALONE_DRIVER NDIS630)
add_rostests_file(TARGET wfppctx_drv)
