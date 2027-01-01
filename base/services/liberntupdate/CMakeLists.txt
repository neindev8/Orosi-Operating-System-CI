# OrosiUpdateSvc: the SYSTEM-only online servicing broker for TIL operations, and the one writer of
# the in-box trusted image list rows at start (til-inbox.inf; project decision 2026-12-07, option A).

include_directories(${REACTOS_SOURCE_DIR}/base/system/servicing/libservicing)

add_executable(OrosiUpdateSvc service.c inbox.cpp)
set_module_type(OrosiUpdateSvc win32cui UNICODE)
set_target_cpp_properties(OrosiUpdateSvc WITH_EXCEPTIONS)
target_link_libraries(OrosiUpdateSvc libservicing til cppstl17 cpprt)
add_cd_file(TARGET OrosiUpdateSvc DESTINATION reactos/system32 FOR all)
add_importlibs(OrosiUpdateSvc advapi32 bcrypt version crypt32 wintrust ucrtbase kernel32 ntdll)

add_executable(liberntupdate_service_apitest apitest.c)
set_module_type(liberntupdate_service_apitest win32cui UNICODE)
target_link_libraries(liberntupdate_service_apitest libservicing)
add_importlibs(liberntupdate_service_apitest advapi32 wintrust msvcrt kernel32 ntdll)
