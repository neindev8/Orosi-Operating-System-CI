add_executable(ncsiprobe ncsiprobe.c ncsiprobe.rc)
set_module_type(ncsiprobe win32cui UNICODE)
add_importlibs(ncsiprobe iphlpapi wininet ole32 oleaut32 ws2_32 msvcrt kernel32)
add_cd_file(TARGET ncsiprobe DESTINATION reactos/system32 FOR all)
