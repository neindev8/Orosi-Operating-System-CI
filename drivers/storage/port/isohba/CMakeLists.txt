# The command responses of the virtual DVD-ROM are in Rust (isohba-rs); this is the StorPort glue.
if(NOT ARCH STREQUAL "amd64" OR NOT LIBERNT_ENABLE_RUST)
    return()
endif()

add_rust_staticlib(isohba_rs
    MANIFEST_DIR ${CMAKE_CURRENT_SOURCE_DIR}/isohba-rs
    CRATE isohba
    ALLOWED_EXTERNS ""
    FORBID_PANIC)

add_library(isohba MODULE isohba.c isohba.rc)
target_link_libraries(isohba isohba_rs wdmsec)
set_module_type(isohba kernelmodedriver)
add_importlibs(isohba storport ntoskrnl hal)
add_cd_file(TARGET isohba DESTINATION reactos/system32/drivers NO_CAB FOR all)
