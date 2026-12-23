# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     NDIS WDI host regression tests
# COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif193@gmail.com>

add_executable(ndis_rnr t_rnr.c)
target_include_directories(ndis_rnr PRIVATE ${REACTOS_HOST_SOURCE_ROOT}/drivers/network/ndis/include)
target_compile_options(ndis_rnr PRIVATE -Wall -Wextra)
add_test(NAME ndis.rnr COMMAND ndis_rnr)

add_executable(ndis_poll t_poll.c)
target_include_directories(ndis_poll PRIVATE ${REACTOS_HOST_SOURCE_ROOT}/drivers/network/ndis/include)
target_compile_options(ndis_poll PRIVATE -Wall -Wextra)
add_test(NAME ndis.poll COMMAND ndis_poll)

set(RSNA_ROOT ${REACTOS_HOST_SOURCE_ROOT}/sdk/lib/drivers/rsna_supplicant)
add_executable(ndis_nwifi_nonce
    t_nwifi_nonce.c
    ${RSNA_ROOT}/rsna_aes.c
    ${RSNA_ROOT}/rsna_ccmp.c
    ${RSNA_ROOT}/rsna_cmac.c
    ${RSNA_ROOT}/rsna_hmac.c
    ${RSNA_ROOT}/rsna_kdf.c
    ${RSNA_ROOT}/rsna_keywrap.c
    ${RSNA_ROOT}/rsna_md5.c
    ${RSNA_ROOT}/rsna_p256.c
    ${RSNA_ROOT}/rsna_rc4.c
    ${RSNA_ROOT}/rsna_sae.c
    ${RSNA_ROOT}/rsna_sha1.c
    ${RSNA_ROOT}/rsna_sha256.c
    ${RSNA_ROOT}/rsna_supplicant.c)
target_include_directories(ndis_nwifi_nonce PRIVATE
    nwifi-host
    ${RSNA_ROOT}
    ${REACTOS_HOST_SOURCE_ROOT}/drivers/network/nwifi
    ${REACTOS_HOST_SOURCE_ROOT}/sdk/include
    ${REACTOS_HOST_SOURCE_ROOT}/sdk/include/reactos
    ${REACTOS_HOST_SOURCE_ROOT}/sdk/include/psdk
    ${REACTOS_HOST_SOURCE_ROOT}/sdk/include/ddk)
set_source_files_properties(t_nwifi_nonce.c PROPERTIES COMPILE_OPTIONS
    "-include;${CMAKE_CURRENT_SOURCE_DIR}/nwifi-host/ndis-host.h;-fms-extensions;-Wall;-Wextra;-Wno-unknown-pragmas;-Wno-unused-but-set-variable")
foreach(test failed-attempts short-associations repeated-message1)
    add_test(NAME ndis.nwifi_nonce_${test} COMMAND ndis_nwifi_nonce ${test})
endforeach()
