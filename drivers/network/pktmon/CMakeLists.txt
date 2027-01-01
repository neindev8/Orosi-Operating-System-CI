
list(APPEND SOURCE
    pktmon.c
    pktmonp.h)

add_library(pktmon MODULE ${SOURCE} pktmon.rc)
set_module_type(pktmon kernelmodedriver)
target_compile_definitions(pktmon PRIVATE NDIS620)
add_importlibs(pktmon netio ndis ntoskrnl hal)
add_cd_file(TARGET pktmon DESTINATION reactos/system32/drivers FOR all)
add_registry_inf(pktmon_reg.inf)
