# Copyright 2026 Leeway Open Software
# SPDX-License-Identifier: GPL-3.0-or-later

add_executable(virtdisk_apitest virtdisk.c testlist.c)
set_module_type(virtdisk_apitest win32cui)
target_link_libraries(virtdisk_apitest wine)
add_importlibs(virtdisk_apitest advapi32 user32 msvcrt kernel32)
add_rostests_file(TARGET virtdisk_apitest)
