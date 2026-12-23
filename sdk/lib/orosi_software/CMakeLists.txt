
list(APPEND SOURCE
    src/actions.cpp
    src/command.cpp
    src/inventory.cpp
    src/msi.cpp
    src/registry.cpp
    src/version.cpp)

add_library(orosi_software STATIC ${SOURCE})
set_property(TARGET orosi_software PROPERTY CXX_STANDARD 20)
set_property(TARGET orosi_software PROPERTY CXX_STANDARD_REQUIRED ON)
set_target_cpp_properties(orosi_software WITH_EXCEPTIONS WITH_RTTI)
target_compile_definitions(orosi_software PUBLIC UNICODE _UNICODE NOMINMAX)
target_include_directories(orosi_software PUBLIC include)
target_link_libraries(orosi_software cppstl17 cpprt)
add_dependencies(orosi_software psdk)

# The MSVC runtime implements std::stop_token waits with WaitOnAddress
if(MSVC)
    target_link_libraries(orosi_software libkernelbase)
endif()
