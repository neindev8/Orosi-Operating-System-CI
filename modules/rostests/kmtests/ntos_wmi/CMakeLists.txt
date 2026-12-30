
include_directories(../include)

#
# WmiProviderStart
#
add_library(wmiproviderstart_drv MODULE WmiProviderStart_drv.c)
set_module_type(wmiproviderstart_drv kernelmodedriver)
add_importlibs(wmiproviderstart_drv ntoskrnl hal)
add_rostests_file(TARGET wmiproviderstart_drv)
