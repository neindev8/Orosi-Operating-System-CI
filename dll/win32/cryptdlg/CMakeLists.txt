# Certificate dialogs and the CERT_CERTIFICATE_ACTION_VERIFY trust provider.
# C++20 implementation from the delivered sources, ported to
# the Orosi toolchain: 21 named ordinals matching Windows 11 26100.
# It consumes Crypt32, CryptUI and WinTrust only; it is not a cryptographic provider.
# The Wine-derived C module it supersedes is kept in classic/ and installed as
# cryptdlg_classic.dll in system32\orosi_platform.
# License: LGPL-2.1-or-later (resources/COPYING.LIB); translator credits are in
# resources/lang/*.rc.

spec2def(cryptdlg.dll cryptdlg.spec)

list(APPEND SOURCE
    src/codecs.cpp
    src/dialogs.cpp
    src/register.cpp
    src/signed_ctl.cpp
    src/store_ops.cpp
    src/trust.cpp
    src/common.hpp)

file(GLOB cryptdlg_rc_deps resources/*.rcinc resources/lang/*.rc)
add_rc_deps(resources/catalog.rc ${cryptdlg_rc_deps})
add_library(cryptdlg MODULE
    ${SOURCE}
    resources/catalog.rc
    ${CMAKE_CURRENT_BINARY_DIR}/cryptdlg.def)
set_module_type(cryptdlg win32dll UNICODE)
set_property(TARGET cryptdlg PROPERTY CXX_STANDARD 20)
set_property(TARGET cryptdlg PROPERTY CXX_STANDARD_REQUIRED ON)
set_target_cpp_properties(cryptdlg WITH_EXCEPTIONS)
target_compile_definitions(cryptdlg PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN CERT_CHAIN_PARA_HAS_EXTRA_FIELDS)
target_include_directories(cryptdlg PRIVATE src resources)
target_link_libraries(cryptdlg cppstl17 cpprt)
add_importlibs(cryptdlg crypt32 cryptui wintrust user32 gdi32 advapi32 ucrtbase kernel32 ntdll)
add_dependencies(cryptdlg psdk)
add_cd_file(TARGET cryptdlg DESTINATION reactos/system32 FOR all)

add_subdirectory(classic)
