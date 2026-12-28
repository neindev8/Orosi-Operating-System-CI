
include_directories(../include)

list(APPEND TCPIP_TEST_DRV_SOURCE
    ../kmtest_drv/kmtest_standalone.c
    cancel.c
    connect.c
    tdi.c
    TcpIp_drv.c)

add_library(tcpip_drv MODULE ${TCPIP_TEST_DRV_SOURCE})
set_module_type(tcpip_drv kernelmodedriver)
target_link_libraries(tcpip_drv kmtest_printf ${PSEH_LIB})
add_importlibs(tcpip_drv ntoskrnl hal)
target_compile_definitions(tcpip_drv PRIVATE KMT_STANDALONE_DRIVER)
#add_pch(tcpip_drv ../include/kmt_test.h)
add_rostests_file(TARGET tcpip_drv)

# A root enumerated NdisMediumIP miniport, loaded from its own INF, used by
# the datalink tests to stand in for a tunnel adapter.
add_library(ipmedium_drv MODULE IpMediumMiniport_drv.c)
set_module_type(ipmedium_drv kernelmodedriver)
add_importlibs(ipmedium_drv ndis ntoskrnl hal)
add_rostests_file(TARGET ipmedium_drv)
configure_file(kmtest_ipmedium.inf ${CMAKE_CURRENT_BINARY_DIR}/kmtest_ipmedium.inf COPYONLY)
add_rostests_file(FILE "${CMAKE_CURRENT_BINARY_DIR}/kmtest_ipmedium.inf")
