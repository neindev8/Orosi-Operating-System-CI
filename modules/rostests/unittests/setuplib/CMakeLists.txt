
PROJECT(setuplib_unittest)

include_directories(
    ${REACTOS_SOURCE_DIR}/modules/rostests/apitests/include
    ${REACTOS_SOURCE_DIR}/base/setup/lib)

list(APPEND SOURCE
    IsValidInstallDirectory.c
    PartitionListRegions.c
    PrepareUpgradeFileCopy.c
    RegMergeWow64Classes.c
    testlist.c
    precomp.h)

add_executable(setuplib_unittest ${SOURCE} setuplib_unittest.rc)
target_link_libraries(setuplib_unittest setuplib_static ext2lib vfatlib ntfslib btrfslib ${PSEH_LIB})
set_module_type(setuplib_unittest win32cui)
add_importlibs(setuplib_unittest setupapi advapi32 msvcrt kernel32 ntdll)
#add_pch(setuplib_unittest precomp.h SOURCE)
add_rostests_file(TARGET setuplib_unittest)
